// kernel/arch/x86_64/memory/vma.c — VMA node lifecycle + fork metadata.
//
// Owns VMA node destruction (x86_vma_destroy_node), the exec/exit
// teardown (vma_free_all, including retired / never-installed roots)
// and the fork metadata copy (fork_vma_copy).  The heap/brk commit
// lives in brk.c; the mmap/munmap/mprotect transactions live in
// mmap.c; the kernel→user write lock pair lives in uaccess.c.
#include <memory/vma.h>        // VMA_* logical flags
#include <memory/mm.h>         // mm_get / mm_put
#include <memory/vm_area.h>    // shared list primitives
#include <memory/shared_backing.h>
#include <memory/user_vm_range.h>
#include <memory/user_vm_fault.h>
#include <memory/vmm.h>        // tlb_shootdown
#include <arch/x86_64/vma.h>
#include <selftest/exec.h>   // owner surface (declares this TU's API)
#include <kernel.h>            // container_of
#include <sched/task.h>        // complete mm_t (vma_list)
#include <memory/slab.h>       // kmalloc / kfree
#include <fs/file.h>           // vfs_node_get / vfs_node_put
#include <memory/pmm.h>        // PAGE_2M_SIZE / PAGE_4K_SIZE
#include <memory/memory.h>     // Phy_To_Virt
#include <errno.h>             // -EINVAL / -ENOMEM
#include <string.h>            // memcpy
#include <arch/x86_64/vmm.h>
#include <arch/x86_64/mm_rss.h>   // x86_vmm_has_2m / take_* / release_owned_4k
#ifdef OS01_SELFTEST
#include <selftest/fork.h>
#endif

// Destroy a single VMA node: unlink it from whatever list it is on,
// drop its file reference and free the node.  Does NOT free pages.
// Safe on NULL.  Used by the live-root teardown, the fork rollback and
// the retired-node drain alike (callers hold no mm->lock here).
void x86_vma_destroy_node(vma_t *vma)
{
    if (!vma) return;
    vm_area_unlink(vma);
    if (vma->vm_shared_backing) {
        if (vma->vm_flags & VMA_SHARED_MAYWRITE)
            shared_backing_write_put(vma->vm_shared_backing);
        shared_backing_put(vma->vm_shared_backing);
    }
    if (vma->vm_file)
        vfs_node_put(vma->vm_file);
    kfree(vma);
}

void x86_user_mm_release(mm_t *mm)
{
    if (!mm)
        return;
    uintptr_t root = (uintptr_t)mm->pgdir;
    vma_free_all(mm);
    if (mm->pgdir)
        x86_mm_free_user_map(mm);
    kfree(mm);
    exec_retire_test_record(NULL, FINAL_RELEASE, root, 0);
}

