// kernel/arch/x86_64/memory/mmap.c — mmap/munmap/mprotect transactions.
//
// Owns the syscall-side user VM editors: the reserved-window predicate
// (mm_user_range_protected), do_mmap (ordinary + device MAP_FIXED
// transaction), do_munmap and do_mprotect, plus their fallible
// preparation, VMA boundary split and file-offset helpers.  VMA node
// destruction and fork metadata stay in vma.c; the kernel→user write
// lock pair lives in uaccess.c.
#include <errno.h>
#include <string.h>
#include <kernel.h>             // container_of
#include <list.h>
#include <sched/task.h>         // current
#include <memory/memory.h>      // Phy_To_Virt
#include <memory/pmm.h>         // PAGE_4K_* / PAGE_4K_ALIGN
#include <memory/slab.h>        // kmalloc / kfree
#include <memory/vma.h>         // VMA_* logical flags, PROT_*/MAP_*
#include <memory/vm_area.h>     // shared list primitives
#include <memory/vm_device.h>   // enum vm_device_cache
#include <memory/shared_backing.h>
#include <memory/user_vm_range.h>
#include <memory/user_vm_fault.h>
#include <fs/file.h>
#include <fs/tmpfs.h>            // files_get_file / files_put_file
#include <arch/spinlock.h>      // mm->lock
#include <arch/x86_64/pte.h>    // PAGE_* hardware bits, x86_pte_4k_*
#include <arch/x86_64/user_layout.h>  // X86_USER_MIN_ADDR / stack window
#include <arch/x86_64/fb_pte.h> // x86_fb_cache_bits: device cache request
#include <arch/x86_64/vmm.h>
#include <arch/x86_64/mm_rss.h>    // vmm_pt_walk / x86_vmm_has_2m / take_*
#include <arch/x86_64/vma.h>    // this TU's API + x86_vma_pte_flags (inline)

// ── mm_user_range_protected — reserved-window predicate (Task 5) ──
//
// Returns true iff [start, end) intersects any of:
//   [X86_USER_MIN_ADDR, mm->start_brk)             ELF reserve envelope
//   [mm->start_brk,   X86_USER_HEAP_LIMIT)         heap reserve
//   [X86_USER_HEAP_LIMIT, X86_USER_STACK_BASE)     guard page
//   [X86_USER_STACK_BASE, X86_USER_STACK_END)      user stack
//
// See the full contract in kernel/include/memory/vma.h.  Summary:
// takes no lock; the caller validates page alignment / overflow /
// user bounds first; on true the caller must reject with -EINVAL
// and perform NO mutation (no PTE change, no VMA split, no
// do_munmap_locked, no device mmap callback).
bool mm_user_range_protected(const mm_t *mm, uint64_t start, uint64_t end)
{
    if (!mm || mm->start_brk == 0)
        return false;
    if (end <= start)
        return false;

    const uint64_t stack_base = mm->start_stack ? mm->start_stack : X86_USER_STACK_BASE;
    const uint64_t stack_end = stack_base + X86_USER_STACK_SIZE;
    const uint64_t stack_guard = stack_base - 0x1000UL;

    // ELF reserve envelope (image + inter-segment gaps).
    if (start < mm->start_brk && X86_USER_MIN_ADDR < end)
        return true;
    // Heap reserve — the whole brk window, committed or not.  The
    // upper bound is X86_USER_HEAP_LIMIT, NOT end_brk (end_brk is Task 4's
    // committed-boundary bookkeeping).
    if (start < X86_USER_HEAP_LIMIT && mm->start_brk < end)
        return true;
    // Guard page between heap and stack floor.
    if (start < X86_USER_STACK_BASE && X86_USER_HEAP_LIMIT < end)
        return true;
    // Guard page immediately below randomized user stack.
    if (start < stack_base && stack_guard < end)
        return true;
    // User stack (2 MiB).
    if (start < stack_end && stack_base < end)
        return true;
    return false;
}
// ── Helper: convert prot/flags to VMA logical flags ───────────
// The raw value stays uint64_t end-to-end: the syscall entry accepts
// any 64-bit word, and narrowing to int first would silently accept
// the unknown high bits the contract rejects ((1ULL<<32)|PROT_READ).
// The VMA's logical permission bits are the single source of truth;
// the owning architecture derives the hardware leaf word on demand
// (x86_vma_pte_flags).
static int prot_to_vma_flags(uint64_t prot, uint64_t *vm_flags)
{
    *vm_flags = 0;

    if (prot & ~(uint64_t)(PROT_READ | PROT_WRITE | PROT_EXEC))
        return -EINVAL;

    // x86: reject pure PROT_WRITE first (hardware can't do write-only)
    if ((prot & PROT_WRITE) && !(prot & PROT_READ))
        return -EINVAL;

    // x86: PROT_EXEC or PROT_EXEC|PROT_WRITE → implicit PROT_READ
    if (prot & PROT_EXEC)
        prot |= PROT_READ;

    if (prot == PROT_NONE) {
        *vm_flags = 0;
    } else if (prot == PROT_READ) {
        *vm_flags = VMA_PROT_READ;
    } else if (prot == (PROT_READ | PROT_WRITE)) {
        *vm_flags = VMA_PROT_READ | VMA_PROT_WRITE;
    } else if (prot == (PROT_READ | PROT_EXEC)) {
        *vm_flags = VMA_PROT_READ | VMA_PROT_EXEC;
    } else if (prot == (PROT_READ | PROT_WRITE | PROT_EXEC)) {
        *vm_flags = VMA_PROT_READ | VMA_PROT_WRITE | VMA_PROT_EXEC;
    } else {
        return -EINVAL;
    }
    return 0;
}
// ── Helper: convert mmap flags to vm_flags ────────────────────
static void map_flags_to_vm(int flags, uint64_t *vm_flags)
{
    if (flags & MAP_SHARED)  *vm_flags |= VMA_SHARED;
    if (flags & MAP_ANONYMOUS) *vm_flags |= VMA_ANON;
}
// ── munmap / MAP_FIXED transaction helpers ───────────────────
// Each entry is a 32-byte struct user_resident_leaf, so this array
// sits in unmap_vma_leaves' own stack frame (and in x86_edit_withdraw's
// once the call is inlined): keep it inside the 512-byte stack-frame
// audit budget (qemutests/stack_frame_audit.py).
#define UNMAP_LEAF_BATCH 8

