// kernel/arch/x86_64/memory/brk.c — user heap VMA + program break.
//
// Owns the initial zero-length heap VMA (mm_init_user_heap) and the
// brk commit/shrink/rollback transaction (mm_set_brk).  All committed
// 4 KiB leaves belong to this call: the grow path records the VAs of
// the leaves it installs in ONE log array; any failure withdraws
// exactly those leaves (two rounds: take old descriptors in place,
// local TLB sync, then release) and frees the log, leaving old break,
// heap VMA end, PTEs and *result untouched.  A successful grow frees
// the log as well.
#include <errno.h>
#include <string.h>
#include <kernel.h>             // container_of
#include <list.h>
#include <memory/memory.h>      // Phy_To_Virt
#include <memory/pmm.h>         // alloc_4k_page / free_4k_page / PAGE_4K_*
#include <memory/slab.h>        // kmalloc / kfree
#include <sched/task.h>         // complete mm_t (vma_list / start_brk)
#include <memory/vma.h>         // VMA_* logical flags
#include <memory/vm_area.h>     // vm_area_find_heap / vm_area_insert_sorted
#include <memory/vmm.h>         // vmm_pt_walk
#include <arch/spinlock.h>      // mm->lock
#include <arch/x86_64/pte.h>    // PAGE_* hardware bits, x86_pte_4k_*
#include <arch/x86_64/user_layout.h>  // X86_USER_HEAP_LIMIT
#include <arch/x86_64/vmm.h>    // x86_user_resident_*
#include <arch/x86_64/mm_rss.h>
#include <arch/x86_64/vma.h>    // this TU's API + x86_vma_pte_flags (inline)
#include <memory/user_vm_heap.h>


// mm_init_user_heap — install the unique heap VMA and set mm's break
// fields.  Must be called after a successful elf_load() so the new
// mm already has start_code/end_code set; elf_end is the high-water
// mark of the loaded image (== end_code aligned by elf_layout).
//
// Contract (docs/.../2026-10-01-user-heap-elf-isolation-design.md §4):
//   - mm->start_brk = mm->end_brk = ALIGN_UP(elf_end, 4096)
//   - ONE heap VMA inserted at [start_brk, start_brk) — zero-length
//   - vm_flags = VMA_PROT_READ | VMA_PROT_WRITE | VMA_ANON | VMA_HEAP
//     (heap data pages are never executable — the leaf word is derived
//     on demand via x86_vma_pte_flags)
//   - vm_area_lookup() does NOT match this VMA (zero-length invariant)
//
// Failure handling: if the VMA allocation fails, mm is left
// unchanged.  The caller (spawn_user_task / sys_exec) destroys the
// unpublished mm via destroy_unpublished_user_mm — see
// kernel/arch/x86_64/sched/exec.c — which calls vma_free_all() then
// vmm_free_user_map().  Nothing has been added to mm yet, so on the
// failure path vma_free_all() walks an empty list and the user-page
// tables are torn down as usual.
int mm_init_user_heap(mm_t *mm, uint64_t elf_end)
{
    if (!mm) return -EINVAL;

    uint64_t heap_base = (elf_end + (PAGE_4K_SIZE - 1)) & ~(PAGE_4K_SIZE - 1);

    vma_t *hv = (vma_t *)kmalloc(sizeof(vma_t));
    if (!hv) return -ENOMEM;

    list_init(&hv->list);
    hv->vm_start     = heap_base;
    hv->vm_end       = heap_base;          /* zero-length on purpose */
    hv->vm_flags     = VMA_PROT_READ | VMA_PROT_WRITE | VMA_ANON | VMA_HEAP;
    hv->vm_pgoff     = 0;
    hv->vm_file      = NULL;
    hv->vm_shared_backing = NULL;

    /* Commit the break fields only AFTER the VMA alloc succeeds —
     * a -ENOMEM return leaves mm unchanged (start_brk/end_brk
     * untouched, VMA list untouched). */
    mm->start_brk = heap_base;
    mm->end_brk   = heap_base;
    vm_area_insert_sorted(mm, hv);
    return 0;
}
// ── mm_set_brk — program-break owner (Task 4) ─────────────
//
// Sets the program break end_brk and the matching heap VMA endpoint.
// All committed 4 KiB leaves are owned by this call: each new leaf
// is staged (alloc_4k_page + memset 0 + x86_vmm_map_4k) BEFORE the
// break/VMA endpoint is published, so any OOM leaves old break, old
// heap VMA end, and old PTEs intact.
//
// On shrink across a page boundary, the retained tail is
// privatized if COW with refs > 1 (alloc new phys, copy, replace
// PTE, drop cow_ref), then zeroed, then the released leaves are
// unmapped through the COW-aware withdraw + release path.  SMP
// TLBs are synchronized via tlb_shootdown().  On any failure
// during grow, only this call's leaves (and any empty intermediate
// tables) are rolled back; the old state is restored.
//
// Caller must NOT hold mm->lock; mm_set_brk takes it.
struct x86_heap_ctx {
    mm_t *mm;
    uint64_t *pgd;
    uint64_t page_prot;
    vma_t *heap_vma;
};

