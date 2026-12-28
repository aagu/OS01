// kernel/arch/x86_64/memory/uaccess.c — syscall-boundary DoS hardening: fault-tolerant
// user-memory copy primitives.  See kernel/include/memory/uaccess.h for the
// contract and docs/superpowers/specs/2026-08-23-syscall-boundary-audit-design.md
// for the rationale.
//
// The primitives rely on a small shim in do_page_fault (kernel-mode branch,
// see kernel/arch/x86_64/intr/trap.c): when a user-range address faults while a
// task has a non-NULL fault_jmp, the #PF handler longjmps back to the
// primitive (value 1, compile-time constant per Clang) instead of panicking.
// do_page_fault uses `current` (= task_from_ist0 / rsp & ~(STACK_SIZE-1)),
// which is correct because #PF is dispatched on IST 0 = the task's kernel
// stack (verified by Task 0).
//
// All primitives are unsafe to call while holding a spinlock / IRQ critical
// section / resource that must be released on the normal path — the longjmp
// skip the rest of the calling function and unwind via the caller instead.
// _res variants release per-callback resources on the fault path; see
// copy_to_user_ft_res below.
//
// Note: the plain copy_to_user_ft / copy_from_user_ft are provided as
// static inline wrappers in kernel/include/memory/uaccess.h (Task 1),
// forwarding to the _res variants with NULL callback.  No out-of-line
// definitions live here.

#include <memory/uaccess.h>
#include <limits.h>
#include <arch/x86_64/uaccess.h>  // os01_jmp_buf, write-prep pair
#include <arch/x86_64/mmu.h>      // arch_virt_to_phys
#include <arch/x86_64/user_layout.h>  // X86_USER_MIN_ADDR
#include <sched/task.h>       // current, fault_jmp, fault_cleanup, fault_cleanup_arg, addr_limit
#include <memory/memory.h>     // Phy_To_Virt
#include <memory/user_vm_fault.h>
#include <memory/user_vm_range.h>
#include <memory/user_vm_cow.h>
#include <memory/vma.h>        // vma_t, VMA_* logical flags
#include <memory/shared_backing.h>
#include <arch/x86_64/vma.h>   // fork_vma_copy
#include <memory/vmm.h>
#include <fs/vfs.h>            // VFS_NAME_MAX (strnlen limit)
#include <arch/x86_64/pte.h>   // PAGE_* x86 hardware PTE bits (Task 14 split)        // vmm_pt_walk, PAGE_VALID, PAGE_USER, PAGE_WRITE,
                               // PAGE_COW, PAGE_4K_SIZE, PAGE_4K_MASK
#include <memory/pmm.h>        // alloc_4k_page, free_4k_page, page_cow_put, tlb_shootdown
#include <memory/slab.h>       // kmalloc, kfree
#include <errno.h>
#include <string.h>            // memcpy (kernel-side stage copy)
#include <arch/x86_64/vmm.h>
#include <arch/x86_64/mm_rss.h>

#ifdef OS01_HOST_TEST
/* The isolated COW fixture links uaccess without a backing store or a VMA
 * mapper. The backing-residency fixture supplies the production versions. */
#pragma weak shared_backing_page_noio
#pragma weak shared_backing_confirm_page
#pragma weak x86_map_shared_fault
#pragma weak x86_map_shared_access
#pragma weak x86_map_private_demand
#endif