// Free ALL VMAs and their physical pages.  Called by exec/exit.
// Does NOT touch 2MB ELF pages (those are tracked outside VMA).
// Both anonymous and file-backed pages are freed via free_4k_page —
// in V1, file-backed pages also allocate from the subpage pool,
// so the slot is returned to the pool for reuse.
void vma_free_all(mm_t *mm)
{
    if (!mm) return;

    uint64_t *user_pgd = NULL;
    if (mm->pgdir)
        user_pgd = (uint64_t *)Phy_To_Virt((uint64_t)mm->pgdir);

    while (mm->vma_list.next != &mm->vma_list) {
        vma_t *v = container_of(mm->vma_list.next, vma_t, list);

        /* Retired or never-installed root: no TLB sync is needed
         * (nothing can install this root again — user leaves are
         * non-global and no PCID is used, so stale entries on other
         * CPUs are unreachable).  Revoke every leaf through the
         * allocation-free take; borrowed (VMA_IO) leaves — 4 KiB
         * and full 2 MiB PMD blocks alike — are cleared but NEVER
         * released: the device keeps owning their pages. */
        if (user_pgd) {
            uint64_t va = v->vm_start;
            while (va < v->vm_end) {
                struct user_resident_leaf leaf = {0};
                uint64_t old = 0;
                if (x86_mm_resident_take(mm, user_pgd, va, v, &leaf, &old) < 0)
                    x86_user_resident_invariant("vma_free_all: resident take failed");
                if (leaf.state == USER_RESIDENT_ABSENT) {
                    va += PAGE_4K_SIZE;
                    continue;
                }
                if (v->vm_shared_backing && (old & PAGE_DIRTY)) {
                    uint64_t idx = v->vm_pgoff +
                                   ((leaf.va - v->vm_start) >> PAGE_4K_SHIFT);
                    shared_backing_mark_dirty(v->vm_shared_backing, idx);
                }
#ifdef OS01_SELFTEST
                x86_fork_test_note_reclaim(user_pgd, &leaf);
                /* finish 会清空 leaf，所以先把观测值存下来，等真实
                 * take/finish 完成之后再登记这次 4 KiB 栈叶归还。 */
                uint64_t obs_va = leaf.va;
                uint64_t obs_pa = leaf.pa;
                int obs_owner = (int)leaf.owner;
                bool obs_stack = (v->vm_flags & VMA_STACK) != 0 &&
                                 leaf.span == USER_RESIDENT_SPAN_4K;
#endif
                x86_user_resident_finish(&leaf);
#ifdef OS01_SELFTEST
                if (obs_stack)
                    exec_retire_test_note_stack_reclaim((uintptr_t)mm->pgdir,
                                                        obs_va, obs_pa,
                                                        obs_owner);
#endif
                va += leaf.span;
            }
        }

        x86_vma_destroy_node(v);
    }

    list_init(&mm->vma_list);
}

// Deep-copy parent's VMA list to child (unmap/TLB ownership plan
// Task 1).  Every node must copy for the caller to proceed to the
// child page-table build; on the first allocation failure the
// partial child metadata is destroyed here and -ENOMEM returned.
// The parent's nodes and references are never touched. */
int fork_vma_copy(mm_t *child_mm, mm_t *parent_mm)
{
    if (!child_mm || !parent_mm) return -EINVAL;

    list_t *pos = parent_mm->vma_list.next;
    while (pos != &parent_mm->vma_list) {
        vma_t *pv = container_of(pos, vma_t, list);
        vma_t *cv = (vma_t *)kmalloc(sizeof(vma_t));
        if (!cv) goto fail;

        /* Field-for-field copy: vm_shared_backing propagates from the
         * parent fragment (always NULL on x86 — every construction
         * site initialises it; see vma.h's invariant). */
        memcpy(cv, pv, sizeof(vma_t));
        list_init(&cv->list);
        if (cv->vm_file)
            vfs_node_get(cv->vm_file);
        if (cv->vm_shared_backing) {
            shared_backing_get(cv->vm_shared_backing);
            if (cv->vm_flags & VMA_SHARED_MAYWRITE)
                shared_backing_write_get(cv->vm_shared_backing);
        }
        vm_area_insert_sorted(child_mm, cv);

        pos = pos->next;
    }
    return 0;

fail:
    /* Destroy the partial child metadata: unlink each node, drop
     * the file reference this call took, free the node.  The net
     * vfs_node_get/put balance returns to zero. */
    while (child_mm->vma_list.next != &child_mm->vma_list) {
        vma_t *v = container_of(child_mm->vma_list.next, vma_t, list);
        x86_vma_destroy_node(v);
    }
    return -ENOMEM;
}

int x86_map_private_demand(mm_t *mm, uint64_t addr,
                           enum user_vm_access access)
{
    if (!mm || !mm->pgdir)
        return -EINVAL;
    uint64_t va = addr & PAGE_4K_MASK;

    /* Sibling threads share this mm: snapshot the VMA under mm->lock
     * instead of trusting a caller-held pointer that a concurrent munmap
     * could unlink and free. */
    spin_lock(&mm->lock);
    vma_t *vma = vm_area_lookup(mm, va);
    enum user_vm_fill_source source;
    if (!vma || vma->vm_shared_backing ||
        !(x86_vma_pte_flags(vma->vm_flags) & PAGE_VALID) ||
        (vma->vm_flags & (VMA_HEAP | VMA_STACK)) ||
        user_vm_demand_source(vma, va, USER_VM_DEMAND,
                              USER_RESIDENT_ABSENT, access, &source) != 0) {
        spin_unlock(&mm->lock);
        return -EFAULT;
    }
    vma_t snap = *vma;
    if (snap.vm_file)
        vfs_node_get(snap.vm_file);
    spin_unlock(&mm->lock);