// Withdraw the leaves of one VMA fragment, synchronize, then release.
// Withdraw = save the old descriptor and clear the slot; neither step
// allocates or frees.  Owned leaves are released only after the flush
// that made their old translations unreachable.  VMA_IO leaves are
// borrowed from the device: the slot is cleared, nothing is released.
// A fully covered user 2 MiB block is taken as a block (its pages stay
// with their owner); partial coverage is rejected by the preparer.
static void unmap_vma_leaves(mm_t *mm, uint64_t *root, const vma_t *vma,
                             uint64_t start, uint64_t end)
{
    struct user_resident_leaf batch[UNMAP_LEAF_BATCH];
    int n = 0;
    bool need_sync = false;

    uint64_t va = start;
    while (va < end) {
        struct user_resident_leaf leaf = {0};
        uint64_t old = 0;
        if (x86_mm_resident_take(mm, root, va, vma, &leaf, &old) < 0)
            x86_user_resident_invariant("unmap_vma_leaves: resident take failed");
        if (leaf.state == USER_RESIDENT_ABSENT) {
            va += PAGE_4K_SIZE;
            continue;
        }
        need_sync = true;
        if (vma->vm_shared_backing && (old & PAGE_DIRTY)) {
            uint64_t idx = vma->vm_pgoff +
                           ((leaf.va - vma->vm_start) >> PAGE_4K_SHIFT);
            shared_backing_mark_dirty(vma->vm_shared_backing, idx);
        }
        batch[n++] = leaf;
        if (n == UNMAP_LEAF_BATCH) {
            flush_tlb();
            for (int i = 0; i < n; i++)
                x86_user_resident_finish(&batch[i]);
            n = 0;
            need_sync = false;
        }
        va += leaf.span;
    }

    if (need_sync)
        flush_tlb();
    for (int i = 0; i < n; i++)
        x86_user_resident_finish(&batch[i]);
}

struct x86_vm_edit_ctx {
    mm_t *mm;
    uint64_t start;
    uint64_t end;
};

static bool vma_file_window_valid(const vma_t *v)
{
    if (!v->vm_file)
        return true;
    if (v->vm_pgoff > (UINT64_MAX >> PAGE_4K_SHIFT))
        return false;
    uint64_t off = v->vm_pgoff << PAGE_4K_SHIFT;
    uint64_t len = v->vm_end - v->vm_start;
    return off <= UINT64_MAX - len;
}

static int x86_edit_check_range(void *ctxp, enum user_vm_edit_kind kind,
                                uint64_t start, uint64_t end)
{
    if (kind == USER_VM_PROTECT)
        return 0;

    struct x86_vm_edit_ctx *ctx = (struct x86_vm_edit_ctx *)ctxp;
    mm_t *mm = ctx->mm;
    uint64_t *root = (uint64_t *)Phy_To_Virt((uint64_t)mm->pgdir);
    for (uint64_t block = start & PAGE_2M_MASK; block < end;
         block += PAGE_2M_SIZE) {
        struct user_resident_leaf leaf = {0};
        if (x86_user_resident_query(root, block, NULL, &leaf) < 0)
            return -EINVAL;
        if (leaf.state == USER_RESIDENT_ABSENT ||
            leaf.span != USER_RESIDENT_SPAN_2M)
            continue;
        if (start > leaf.va || end < leaf.va + leaf.span)
            return -EINVAL;     // partial coverage of a 2 MiB block
        vma_t *owner = vm_area_lookup(mm, leaf.va);
        if (!owner || owner->vm_start > leaf.va ||
            owner->vm_end < leaf.va + leaf.span)
            return -EINVAL;
    }
    return 0;
}