// ── Fault-tolerant user copy with optional on-fault cleanup ──
// Longjmp value MUST be a compile-time constant (Clang constraint).
// do_page_fault redirects user-range #PF to the armed buffer (see trap.c).
//
// _to: kernel→user dirty side is `dst` (user).  Caller can pre-flight the
//      range with syscall_check_user_range — but the _ft is the authority;
//      the walker is a snapshot, munmap can race the gap.
// _from: kernel←user dirty side is `src` (user).  Identical body; split for
//        call-site clarity and a future direction that may specialize
//        (e.g. lazy SMAP enabling on _from).
//
// Task 7 (COW privatization): before installing fault_jmp + fault_cleanup,
// we must privatize every COW leaf in the destination. Preparation under
// mm->lock uses only resident or anonymous backing pages and either:
//   - succeeds → we release the lock, install fault_jmp, do the memcpy
//   - fails with -EFAULT/-ENOMEM → on_fault fires EXACTLY ONCE, no
//     fault_jmp is installed, no stale cleanup callback lingers.
ssize_t copy_to_user_ft_res(void *dst, const void *src, size_t n,
                            void (*on_fault)(void *), void *arg)
{
    if (n == 0) return 0;

    mm_t *mm = current->mm;
    if (!mm) {
        if (on_fault) on_fault(arg);
        return -EFAULT;
    }
    spin_lock(&mm->lock);
    int rc = prepare_user_write_range_locked(mm, (uint64_t)dst, n);
    spin_unlock(&mm->lock);
    if (rc < 0) {
        if (on_fault) on_fault(arg);
        return rc;
    }

    os01_jmp_buf jb;
    void **old = current->fault_jmp;
    void (*old_cb)(void *) = current->fault_cleanup;
    void *old_arg = current->fault_cleanup_arg;
    current->fault_jmp = (void **)jb;
    current->fault_cleanup = on_fault;
    current->fault_cleanup_arg = arg;
    if (__builtin_setjmp((void **)jb) == 0) {
        __builtin_memcpy(dst, src, n);
        current->fault_jmp = old;
        current->fault_cleanup = old_cb;
        current->fault_cleanup_arg = old_arg;
        return (ssize_t)n;
    }
    if (on_fault) on_fault(arg);          // release reservation on the fault path
    current->fault_jmp = old;
    current->fault_cleanup = old_cb;
    current->fault_cleanup_arg = old_arg;
    return -EFAULT;
}

static int prepare_shared_range_locked(mm_t *mm, uint64_t addr, size_t len,
                                     bool writable)
{
    if (len == 0 || !mm || !mm->pgdir || addr < X86_USER_MIN_ADDR ||
        addr >= current->addr_limit || len > current->addr_limit - addr)
        return 0;

    uint64_t *pgd = (uint64_t *)Phy_To_Virt((uint64_t)mm->pgdir);
    uint64_t end = addr + len;
    for (uint64_t va = addr & PAGE_4K_MASK; va < end; va += PAGE_4K_SIZE) {
        vma_t *vma = vm_area_lookup(mm, va);
        if (!vma || !vma->vm_shared_backing)
            continue;
        enum user_vm_access access = writable ? USER_VM_ACCESS_WRITE
                                              : USER_VM_ACCESS_READ;
        enum user_vm_fill_source source;
        if (user_vm_demand_source(vma, va, USER_VM_DEMAND,
                                  USER_RESIDENT_ABSENT, access, &source) != 0)
            return -EFAULT;

        uint64_t *pte = vmm_pt_walk(pgd, va, 0, 0);
        uint64_t index;
        if (user_vm_vma_index(vma, va, &index) != 0)
            return -EFAULT;
        if (!pte || !(*pte & PAGE_VALID)) {
            if (pte && (*pte & PAGE_PROTNONE))
                return -EFAULT;
#ifdef OS01_HOST_TEST
            if (!shared_backing_page_noio || !shared_backing_confirm_page)
                return -EFAULT;
#endif
            uint64_t pa;
            int rc = shared_backing_page_noio(vma->vm_shared_backing, index, &pa);
            if (rc != 0)
                return rc;
            if (!shared_backing_confirm_page(vma->vm_shared_backing, index,
                                             pa, writable))
                return -EFAULT;
            if (x86_mm_map_4k(mm, pgd, pa, va,
                              x86_vma_pte_flags(vma->vm_flags)) != 0)
                return -ENOMEM;
        } else if (writable)
            shared_backing_mark_dirty(vma->vm_shared_backing, index);
    }
    return 0;
}

ssize_t copy_from_user_ft_res(void *dst, const void *src, size_t n,
                              void (*on_fault)(void *), void *arg)
{
    if (n == 0) return 0;
    if (current->mm && current->mm->pgdir) {
        mm_t *mm = current->mm;
        uint64_t *pgd = (uint64_t *)Phy_To_Virt((uint64_t)mm->pgdir);
        if (!arch_user_range_accessible(pgd, (uint64_t)src, n, false)) {
            spin_lock(&mm->lock);
            int rc = prepare_shared_range_locked(mm, (uint64_t)src, n, false);
            spin_unlock(&mm->lock);
            if (rc != 0) {
                if (on_fault) on_fault(arg);
                return rc;
            }
        }
    }

    os01_jmp_buf jb;
    void **old = current->fault_jmp;
    void (*old_cb)(void *) = current->fault_cleanup;
    void *old_arg = current->fault_cleanup_arg;
    current->fault_jmp = (void **)jb;
    current->fault_cleanup = on_fault;
    current->fault_cleanup_arg = arg;
    if (__builtin_setjmp((void **)jb) == 0) {
        __builtin_memcpy(dst, src, n);
        current->fault_jmp = old;
        current->fault_cleanup = old_cb;
        current->fault_cleanup_arg = old_arg;
        return (ssize_t)n;
    }
    if (on_fault) on_fault(arg);
    current->fault_jmp = old;
    current->fault_cleanup = old_cb;
    current->fault_cleanup_arg = old_arg;
    return -EFAULT;
}