    struct user_vm_candidate cand;
    int rc = user_vm_prepare_page(&snap, va, source, &cand);
    if (snap.vm_file)
        vfs_node_put(snap.vm_file);
    if (rc != 0)
        return rc;

    uint64_t *pgd = (uint64_t *)Phy_To_Virt((uint64_t)mm->pgdir);
    spin_lock(&mm->lock);
    vma = vm_area_lookup(mm, va);
    if (!vma || vma->vm_shared_backing ||
        !(x86_vma_pte_flags(vma->vm_flags) & PAGE_VALID) ||
        (vma->vm_flags & (VMA_HEAP | VMA_STACK)) ||
        user_vm_demand_source(vma, va, USER_VM_DEMAND,
                              USER_RESIDENT_ABSENT, access, &source) != 0) {
        spin_unlock(&mm->lock);
        user_vm_cancel_page(&cand);
        return -EFAULT;
    }
    uint64_t flags = x86_vma_pte_flags(vma->vm_flags);
    struct user_resident_leaf existing = {0};
    if (x86_user_resident_query(pgd, va, vma, &existing) == 0 &&
        existing.state != USER_RESIDENT_ABSENT) {
        spin_unlock(&mm->lock);
        user_vm_cancel_page(&cand);
        return 0;
    }
    rc = x86_mm_map_4k(mm, pgd, cand.pa, va, flags);
    spin_unlock(&mm->lock);
    if (rc != 0) {
        user_vm_cancel_page(&cand);
        return -ENOMEM;
    }
    return 0;
}

int x86_map_shared_access(mm_t *mm, uint64_t addr, enum user_vm_access access)
{
    if (!mm || !mm->pgdir)
        return -EINVAL;

    uint64_t page_va = addr & PAGE_4K_MASK;

    spin_lock(&mm->lock);
    vma_t *vma = vm_area_lookup(mm, page_va);
    enum user_vm_fill_source source;
    if (!vma || !vma->vm_shared_backing ||
        !(x86_vma_pte_flags(vma->vm_flags) & PAGE_VALID) ||
        user_vm_demand_source(vma, page_va, USER_VM_DEMAND,
                              USER_RESIDENT_ABSENT, access, &source) != 0) {
        spin_unlock(&mm->lock);
        return -EFAULT;
    }
    vma_t vma_copy = *vma;
    struct shared_backing *backing = vma->vm_shared_backing;
    shared_backing_get(backing);
    uint64_t index = 0;
    if (user_vm_vma_index(vma, page_va, &index) != 0) {
        spin_unlock(&mm->lock);
        shared_backing_put(backing);
        return -EFAULT;
    }
    spin_unlock(&mm->lock);

    struct user_vm_candidate cand;
    int rc = user_vm_prepare_page(&vma_copy, page_va, source, &cand);
    if (rc != 0) {
        shared_backing_put(backing);
        return rc;
    }
    uint64_t phys = cand.pa;

#ifdef OS01_BACKING_INVALIDATION_HOST_TEST
    x86_backing_fault_after_page_hook();
#endif

    spin_lock(&mm->lock);
    vma = vm_area_lookup(mm, page_va);
    if (!vma || vma->vm_shared_backing != backing ||
        !(x86_vma_pte_flags(vma->vm_flags) & PAGE_VALID) ||
        user_vm_demand_source(vma, page_va, USER_VM_DEMAND,
                              USER_RESIDENT_ABSENT, access, &source) != 0) {
        spin_unlock(&mm->lock);
        user_vm_cancel_page(&cand);
        shared_backing_put(backing);
        return -EFAULT;
    }
    uint64_t cur_index = 0;
    if (user_vm_vma_index(vma, page_va, &cur_index) != 0 ||
        cur_index != index) {
        spin_unlock(&mm->lock);
        user_vm_cancel_page(&cand);
        shared_backing_put(backing);
        return -EAGAIN;
    }

    uint64_t *user_pgd = (uint64_t *)Phy_To_Virt((uint64_t)mm->pgdir);
    struct user_resident_leaf existing = {0};
    if (x86_user_resident_query(user_pgd, page_va, vma, &existing) < 0) {
        spin_unlock(&mm->lock);
        shared_backing_put(backing);
        return -EFAULT;
    }
    if (existing.state == USER_RESIDENT_STASHED) {
        spin_unlock(&mm->lock);
        shared_backing_put(backing);
        return -EFAULT;
    }
    if (existing.state == USER_RESIDENT_PRESENT) {
        uint64_t *pte = vmm_pt_walk(user_pgd, page_va, 0, 0);
        uint64_t flags = pte ? *pte : 0;
        bool allowed = (flags & (PAGE_VALID | PAGE_USER)) ==
                        (PAGE_VALID | PAGE_USER) &&
                       (access != USER_VM_ACCESS_WRITE || (flags & PAGE_WRITE)) &&
                       (access != USER_VM_ACCESS_EXEC || !(flags & PAGE_NO_EXEC));
        spin_unlock(&mm->lock);
        shared_backing_put(backing);
        return allowed ? 0 : -EFAULT;
    }

    bool want_dirty = (vma->vm_flags & VMA_PROT_WRITE) != 0;
    if (!shared_backing_confirm_page(backing, index, phys, want_dirty)) {
        spin_unlock(&mm->lock);
        shared_backing_put(backing);
        return -EAGAIN;
    }

    int map_rc = x86_mm_map_4k(mm, user_pgd, phys, page_va,
                               x86_vma_pte_flags(vma->vm_flags));
    spin_unlock(&mm->lock);
    shared_backing_put(backing);
    return (map_rc == 0) ? 0 : -ENOMEM;
}