static int x86_edit_check_vma(void *ctxp, enum user_vm_edit_kind kind,
                              const vma_t *vma, uint64_t prot)
{
    struct x86_vm_edit_ctx *ctx = (struct x86_vm_edit_ctx *)ctxp;
    if (kind == USER_VM_PROTECT) {
        if (vma->vm_flags & VMA_IO)
            return -EPERM;
        if ((vma->vm_flags & VMA_SHARED) && vma->vm_shared_backing &&
            (prot & VMA_PROT_WRITE)) {
            if (!(vma->vm_flags & VMA_SHARED_MAYWRITE))
                return -EACCES;
            uint32_t seals = 0;
            if (vma->vm_file &&
                tmpfs_memfd_get_seals(vma->vm_file, &seals) == 0 &&
                (seals & (F_SEAL_WRITE | F_SEAL_FUTURE_WRITE)))
                return -EACCES;
        }
        if ((vma->vm_start < ctx->start || vma->vm_end > ctx->end) &&
            vma->vm_file && !vma_file_window_valid(vma))
            return -EINVAL;
        return 0;
    }

    bool full = (ctx->start <= vma->vm_start && ctx->end >= vma->vm_end);
    if (!full && vma->vm_file && !vma_file_window_valid(vma))
        return -EINVAL;
    return 0;
}

static bool x86_edit_advance_split_offset(void *ctxp, const vma_t *vma)
{
    (void)ctxp;
    return vma->vm_file != NULL || vma->vm_shared_backing != NULL;
}

static void x86_edit_withdraw(void *ctxp, const vma_t *old,
                              uint64_t lo, uint64_t hi)
{
    struct x86_vm_edit_ctx *ctx = (struct x86_vm_edit_ctx *)ctxp;
    uint64_t *root = (uint64_t *)Phy_To_Virt((uint64_t)ctx->mm->pgdir);
    unmap_vma_leaves(ctx->mm, root, (vma_t *)old, lo, hi);
}

static void x86_edit_protect(void *ctxp, uint64_t start, uint64_t end,
                             uint64_t new_vm_flags)
{
    struct x86_vm_edit_ctx *ctx = (struct x86_vm_edit_ctx *)ctxp;
    mm_t *mm = ctx->mm;
    uint64_t *user_pgd = (uint64_t *)Phy_To_Virt((uint64_t)mm->pgdir);
    uint64_t new_page_prot = x86_vma_pte_flags(new_vm_flags);

    for (list_t *pos = mm->vma_list.next; pos != &mm->vma_list;
         pos = pos->next) {
        vma_t *v = container_of(pos, vma_t, list);
        if (v->vm_end <= start) continue;
        if (v->vm_start >= end) break;

        for (uint64_t va = v->vm_start; va < v->vm_end;
             va += PAGE_4K_SIZE) {
            uint64_t *pte = vmm_pt_walk(user_pgd, va, 0, 0);
            if (!pte) continue;
            if (!(*pte & (PAGE_VALID | PAGE_PROTNONE))) continue;

            uint64_t phys = x86_pte_4k_pa(*pte);
            uint64_t cache = x86_pte_4k_flags(*pte) &
                             (PAGE_CACHE_DISABLE | PAGE_WRITE_THROUGH |
                              PAGE_PAT_4K);

            if (new_vm_flags == 0) {
                uint64_t stash = phys | PAGE_USER | PAGE_PROTNONE | cache;
                if (*pte & PAGE_COW)
                    stash |= PAGE_COW;
                *pte = stash;
            } else if (*pte & PAGE_COW) {
                *pte = x86_pte_4k_make(
                    phys, (new_page_prot & ~PAGE_WRITE) | PAGE_COW | cache);
            } else {
                if (v->vm_shared_backing &&
                    ((*pte & PAGE_DIRTY) || (new_vm_flags & VMA_PROT_WRITE))) {
                    uint64_t idx = v->vm_pgoff +
                                   ((va - v->vm_start) >> PAGE_4K_SHIFT);
                    shared_backing_mark_dirty(v->vm_shared_backing, idx);
                }
                *pte = x86_pte_4k_make(phys, new_page_prot | cache);
            }
        }
    }

    flush_tlb();
}

static const struct user_vm_edit_ops x86_vm_edit_ops = {
    .check_range = x86_edit_check_range,
    .check_vma = x86_edit_check_vma,
    .advance_split_offset = x86_edit_advance_split_offset,
    .withdraw = x86_edit_withdraw,
    .protect = x86_edit_protect,
};

// Release VMA nodes retired by a commit.  Must run with no lock held:
// vfs_node_put may block in VFS eviction.
static void release_retired_vmas(list_t *retired)
{
    for (list_t *pos = retired->next; pos != retired; pos = pos->next) {
        vma_t *v = container_of(pos, vma_t, list);
        if (v->vm_shared_backing && (v->vm_flags & VMA_SHARED_MAYWRITE) &&
            v->vm_file) {
            uint64_t pages = (v->vm_end - v->vm_start) >> PAGE_4K_SHIFT;
            shared_backing_writeback_range(v->vm_shared_backing,
                                           v->vm_pgoff,
                                           v->vm_pgoff + pages);
        }
    }
    user_vm_retired_put(retired);
}

static inline uint64_t mmap_effective_limit(uint64_t addr_limit)
{
    uint64_t limit = addr_limit & PAGE_4K_MASK;
    if (limit > X86_USER_MMAP_MAX_ADDR)
        limit = X86_USER_MMAP_MAX_ADDR;
    return limit;
}