// Bounded fault-tolerant string scan: stop at NUL or max.  Fault -> -EFAULT.
int strnlen_user(const void *user_addr, size_t max)
{
    os01_jmp_buf jb;
    void **old = current->fault_jmp;
    current->fault_jmp = (void **)jb;
    if (__builtin_setjmp((void **)jb) == 0) {
        const char *p = (const char *)user_addr;
        size_t i = 0;
        while (i < max && p[i] != '\0') i++;
        current->fault_jmp = old;
        return (int)i;                        // ==max -> caller decides ENAMETOOLONG
    }
    current->fault_jmp = old;
    return -EFAULT;
}

// Validate effective page-table permissions, then enforce the VMA contract
// only for COW leaves. Writable ELF leaves have no VMA; huge stack leaves
// are already private. Neither needs a COW allocation.
static bool user_write_range_valid(mm_t *mm, uint64_t addr, size_t len,
                                   size_t *cow_count)
{
    *cow_count = 0;
    if (len == 0) return true;
    if (!mm || !mm->pgdir || addr < X86_USER_MIN_ADDR ||
        addr >= current->addr_limit || len > current->addr_limit - addr)
        return false;
    uint64_t *pgd = (uint64_t *)Phy_To_Virt((uint64_t)mm->pgdir);
    if (!arch_user_range_accessible(pgd, addr, len, true)) return false;

    uint64_t end = addr + len;
    for (uint64_t va = addr & PAGE_4K_MASK; va < end; ) {
        uint64_t *pte = vmm_pt_walk(pgd, va, 0, 0);
        if (!pte) {
            // The effective-permission walk already verified this huge leaf.
            va = (va & PAGE_2M_MASK) + PAGE_2M_SIZE;
            continue;
        }
        if (*pte & PAGE_COW) {
            vma_t *vma = vm_area_lookup(mm, va);
            if (!vma || !(vma->vm_flags & VMA_PROT_WRITE) ||
                (vma->vm_flags & VMA_IO)) return false;
            ++*cow_count;
        }
        va += PAGE_4K_SIZE;
    }
    return true;
}

// Pure snapshot: eligible COW leaves count as writable candidates, but no
// allocations, PTE changes or reference updates happen in the precheck.
bool syscall_check_user_range(uint64_t addr, uint64_t len, bool writable)
{
    if (len == 0) return true;
    if (addr < X86_USER_MIN_ADDR || addr >= current->addr_limit ||
        len > current->addr_limit - addr ||
        !current->mm || !current->mm->pgdir) return false;
    if (writable) {
        size_t count;
        return user_write_range_valid(current->mm, addr, len, &count);
    }
    uint64_t *pgd = (uint64_t *)Phy_To_Virt((uint64_t)current->mm->pgdir);
    return arch_user_range_accessible(pgd, addr, len, false);
}

typedef struct {
    uint64_t *pte;
    uint64_t old_pte;
    struct user_vm_cow cow;
} user_write_cow_t;