int x86_map_shared_fault(mm_t *mm, uint64_t addr)
{
    return x86_map_shared_access(mm, addr, USER_VM_ACCESS_READ);
}

#if !defined(OS01_HOST_TEST) || defined(OS01_BACKING_INVALIDATION_HOST_TEST)
#ifdef OS01_SELFTEST
static struct {
    bool armed;
    uint64_t first_dead_index;
    bool paused;
    bool released;
} g_x86_trunc_pause;

void x86_backing_test_arm_trunc_pause(uint64_t first_dead_index)
{
    __atomic_store_n(&g_x86_trunc_pause.armed, false, __ATOMIC_RELEASE);
    g_x86_trunc_pause.first_dead_index = first_dead_index;
    __atomic_store_n(&g_x86_trunc_pause.paused, false, __ATOMIC_RELAXED);
    __atomic_store_n(&g_x86_trunc_pause.released, false, __ATOMIC_RELAXED);
    __atomic_store_n(&g_x86_trunc_pause.armed, true, __ATOMIC_RELEASE);
}

bool x86_backing_test_trunc_is_paused(void)
{
    return __atomic_load_n(&g_x86_trunc_pause.paused, __ATOMIC_ACQUIRE);
}

void x86_backing_test_release_trunc_pause(void)
{
    __atomic_store_n(&g_x86_trunc_pause.released, true, __ATOMIC_RELEASE);
}

void x86_backing_test_disarm_trunc_pause(void)
{
    __atomic_store_n(&g_x86_trunc_pause.armed, false, __ATOMIC_RELEASE);
}

static bool x86_backing_test_trunc_released(task_t *waiter)
{
    (void)waiter;
    return __atomic_load_n(&g_x86_trunc_pause.released, __ATOMIC_ACQUIRE);
}
#endif