struct x86_heap_grow_log {
    uint64_t *vas;
    int count;
};

// Leaves withdrawn per synchronisation batch.  Each entry is a
// 32-byte struct user_resident_leaf, so this array sits in the
// function's own stack frame: keep the frame inside the 512-byte
// stack-frame audit budget (qemutests/stack_frame_audit.py).
#define X86_HEAP_LEAF_BATCH 8

static vma_t *x86_heap_ensure_vma(struct x86_heap_ctx *ctx)
{
    if (!ctx->heap_vma) {
        ctx->heap_vma = vm_area_find_heap(ctx->mm);
        if (ctx->heap_vma)
            ctx->page_prot = x86_vma_pte_flags(ctx->heap_vma->vm_flags);
    }
    return ctx->heap_vma;
}

static int x86_heap_alloc_log(void *ctxp, uint64_t pages, void **log_out)
{
    if (!x86_heap_ensure_vma((struct x86_heap_ctx *)ctxp))
        return -ENOMEM;
    struct x86_heap_grow_log *log = kmalloc(sizeof(*log));
    if (!log)
        return -ENOMEM;
    log->vas = (uint64_t *)kmalloc(pages * sizeof(uint64_t));
    if (!log->vas) {
        kfree(log);
        return -ENOMEM;
    }
    log->count = 0;
    *log_out = log;
    return 0;
}

static void x86_heap_free_log(void *ctxp, void *logp)
{
    (void)ctxp;
    struct x86_heap_grow_log *log = (struct x86_heap_grow_log *)logp;
    if (log) {
        if (log->vas)
            kfree(log->vas);
        kfree(log);
    }
}

static bool x86_heap_leaf_occupied(void *ctxp, uint64_t va)
{
    struct x86_heap_ctx *ctx = (struct x86_heap_ctx *)ctxp;
    struct user_resident_leaf existing_leaf = {0};
    if (x86_user_resident_query(ctx->pgd, va, NULL, &existing_leaf) < 0)
        return true;
    return existing_leaf.state != USER_RESIDENT_ABSENT;
}

static int x86_heap_map_new_page(void *ctxp, void *logp, uint64_t va, uint64_t pa)
{
    struct x86_heap_ctx *ctx = (struct x86_heap_ctx *)ctxp;
    struct x86_heap_grow_log *log = (struct x86_heap_grow_log *)logp;
    if (x86_mm_map_4k(ctx->mm, ctx->pgd, pa, va, ctx->page_prot) != 0)
        return -ENOMEM;
    log->vas[log->count++] = va;
    return 0;
}

static void x86_heap_rollback_grow(void *ctxp, void *logp)
{
    struct x86_heap_ctx *ctx = (struct x86_heap_ctx *)ctxp;
    struct x86_heap_grow_log *log = (struct x86_heap_grow_log *)logp;
    int idx = 0;
    while (idx < log->count) {
        struct user_resident_leaf batch[X86_HEAP_LEAF_BATCH];
        int n = 0;
        for (; idx < log->count && n < X86_HEAP_LEAF_BATCH; idx++) {
            struct user_resident_leaf leaf = {0};
            if (x86_mm_resident_take(ctx->mm, ctx->pgd, log->vas[idx], NULL,
                                     &leaf, NULL) < 0)
                x86_user_resident_invariant("brk grow rollback: take failed");
            if (leaf.state != USER_RESIDENT_ABSENT)
                batch[n++] = leaf;
        }
        if (n > 0) {
            flush_tlb();
            for (int i = 0; i < n; i++)
                x86_user_resident_finish(&batch[i]);
        }
    }
}

static int x86_heap_query_tail(void *ctxp, uint64_t tail_va,
                               struct user_resident_leaf *leaf_out,
                               bool *present_out)
{
    struct x86_heap_ctx *ctx = (struct x86_heap_ctx *)ctxp;
    uint64_t *pte = vmm_pt_walk(ctx->pgd, tail_va, 0, 0);
    if (!pte || !(*pte & PAGE_VALID)) {
        *present_out = false;
        return 0;
    }
    *present_out = true;
    *leaf_out = (struct user_resident_leaf){
        .va = tail_va,
        .pa = x86_pte_4k_pa(*pte),
        .span = USER_RESIDENT_SPAN_4K,
        .state = USER_RESIDENT_PRESENT,
        .owner = (*pte & PAGE_COW) ? USER_RESIDENT_COW
                                   : USER_RESIDENT_EXCLUSIVE,
    };
    return 0;
}