int prepare_user_write_range_locked(mm_t *mm, uint64_t addr, size_t len)
{
    int s_rc = prepare_shared_range_locked(mm, addr, len, true);
    if (s_rc < 0) return s_rc;
    size_t count;
    if (!user_write_range_valid(mm, addr, len, &count)) return -EFAULT;
    if (count == 0) return 0;
    if (count > SIZE_MAX / sizeof(user_write_cow_t)) return -ENOMEM;
    user_write_cow_t *staged = kmalloc(count * sizeof(*staged));
    if (!staged) return -ENOMEM;

    uint64_t *pgd = (uint64_t *)Phy_To_Virt((uint64_t)mm->pgdir);
    size_t used = 0;
    int rc = -EFAULT;
    // Stage all fallible allocations before changing any PTE or COW ref.
    for (uint64_t va = addr & PAGE_4K_MASK; va < addr + len; ) {
        uint64_t *pte = vmm_pt_walk(pgd, va, 0, 0);
        if (!pte) {
            va = (va & PAGE_2M_MASK) + PAGE_2M_SIZE;
            continue;
        }
        uint64_t leaf_va = va;
        va += PAGE_4K_SIZE;
        if (!(*pte & PAGE_COW)) continue;
        struct user_resident_leaf leaf = {
            .va = leaf_va,
            .pa = x86_pte_4k_pa(*pte),
            .span = USER_RESIDENT_SPAN_4K,
            .state = USER_RESIDENT_PRESENT,
            .owner = USER_RESIDENT_COW,
        };
        int crc = user_vm_cow_prepare(&leaf, &staged[used].cow);
        if (crc != 0) {
            if (crc == -EINVAL)
                x86_user_resident_invariant("uaccess cow: zero refs");
            rc = (crc == -ENOMEM) ? -ENOMEM : -EFAULT;
            goto rollback;
        }
        staged[used].pte = pte;
        staged[used].old_pte = *pte;
        used++;
    }

    // Replace the leaves first — no COW ref is touched yet, so an
    // owner on another CPU still sees a consistent refcount while
    // the stale translations die.
    for (size_t i = 0; i < used; ++i) {
        uint64_t old_phys = staged[i].cow.old.pa;
        uint64_t phys = staged[i].cow.new_pa ? staged[i].cow.new_pa : old_phys;
        uint64_t flags = (x86_pte_4k_flags(staged[i].old_pte) & ~PAGE_COW) |
                         PAGE_WRITE;
        *staged[i].pte = x86_pte_4k_make(phys, flags);
    }
    flush_tlb();
    for (size_t i = 0; i < used; ++i) {
        if (user_vm_cow_finish(&staged[i].cow) < 0)
            x86_user_resident_invariant("uaccess cow finish failed");
    }
    kfree(staged);
    return 0;

rollback:
    for (size_t i = 0; i < used; ++i)
        user_vm_cow_cancel(&staged[i].cow);
    kfree(staged);
    return rc;
}

/* Backing truncation can invalidate shared leaves and is handled by the
 * mapper.  Sibling threads may mutate mm->vma_list concurrently, so the
 * VMA classification snapshot happens under mm->lock and the mappers
 * re-lookup under the same lock themselves. */
static int prepare_demand_page(mm_t *mm, uint64_t va, enum user_vm_access access)
{
    uint64_t *pgd = (uint64_t *)Phy_To_Virt((uint64_t)mm->pgdir);
    bool writable = access == USER_VM_ACCESS_WRITE;
    if (arch_user_range_accessible(pgd, va, 1, writable))
        return 0;

    spin_lock(&mm->lock);
    vma_t *vma = vm_area_lookup(mm, va);
    bool found = vma != NULL;
    bool shared = found && vma->vm_shared_backing != NULL;
    spin_unlock(&mm->lock);
    if (!found)
        return -EFAULT;
    if (shared) {
#ifdef OS01_HOST_TEST
        if (!x86_map_shared_fault || !x86_map_shared_access)
            return -EFAULT;
#endif
        return access == USER_VM_ACCESS_READ ? x86_map_shared_fault(mm, va)
                                             : x86_map_shared_access(mm, va, access);
    }
    if (writable)
        return -EFAULT;  // Keep write preparation's existing private/COW contract.

    uint64_t *pte = vmm_pt_walk(pgd, va, 0, 0);
    if (pte && (*pte & (PAGE_VALID | PAGE_PROTNONE)))
        return -EFAULT;
#ifdef OS01_HOST_TEST
    if (!x86_map_private_demand)
        return -EFAULT;
#endif
    return x86_map_private_demand(mm, va, access);
}

static int prepare_demand_range(mm_t *mm, uint64_t addr, size_t len,
                                enum user_vm_access access)
{
    if (len == 0)
        return 0;
    if (!mm || !mm->pgdir || addr < X86_USER_MIN_ADDR ||
        addr >= current->addr_limit || len > current->addr_limit - addr)
        return -EFAULT;