static bool x86_invalidate_mm_backing(mm_t *mm, struct shared_backing *backing,
                                      uint64_t first_dead_index)
{
    if (!mm || !mm->pgdir)
        return false;
    bool changed = false;
#ifdef OS01_BACKING_INVALIDATION_HOST_TEST
    x86_backing_inval_before_lock_hook(mm);
#endif
    uint64_t mm_flags = spin_lock_irqsave(&mm->lock);
    uint64_t *pgd = (uint64_t *)Phy_To_Virt((uint64_t)mm->pgdir);
    for (list_t *pos = mm->vma_list.next; pos != &mm->vma_list;
         pos = pos->next) {
        vma_t *v = container_of(pos, vma_t, list);
        if (v->vm_shared_backing != backing)
            continue;
        uint64_t pages = (v->vm_end - v->vm_start) >> PAGE_4K_SHIFT;
        if (v->vm_pgoff + pages <= first_dead_index)
            continue;
        uint64_t start_page = (first_dead_index > v->vm_pgoff)
                                  ? (first_dead_index - v->vm_pgoff)
                                  : 0;
        for (uint64_t va = v->vm_start + (start_page << PAGE_4K_SHIFT);
             va < v->vm_end; va += PAGE_4K_SIZE) {
            struct user_resident_leaf leaf = {0};
            if (x86_mm_resident_take(mm, pgd, va, v, &leaf, NULL) < 0)
                x86_user_resident_invariant("x86_invalidate_mm_backing: take failed");
            if (leaf.state == USER_RESIDENT_ABSENT)
                continue;
            if (leaf.owner != USER_RESIDENT_BACKING)
                x86_user_resident_invariant("x86_invalidate_mm_backing: non-backing leaf");
            changed = true;
        }
    }
    spin_unlock_irqrestore(&mm->lock, mm_flags);
    return changed;
}

bool arch_shared_backing_invalidate(struct shared_backing *backing,
                                    uint64_t first_dead_index)
{
    if (!backing)
        return true;

    mm_t *stack_mms[32];
    mm_t **mms = stack_mms;
    size_t cap = sizeof(stack_mms) / sizeof(stack_mms[0]);
    size_t count = 0;

    for (;;) {
        count = 0;
        size_t needed = 0;
        uint64_t tl_flags = spin_lock_irqsave(&task_list_lock);
        list_t *head = &init_task_union.task.list;
        for (list_t *pos = task_list_next(head); pos && pos != head;
             pos = task_list_next(pos)) {
            task_t *t = container_of(pos, task_t, list);
            mm_t *mm = t->mm;
            if (!mm || mm == &init_mm)
                continue;
            bool dup = false;
            for (size_t i = 0; i < count; i++) {
                if (mms[i] == mm) {
                    dup = true;
                    break;
                }
            }
            if (dup)
                continue;
            needed++;
            if (count < cap) {
                mm_get(mm);
                mms[count++] = mm;
            }
        }
        spin_unlock_irqrestore(&task_list_lock, tl_flags);

        if (needed <= cap)
            break;

        for (size_t i = 0; i < count; i++)
            mm_put(mms[i]);
        if (mms != stack_mms)
            kfree(mms);

        cap = needed + 16;
        mms = (mm_t **)kmalloc(cap * sizeof(*mms));
        if (!mms)
            return false;
    }

#ifdef OS01_SELFTEST
    if (__atomic_load_n(&g_x86_trunc_pause.armed, __ATOMIC_ACQUIRE) &&
        first_dead_index == g_x86_trunc_pause.first_dead_index) {
        __atomic_store_n(&g_x86_trunc_pause.paused, true, __ATOMIC_RELEASE);
        while (!x86_backing_test_trunc_released(NULL))
            blocker_wait(x86_backing_test_trunc_released, BLOCKER_NANOSLEEP, false);
    }
#endif

    if (current && current->mm && current->mm != &init_mm) {
        bool dup = false;
        for (size_t i = 0; i < count; i++) {
            if (mms[i] == current->mm) {
                dup = true;
                break;
            }
        }
        if (!dup)
            (void)x86_invalidate_mm_backing(current->mm, backing,
                                            first_dead_index);
    }

    for (size_t i = 0; i < count; i++) {
        (void)x86_invalidate_mm_backing(mms[i], backing, first_dead_index);
        mm_put(mms[i]);
    }
    if (mms != stack_mms)
        kfree(mms);

    /* Always shoot down TLBs after releasing task_list_lock and all mm locks:
     * even an empty scan may race a concurrent invalidator that cleared the
     * PTE slot without having completed its shootdown yet. */
    tlb_shootdown();
    return true;
}
#endif