// do_munmap — half-open [addr, addr+length).  Holes inside the range
// are allowed; only existing VMAs are edited.
int64_t do_munmap(uint64_t addr, uint64_t length)
{
    if (addr & (PAGE_4K_SIZE - 1))          // start must be 4 KiB aligned
        return -EINVAL;
    if (length == 0)
        return -EINVAL;
    uint64_t rounded = PAGE_4K_ALIGN(length);
    if (rounded < length)                   // rounding overflow
        return -EINVAL;
    if (addr > UINT64_MAX - rounded)        // end overflow
        return -EINVAL;
    uint64_t end = addr + rounded;

    if (addr < X86_USER_MIN_ADDR)
        return -EINVAL;
    if (!current->mm)
        return -EINVAL;
    uint64_t limit = mmap_effective_limit(current->addr_limit);
    if (end > limit)
        return -EINVAL;
    if (mm_user_range_protected(current->mm, addr, end))
        return -EINVAL;

    mm_t *mm = current->mm;
    spin_lock(&mm->lock);

    struct x86_vm_edit_ctx ectx = { .mm = mm, .start = addr, .end = end };
    struct user_vm_edit edit;
    int rc = user_vm_edit_check(mm, addr, end, USER_VM_REMOVE, 0,
                                &x86_vm_edit_ops, &ectx, &edit);
    if (rc != 0) {
        spin_unlock(&mm->lock);
        return rc;
    }
    rc = user_vm_edit_prepare(&edit);
    if (rc != 0) {
        spin_unlock(&mm->lock);
        return rc;
    }

    list_t retired;
    list_init(&retired);
    user_vm_edit_commit(&edit, &retired);
    spin_unlock(&mm->lock);

    release_retired_vmas(&retired);
    return 0;
}
// ── Device MAP_FIXED transaction (fb / VMA_IO) ───────────────
// The device callback runs under its control mutex and calls us with
// the first PA + a semantic cache request.  The commit validates the
// enum and derives the leaf word from the VMA's logical permission +
// the requested memory class — no hardware encoding crosses the
// boundary.  Everything fallible (cache enum check, ownership check,
// boundary node, intermediate tables) happens before any old leaf is
// withdrawn; the commit then replaces the range and publishes the
// VMA_IO node as the last step.  The retired old nodes are handed
// back to do_mmap, which drops their references only after BOTH locks
// are released.
typedef struct {
    mm_t     *mm;
    uint64_t  start;
    uint64_t  end;
    vma_t    *vma;        // preallocated VMA_IO template
    list_t    retired;    // old nodes retired by the commit
    bool      fixed;      // MAP_FIXED replaces; non-fixed must be free
} mmap_dev_ctx_t;

static int mmap_dev_commit(void *ctxp, uint64_t first_pa,
                           enum vm_device_cache cache)
{
    mmap_dev_ctx_t *ctx = (mmap_dev_ctx_t *)ctxp;
    mm_t *mm = ctx->mm;
    uint64_t start = ctx->start, end = ctx->end;

    if (!mm || !ctx->vma || start >= end)
        return -EINVAL;

    // Unknown cache request: reject before any page-table or VMA
    // change (the old mapping stays fully intact).
    if (cache != VM_DEVICE_CACHE_UC && cache != VM_DEVICE_CACHE_WB &&
        cache != VM_DEVICE_CACHE_WC)
        return -EINVAL;

    uint64_t *root = (uint64_t *)Phy_To_Virt((uint64_t)mm->pgdir);

    spin_lock(&mm->lock);

    // A non-fixed mapping selected its gap before the device callback
    // ran.  Re-check under mm->lock so a lost gap cannot silently
    // produce overlapping VMAs (defensive: single-owner mm today).
    if (!ctx->fixed) {
        for (list_t *p = mm->vma_list.next; p != &mm->vma_list;
             p = p->next) {
            vma_t *v = container_of(p, vma_t, list);
            if (v->vm_end <= start) continue;
            if (v->vm_start >= end) break;
            spin_unlock(&mm->lock);
            return -ENOMEM;
        }
    }

    // Every existing leaf in the target range must have a VMA owner:
    // its old-page ownership decides whether the commit reclaims or
    // merely withdraws it.  Huge leaves are a conflict.
    for (uint64_t va = start; va < end; va += PAGE_4K_SIZE) {
        struct user_resident_leaf leaf = {0};
        if (x86_user_resident_query(root, va, NULL, &leaf) < 0) {
            spin_unlock(&mm->lock);
            return -EINVAL;
        }
        if (leaf.state == USER_RESIDENT_ABSENT)
            continue;
        if (leaf.span == USER_RESIDENT_SPAN_2M) {
            spin_unlock(&mm->lock);
            return -EINVAL;
        }
        vma_t *owner = vm_area_lookup(mm, va);
        if (!owner || x86_user_resident_query(root, va, owner, &leaf) < 0) {
            spin_unlock(&mm->lock);
            return -EINVAL;
        }
    }

    // Boundary node + retained-file-window validation.
    struct x86_vm_edit_ctx ectx = { .mm = mm, .start = start, .end = end };
    struct user_vm_edit edit;
    int rc = user_vm_edit_check(mm, start, end, USER_VM_REPLACE, 0,
                                &x86_vm_edit_ops, &ectx, &edit);
    if (rc != 0) {
        spin_unlock(&mm->lock);
        return rc;
    }
    rc = user_vm_edit_prepare(&edit);
    if (rc != 0) {
        spin_unlock(&mm->lock);
        return rc;
    }