    uint64_t end = addr + len;
    for (uint64_t va = addr; va < end; va = (va & PAGE_4K_MASK) + PAGE_4K_SIZE) {
        int rc = prepare_demand_page(mm, va, access);
        if (rc != 0)
            return rc == -EAGAIN ? -EFAULT : rc;
    }
    return 0;
}

#ifndef OS01_HOST_TEST
int uaccess_prefault(uint64_t addr, size_t len, bool writable)
{
    return prepare_demand_range(current->mm, addr, len,
                                 writable ? USER_VM_ACCESS_WRITE : USER_VM_ACCESS_READ);
}
#endif

int prepare_user_write_range(mm_t *mm, uint64_t addr, size_t len)
{
    int rc = prepare_demand_range(mm, addr, len, USER_VM_ACCESS_WRITE);
    if (rc != 0 || len == 0)
        return rc;
    spin_lock(&mm->lock);
    rc = prepare_user_write_range_locked(mm, addr, len);
    spin_unlock(&mm->lock);
    return rc;
}

// ── user_write_range_begin/end — validate + lock a kernel→user write ──
// Closes the TOCTOU between "check the pages are mapped+writable" and
// "write them": the caller holds current->mm->lock for the whole fill, and
// munmap/MAP_FIXED/mprotect take the same lock, so no concurrent call can
// tear down or narrow a page mid-write (which would fault into the
// do_page_fault hlt hang — there is no kernel-side demand paging).
//
// On success returns 0 with mm->lock HELD; failure returns -EFAULT/-ENOMEM
// and the lock is NOT held.  current->mm == NULL (kthread reading
// /dev/urandom) skips the check/lock entirely — its buffer is a trusted
// kernel buffer.
//
// COW preparation happens while holding mm->lock; after a successful begin,
// callers perform only nonblocking writes and then call user_write_range_end.
int user_write_range_begin(uint64_t addr, size_t len)
{
    if (current->mm == NULL)
        return 0;

    spin_lock(&current->mm->lock);
    int rc = prepare_user_write_range_locked(current->mm, addr, len);
    if (rc != 0) {
        spin_unlock(&current->mm->lock);
        return rc;
    }
    return 0;   // lock held
}

void user_write_range_end(void)
{
    if (current->mm != NULL)
        spin_unlock(&current->mm->lock);
}

int syscall_prepare_user_write(uint64_t addr, uint64_t len)
{
    if (len == 0)
        return 0;
    return syscall_check_user_range(addr, len, true) ? 0 : -EFAULT;
}

bool uaccess_addr_is_user(uint64_t addr)
{
    return current != NULL &&
           addr >= X86_USER_MIN_ADDR &&
           addr < current->addr_limit;
}

int uaccess_user_write_begin(uint64_t addr, size_t len)
{
    return user_write_range_begin(addr, len);
}

uint64_t arch_user_va_to_phys(struct mm_struct *mm, uint64_t page_va)
{
    if (!mm || !mm->pgdir)
        return 0;
    uint64_t *user_pgd = (uint64_t *)Phy_To_Virt((uint64_t)mm->pgdir);
    return arch_virt_to_phys(user_pgd, page_va & ~0xFFFULL);
}

void uaccess_user_write_end(void)
{
    user_write_range_end();
}

int syscall_strnlen_user(uint64_t addr, size_t max)
{
    if (!current || addr < X86_USER_MIN_ADDR || addr >= current->addr_limit)
        return -EFAULT;
    if (max == 0)
        return 0;
    if (max > (size_t)INT_MAX)
        return -EFAULT;
    size_t avail = (size_t)(current->addr_limit - addr);
    size_t limit = max < avail ? max : avail;
    size_t scanned = 0;
    while (scanned < limit) {
        uint64_t va = addr + scanned;
        size_t chunk = PAGE_4K_SIZE - (va & (PAGE_4K_SIZE - 1));
        if (chunk > limit - scanned)
            chunk = limit - scanned;
        if (prepare_demand_range(current->mm, va, chunk, USER_VM_ACCESS_READ) != 0)
            return -EFAULT;
        int n = strnlen_user((const void *)(uintptr_t)va, chunk);
        if (n < 0)
            return -EFAULT;
        if ((size_t)n < chunk)
            return (int)(scanned + n);
        scanned += chunk;
    }
    return limit < max ? -EFAULT : (int)limit;
}