static int x86_heap_install_tail_cow(void *ctxp, uint64_t tail_va,
                                     const struct user_vm_cow *staged)
{
    struct x86_heap_ctx *ctx = (struct x86_heap_ctx *)ctxp;
    if (!x86_heap_ensure_vma(ctx))
        return -ENOMEM;
    uint64_t *pte = vmm_pt_walk(ctx->pgd, tail_va, 0, 0);
    if (!pte || !(*pte & PAGE_VALID))
        return -EFAULT;
    uint64_t dst_pa = staged->new_pa ? staged->new_pa : staged->old.pa;
    *pte = x86_pte_4k_make(dst_pa, ctx->page_prot);
    return 0;
}

static void x86_heap_sync_tlb(void *ctxp)
{
    (void)ctxp;
    flush_tlb();
}

static void x86_heap_zero_tail_bytes(void *ctxp, uint64_t tail_va,
                                     uint64_t keep_bytes)
{
    struct x86_heap_ctx *ctx = (struct x86_heap_ctx *)ctxp;
    uint64_t *pte = vmm_pt_walk(ctx->pgd, tail_va, 0, 0);
    if (!pte || !(*pte & PAGE_VALID))
        return;
    uint64_t pa = x86_pte_4k_pa(*pte);
    memset((char *)Phy_To_Virt(pa) + keep_bytes, 0, PAGE_4K_SIZE - keep_bytes);
}

static void x86_heap_withdraw_suffix(void *ctxp, uint64_t drop_start,
                                     uint64_t drop_end)
{
    struct x86_heap_ctx *ctx = (struct x86_heap_ctx *)ctxp;
    vma_t *heap_vma = x86_heap_ensure_vma(ctx);
    struct user_resident_leaf batch[X86_HEAP_LEAF_BATCH];
    uint64_t va = drop_start;
    while (va < drop_end) {
        int n = 0;
        for (; va < drop_end && n < X86_HEAP_LEAF_BATCH; va += PAGE_4K_SIZE) {
            struct user_resident_leaf leaf = {0};
            if (x86_mm_resident_take(ctx->mm, ctx->pgd, va, heap_vma,
                                     &leaf, NULL) < 0)
                x86_user_resident_invariant("brk shrink: take failed");
            if (leaf.state != USER_RESIDENT_ABSENT)
                batch[n++] = leaf;
        }
        flush_tlb();
        for (int i = 0; i < n; i++)
            x86_user_resident_finish(&batch[i]);
    }
}

static void x86_heap_invariant_fail(void *ctxp, const char *reason)
{
    (void)ctxp;
    x86_user_resident_invariant(reason);
}

static const struct user_vm_heap_ops x86_heap_ops = {
    .mode = USER_VM_EAGER,
    .heap_limit = X86_USER_HEAP_LIMIT,
    .vma_end_page_aligned = false,
    .alloc_log = x86_heap_alloc_log,
    .free_log = x86_heap_free_log,
    .leaf_occupied = x86_heap_leaf_occupied,
    .map_new_page = x86_heap_map_new_page,
    .rollback_grow = x86_heap_rollback_grow,
    .query_tail = x86_heap_query_tail,
    .install_tail_cow = x86_heap_install_tail_cow,
    .sync_tlb = x86_heap_sync_tlb,
    .zero_tail_bytes = x86_heap_zero_tail_bytes,
    .withdraw_suffix = x86_heap_withdraw_suffix,
    .invariant_fail = x86_heap_invariant_fail,
};

int mm_set_brk(mm_t *mm, uint64_t requested, uint64_t *result)
{
    if (!mm) return -EINVAL;

    if (requested == 0) {
        if (result) *result = mm->end_brk;
        return 0;
    }

    spin_lock(&mm->lock);

    uint64_t old_end = mm->end_brk;
    struct x86_heap_ctx ctx = {
        .mm = mm,
        .pgd = (uint64_t *)Phy_To_Virt((uint64_t)mm->pgdir),
    };

    int rc = user_vm_heap_resize(mm, requested, result, &x86_heap_ops, &ctx);
    if (rc == 0 && requested != old_end) {
        uint64_t aligned_old = (old_end + (PAGE_4K_SIZE - 1)) & PAGE_4K_MASK;
        uint64_t aligned_new = (requested + (PAGE_4K_SIZE - 1)) & PAGE_4K_MASK;
        if (requested > old_end && aligned_new > aligned_old)
            flush_tlb();
    }

    spin_unlock(&mm->lock);
    return rc;
}