    // Every table the replacement needs, before the first leaf moves.
    rc = x86_vmm_prepare_4k_range(root, start, end);
    if (rc != 0) {
        user_vm_edit_cancel(&edit);
        spin_unlock(&mm->lock);
        return rc;
    }

    // Withdraw old leaves (owned pages are reclaimed after their
    // sync; VMA_IO leaves are borrowed and only withdrawn), adjust or
    // retire the old VMAs, and insert the residual right node.
    user_vm_edit_commit(&edit, &ctx->retired);

    // Install the device leaves.  The prepared tables make this
    // allocation-free; the old mapping is already fully withdrawn.
    // The leaf word: USER + PRESENT + NX (the device driver admits no
    // EXEC), WRITE from the VMA, memory type from the request — the
    // same encoding the kernel and early aliases use.
    uint64_t pte_flags = x86_vma_pte_flags(ctx->vma->vm_flags) |
                         x86_fb_cache_bits(cache);
    for (uint64_t va = start; va < end; va += PAGE_4K_SIZE) {
        uint64_t *pte = vmm_pt_walk(root, va, 0, 0);
        if (!pte) continue;     // defensive: preparer covered the range
        uint64_t phys = first_pa + (va - start);
        *pte = x86_pte_4k_make(phys, pte_flags);
    }

    // Make the new leaves visible before publishing the VMA.
    flush_tlb();

    vma_t *dv = ctx->vma;
    dv->vm_start     = start;
    dv->vm_end       = end;
    dv->vm_flags    |= VMA_IO;
    dv->vm_file      = NULL;   // the node reference stays with do_mmap
    vm_area_insert_sorted(mm, dv);

    spin_unlock(&mm->lock);
    return 0;
}
// ── do_mmap ───────────────────────────────────────────────────
// First-fit gap search above mmap_base within [search, upper_limit).
// Callers hold mm->lock and pass a nonzero 4 KiB-aligned length.
static int mmap_find_gap_locked(mm_t *mm, uint64_t length,
                                uint64_t upper_limit, uint64_t *out_addr)
{
    uint64_t stack_end = mm->start_stack
                       ? (mm->start_stack + X86_USER_STACK_SIZE)
                       : X86_USER_STACK_END;
    uint64_t search = mm->mmap_base;
    if (search < stack_end)
        search = stack_end;
    if ((search & (PAGE_4K_SIZE - 1)) != 0) {
        if (search > UINT64_MAX - (PAGE_4K_SIZE - 1))
            return -ENOMEM;
        search = PAGE_4K_ALIGN(search);
    }
    if (search >= upper_limit || length > upper_limit - search)
        return -ENOMEM;

    uint64_t cand = search;
    for (list_t *pos = mm->vma_list.next; pos != &mm->vma_list; pos = pos->next) {
        vma_t *v = container_of(pos, vma_t, list);
        if (v->vm_end <= cand)
            continue;
        if (v->vm_start > cand) {
            uint64_t gap_end = (v->vm_start < upper_limit) ? v->vm_start : upper_limit;
            if (gap_end > cand && length <= gap_end - cand) {
                *out_addr = cand;
                return 0;
            }
        }
        /* Unconditionally advance past v when no gap matched above. */
        if (v->vm_start >= upper_limit || v->vm_end >= upper_limit)
            return -ENOMEM;
        if (v->vm_end > cand)
            cand = v->vm_end;
        if (length > upper_limit - cand)
            return -ENOMEM;
    }

    if (cand < upper_limit && length <= upper_limit - cand) {
        *out_addr = cand;
        return 0;
    }
    return -ENOMEM;
}

// do_mmap — MAP_FIXED validates the whole request and preallocates
// before any mutation; the ordinary path selects and commits inside
// ONE mm->lock region.  The descriptor is pinned with files_get_file()
// before the node reference, so fd_close cannot free the node between
// resolution and installation.  Final reference drops happen after unlock.
int64_t do_mmap(uint64_t addr, uint64_t length, uint64_t prot,
                uint64_t flags, uint64_t fd, uint64_t offset)
{
    // ── 1. Argument validation (no mutation) ────────────
    if (length == 0)
        return -EINVAL;

    uint64_t rounded = PAGE_4K_ALIGN(length);
    if (rounded < length)                   // rounding overflow
        return -EINVAL;

    // Keep the "nothing below X86_USER_MIN_ADDR mapped" invariant: any explicit
    // address (MAP_FIXED or otherwise) below X86_USER_MIN_ADDR is rejected
    // here.  addr == 0 (let the kernel pick) is handled below.
    if (addr != 0) {
        if (addr < X86_USER_MIN_ADDR)
            return -EINVAL;
        if (addr > UINT64_MAX - rounded)    // addr+rounded overflow
            return -EINVAL;
    }

    length = rounded;

    if (offset & (PAGE_4K_SIZE - 1))
        return -EINVAL;

    if (flags & MAP_ANONYMOUS) {
        if ((int64_t)fd != -1)
            return -EINVAL;
    }

    // The page-aligned file window must stay representable in
    // uint64_t: the demand-fault path (and a split) computes file
    // offsets from offset + rounded length.
    if (!(flags & MAP_ANONYMOUS) && offset > UINT64_MAX - length)
        return -EINVAL;

    // ── 2. prot → VMA logical flags (before any visible change) ──
    uint64_t vm_flags_base;
    int rc = prot_to_vma_flags(prot, &vm_flags_base);
    if (rc) return rc;
    map_flags_to_vm((int)flags, &vm_flags_base);

    if (!current->mm)
        return -EINVAL;

    uint64_t limit = mmap_effective_limit(current->addr_limit);

    // ── 3. MAP_FIXED bounds / reserved window ───────────
    if (flags & MAP_FIXED) {
        if (addr < X86_USER_MIN_ADDR)
            return -EINVAL;
        if (addr & (PAGE_4K_SIZE - 1))
            return -EINVAL;
        if (addr >= limit || length > limit - addr)
            return -ENOMEM;
        if (mm_user_range_protected(current->mm, addr, addr + length))
            return -EINVAL;
    }

    // ── 4. File resolution: pin the descriptor, then the node ──
    file_t *file = NULL;
    vfs_node_t *file_node = NULL;
    int (*_dev_mmap)(struct vfs_node *, struct vma *,
                     vfs_mmap_commit_fn, void *) = NULL;
    if (!(flags & MAP_ANONYMOUS)) {
        if (fd < NOFILE && current->files)
            file = files_get_file(current->files, (int)fd);
        if (!file || !file->node) {
            if (file) files_put_file(file);
            return -EBADF;
        }
        file_node = vfs_node_get(file->node);

        // Device node with an mmap handler → device path.  The
        // kernel-half pointer probe is skipped under OS01_HOST_TEST so
        // host harnesses can install a normal function pointer.
        if (file_node->f_ops &&
#ifndef OS01_HOST_TEST
            (uint64_t)file_node->f_ops >= 0xffff800000000000ULL &&
#endif
            file_node->f_ops->mmap
#ifndef OS01_HOST_TEST
            && (uint64_t)file_node->f_ops->mmap >= 0xffff800000000000ULL
#endif
            )
            _dev_mmap = file_node->f_ops->mmap;
    }

    if (_dev_mmap) {
        if (!(flags & MAP_SHARED)) {
            vfs_node_put(file_node);
            files_put_file(file);
            return -EINVAL;
        }

        if (!(flags & MAP_FIXED)) {
            // Select the target under mm->lock; the callback commits
            // it under display_mutex → mm->lock (single-owner mm).
            spin_lock(&current->mm->lock);
            int gap_rc = mmap_find_gap_locked(current->mm, length, limit, &addr);
            spin_unlock(&current->mm->lock);
            if (gap_rc != 0) {
                vfs_node_put(file_node);
                files_put_file(file);
                return gap_rc;
            }
            if (mm_user_range_protected(current->mm, addr, addr + length)) {
                vfs_node_put(file_node);
                files_put_file(file);
                return -ENOMEM;
            }
        }

        // Template VMA: the MM transaction fills it and inserts it.
        vma_t *dv = (vma_t *)kmalloc(sizeof(vma_t));
        if (!dv) {
            vfs_node_put(file_node);
            files_put_file(file);
            return -ENOMEM;
        }
        list_init(&dv->list);
        dv->vm_start     = addr;
        dv->vm_end       = addr + length;
        dv->vm_flags     = vm_flags_base | VMA_IO;
        dv->vm_pgoff     = offset >> PAGE_4K_SHIFT;
        dv->vm_file      = NULL;    // published VMA owns no node ref
        dv->vm_shared_backing = NULL;

        mmap_dev_ctx_t ctx = {
            .mm    = current->mm,
            .start = addr,
            .end   = addr + length,
            .vma   = dv,
            .fixed = (flags & MAP_FIXED) != 0,
        };
        list_init(&ctx.retired);

        int mmap_rc = _dev_mmap(file_node, (struct vma *)dv,
                                mmap_dev_commit, &ctx);

        // Both the display mutex and mm->lock are released: now it is
        // safe to drop old VMA nodes and this call's references.
        release_retired_vmas(&ctx.retired);
        vfs_node_put(file_node);
        files_put_file(file);
        if (mmap_rc < 0) {
            kfree(dv);
            return mmap_rc;
        }
        return (int64_t)dv->vm_start;
    }

    // ── 5. Ordinary mapping: prepare shared backing, then commit ──
    struct shared_backing *backing = NULL;
    if (flags & MAP_SHARED) {
        if (!(flags & MAP_ANONYMOUS) &&
            (!file || file->type != FD_VFS || !file_node)) {
            if (file_node) vfs_node_put(file_node);
            if (file) files_put_file(file);
            return -EBADF;
        }
        int orc = user_vm_open_backing(
            (flags & MAP_ANONYMOUS) ? NULL : file_node,
            file ? (uint32_t)file->flags : 0,
            offset, length, &vm_flags_base, &backing);
        if (orc != 0) {
            if (file_node) vfs_node_put(file_node);
            if (file) files_put_file(file);
            return orc;
        }
    }

    mm_t *mm = current->mm;
    spin_lock(&mm->lock);

    if (!(flags & MAP_FIXED)) {
        int gap_rc = mmap_find_gap_locked(mm, length, limit, &addr);
        if (gap_rc != 0 || mm_user_range_protected(mm, addr, addr + length)) {
            spin_unlock(&mm->lock);
            if (backing) { if (vm_flags_base & VMA_SHARED_MAYWRITE) shared_backing_write_put(backing); shared_backing_put(backing); }
            if (file_node) vfs_node_put(file_node);
            if (file) files_put_file(file);
            return -ENOMEM;
        }
    }

    struct x86_vm_edit_ctx ectx = {
        .mm = mm, .start = addr, .end = addr + length
    };
    struct user_vm_edit edit;
    if (flags & MAP_FIXED) {
        rc = user_vm_edit_check(mm, addr, addr + length, USER_VM_REPLACE, 0,
                                &x86_vm_edit_ops, &ectx, &edit);
        if (rc != 0) {
            spin_unlock(&mm->lock);
            if (backing) { if (vm_flags_base & VMA_SHARED_MAYWRITE) shared_backing_write_put(backing); shared_backing_put(backing); }
            if (file_node) vfs_node_put(file_node);
            if (file) files_put_file(file);
            return rc;
        }
        rc = user_vm_edit_prepare(&edit);
        if (rc != 0) {
            spin_unlock(&mm->lock);
            if (backing) { if (vm_flags_base & VMA_SHARED_MAYWRITE) shared_backing_write_put(backing); shared_backing_put(backing); }
            if (file_node) vfs_node_put(file_node);
            if (file) files_put_file(file);
            return rc;
        }
    }

    vma_t *vma = (vma_t *)kmalloc(sizeof(vma_t));
    if (!vma) {
        if (flags & MAP_FIXED)
            user_vm_edit_cancel(&edit);
        spin_unlock(&mm->lock);
        if (backing) { if (vm_flags_base & VMA_SHARED_MAYWRITE) shared_backing_write_put(backing); shared_backing_put(backing); }
        if (file_node) vfs_node_put(file_node);
        if (file) files_put_file(file);
        return -ENOMEM;
    }

    list_t retired;
    list_init(&retired);
    if (flags & MAP_FIXED)
        user_vm_edit_commit(&edit, &retired);

    list_init(&vma->list);
    vma->vm_start     = addr;
    vma->vm_end       = addr + length;
    vma->vm_flags     = vm_flags_base;
    vma->vm_pgoff     = offset >> PAGE_4K_SHIFT;
    vma->vm_file      = file_node;
    vma->vm_shared_backing = backing;
    vm_area_insert_sorted(mm, vma);

    spin_unlock(&mm->lock);

    release_retired_vmas(&retired);
    if (file) files_put_file(file);
    return (int64_t)addr;
}
// ── do_mprotect ───────────────────────────────────────────────
// Half-open range [addr, addr+length).  Only VMAs/leaves inside the
// range change; interior boundaries are split so neighbours keep
// their original permissions.  Every fallible step (argument checks,
// coverage, node allocation, file-window validation) precedes the
// first visible modification, so a failure leaves VMA nodes, file
// references, PTEs, PAs, COW counts and contents untouched.
int64_t do_mprotect(uint64_t addr, uint64_t length, uint64_t prot)
{
    // ── Argument validation (no mutation before all pass) ──
    if (addr & (PAGE_4K_SIZE - 1))          // start must be 4 KiB aligned
        return -EINVAL;
    if (length == 0)
        return -EINVAL;
    uint64_t rounded = PAGE_4K_ALIGN(length);
    if (rounded < length)                   // rounding overflow
        return -EINVAL;
    if (addr > UINT64_MAX - rounded)        // end overflow
        return -EINVAL;
    uint64_t end = addr + rounded;

    if (addr < X86_USER_MIN_ADDR)
        return -EINVAL;
    if (!current->mm)
        return -EINVAL;
    uint64_t limit = mmap_effective_limit(current->addr_limit);
    if (end > limit)
        return -EINVAL;

    // Main-ELF PT_GNU_RELRO hardening (DYNLINK-M2): ld.so calls
    // mprotect([relro_start, relro_end), PROT_READ) after relocating
    // the main executable. Only downgrade to pure PROT_READ inside the
    // kernel-validated PT_GNU_RELRO window is permitted; all other
    // ELF/heap/guard/stack ranges stay rejected below.
    if (current->mm->relro_end > current->mm->relro_start &&
        addr >= current->mm->relro_start && end <= current->mm->relro_end) {
        if (prot != PROT_READ)
            return -EINVAL;
        mm_t *rmm = current->mm;
        spin_lock(&rmm->lock);
        uint64_t *user_pgd = (uint64_t *)Phy_To_Virt((uint64_t)rmm->pgdir);
        for (uint64_t va = addr; va < end; va += PAGE_4K_SIZE) {
            uint64_t *pte = vmm_pt_walk(user_pgd, va, 0, 0);
            if (!pte || !(*pte & PAGE_VALID) || !(*pte & PAGE_USER)) {
                spin_unlock(&rmm->lock);
                return -ENOMEM;
            }
        }
        for (uint64_t va = addr; va < end; va += PAGE_4K_SIZE) {
            uint64_t *pte = vmm_pt_walk(user_pgd, va, 0, 0);
            *pte &= ~PAGE_WRITE;
        }
        flush_tlb();
        spin_unlock(&rmm->lock);
        return 0;
    }

    // Task 5: reject before any VMA flag / prot / PTE change —
    // mprotect must never be able to strip protections from the
    // ELF envelope, heap reserve, guard page or user stack.
    if (mm_user_range_protected(current->mm, addr, end))
        return -EINVAL;

    uint64_t new_vm_flags;
    int rc = prot_to_vma_flags(prot, &new_vm_flags);
    if (rc) return rc;

    mm_t *mm = current->mm;
    spin_lock(&mm->lock);

    struct x86_vm_edit_ctx ectx = { .mm = mm, .start = addr, .end = end };
    struct user_vm_edit edit;
    rc = user_vm_edit_check(mm, addr, end, USER_VM_PROTECT, new_vm_flags,
                            &x86_vm_edit_ops, &ectx, &edit);
    if (rc != 0) {
        spin_unlock(&mm->lock);
        return rc;
    }

    rc = user_vm_edit_prepare(&edit);
    if (rc != 0) {
        spin_unlock(&mm->lock);
        return rc;
    }

    user_vm_edit_commit(&edit, NULL);
    spin_unlock(&mm->lock);
    return 0;
}

#define X86_MS_ASYNC      1ULL
#define X86_MS_INVALIDATE 2ULL
#define X86_MS_SYNC       4ULL

int64_t do_msync(uint64_t addr, uint64_t length, uint64_t flags)
{
    if (addr & (PAGE_4K_SIZE - 1))
        return -EINVAL;
    if (flags & ~(X86_MS_ASYNC | X86_MS_INVALIDATE | X86_MS_SYNC))
        return -EINVAL;
    if ((flags & X86_MS_ASYNC) && (flags & X86_MS_SYNC))
        return -EINVAL;
    if (length == 0)
        return 0;

    uint64_t rounded = PAGE_4K_ALIGN(length);
    if (rounded < length || addr > UINT64_MAX - rounded)
        return -ENOMEM;
    uint64_t end = addr + rounded;

    if (!current->mm)
        return -EINVAL;
    uint64_t limit = mmap_effective_limit(current->addr_limit);
    if (addr < X86_USER_MIN_ADDR || end > limit)
        return -ENOMEM;

    mm_t *mm = current->mm;
    struct msync_item {
        struct shared_backing *backing;
        uint64_t start_idx;
        uint64_t end_idx;
    };
    struct msync_item items[8];
    size_t n_items = 0;

    spin_lock(&mm->lock);
    uint64_t *pgd = (uint64_t *)Phy_To_Virt((uint64_t)mm->pgdir);
    uint64_t scan = addr;
    for (list_t *pos = mm->vma_list.next; pos != &mm->vma_list; pos = pos->next) {
        vma_t *v = container_of(pos, vma_t, list);
        if (v->vm_end <= scan) continue;
        if (v->vm_start >= end) break;
        if (v->vm_start > scan) {
            spin_unlock(&mm->lock);
            for (size_t i = 0; i < n_items; i++)
                shared_backing_put(items[i].backing);
            return -ENOMEM;
        }
        uint64_t seg_start = (addr > v->vm_start) ? addr : v->vm_start;
        uint64_t seg_end   = (end < v->vm_end) ? end : v->vm_end;
        if (v->vm_shared_backing && v->vm_file &&
            (v->vm_flags & VMA_SHARED_MAYWRITE)) {
            for (uint64_t va = seg_start; va < seg_end; va += PAGE_4K_SIZE) {
                uint64_t *pte = vmm_pt_walk(pgd, va, 0, 0);
                if (pte && (*pte & PAGE_VALID) && (*pte & PAGE_DIRTY)) {
                    uint64_t idx = v->vm_pgoff +
                                   ((va - v->vm_start) >> PAGE_4K_SHIFT);
                    shared_backing_mark_dirty(v->vm_shared_backing, idx);
                }
            }
            if (n_items < 8) {
                shared_backing_get(v->vm_shared_backing);
                uint64_t s_idx = v->vm_pgoff +
                                 ((seg_start - v->vm_start) >> PAGE_4K_SHIFT);
                uint64_t e_idx = v->vm_pgoff +
                                 ((seg_end - v->vm_start) >> PAGE_4K_SHIFT);
                items[n_items++] = (struct msync_item){
                    v->vm_shared_backing, s_idx, e_idx
                };
            }
        }
        scan = v->vm_end;
        if (scan >= end) break;
    }
    spin_unlock(&mm->lock);

    if (scan < end) {
        for (size_t i = 0; i < n_items; i++)
            shared_backing_put(items[i].backing);
        return -ENOMEM;
    }

    int first_err = 0;
    for (size_t i = 0; i < n_items; i++) {
        if (!(flags & X86_MS_ASYNC)) {
            int rc = shared_backing_writeback_range(items[i].backing,
                                                    items[i].start_idx,
                                                    items[i].end_idx);
            if (rc != 0 && first_err == 0)
                first_err = rc;
        }
        shared_backing_put(items[i].backing);
    }
    return first_err;
}
