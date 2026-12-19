/* kernel/memory/user_vm_heap.c — arch-neutral brk/heap resize transaction. */

#include <errno.h>
#include <stddef.h>
#include <memory/pmm.h>
#include <memory/user_vm_cow.h>
#include <memory/user_vm_fault.h>
#include <memory/user_vm_heap.h>
#include <memory/vm_area.h>
#include <memory/vma.h>
#include <sched/task.h>

int user_vm_heap_resize(mm_t *mm, uint64_t requested, uint64_t *result,
                        const struct user_vm_heap_ops *ops, void *ctx)
{
    if (!mm || !ops)
        return -EINVAL;

    if (requested == 0) {
        if (result)
            *result = mm->end_brk;
        return 0;
    }

    uint64_t start_brk = mm->start_brk;
    uint64_t end_brk = mm->end_brk;
    if (start_brk == 0)
        return -ENOMEM;
    if (requested < start_brk)
        return -EINVAL;
    if (requested > ops->heap_limit)
        return -ENOMEM;

    if (requested == end_brk) {
        if (result)
            *result = end_brk;
        return 0;
    }

    vma_t *heap_vma = vm_area_find_heap(mm);
    if (!heap_vma)
        return -ENOMEM;

    uint64_t aligned_old = (end_brk + PAGE_4K_SIZE - 1) & PAGE_4K_MASK;
    uint64_t aligned_new = (requested + PAGE_4K_SIZE - 1) & PAGE_4K_MASK;
    if (aligned_new < requested || aligned_new > ops->heap_limit)
        aligned_new = ops->heap_limit;

    uint64_t target_vma_end = ops->vma_end_page_aligned ? aligned_new
                                                        : requested;

    if (requested > end_brk) {
        if (aligned_new <= aligned_old) {
            mm->end_brk = requested;
            heap_vma->vm_end = target_vma_end;
            if (result)
                *result = requested;
            return 0;
        }

        if (ops->mode == USER_VM_DEMAND) {
            /* Demand growth only extends the VMA; refuse if the new
             * pages are already occupied by a foreign leaf (for
             * example an ELF interpreter placed in the heap window). */
            if (ops->range_occupied &&
                ops->range_occupied(ctx, aligned_old, aligned_new))
                return -ENOMEM;
            mm->end_brk = requested;
            heap_vma->vm_end = target_vma_end;
            if (result)
                *result = requested;
            return 0;
        }

        uint64_t grow_pages = (aligned_new - aligned_old) >> PAGE_4K_SHIFT;
        void *log = NULL;
        int rc = ops->alloc_log(ctx, grow_pages, &log);
        if (rc != 0)
            return rc;

        for (uint64_t va = aligned_old; va < aligned_new;
             va += PAGE_4K_SIZE) {
            if (ops->leaf_occupied(ctx, va)) {
                ops->rollback_grow(ctx, log);
                ops->free_log(ctx, log);
                return -ENOMEM;
            }
            struct user_vm_candidate cand;
            rc = user_vm_prepare_page(heap_vma, va, USER_VM_FILL_ZERO, &cand);
            if (rc != 0) {
                ops->rollback_grow(ctx, log);
                ops->free_log(ctx, log);
                return rc;
            }
            rc = ops->map_new_page(ctx, log, va, cand.pa);
            if (rc != 0) {
                user_vm_cancel_page(&cand);
                ops->rollback_grow(ctx, log);
                ops->free_log(ctx, log);
                return rc;
            }
        }

        ops->free_log(ctx, log);
        mm->end_brk = requested;
        heap_vma->vm_end = target_vma_end;
        if (result)
            *result = requested;
        return 0;
    }

    /* Shrink: privatize retained COW tail (if present), zero unused tail
     * bytes, withdraw dropped full pages, then publish break/VMA end. */
    uint64_t new_page_base = requested & PAGE_4K_MASK;
    uint64_t keep_bytes = requested - new_page_base;
    if (keep_bytes > 0) {
        struct user_resident_leaf tail_leaf = {0};
        bool present = false;
        int rc = ops->query_tail(ctx, new_page_base, &tail_leaf, &present);
        if (rc != 0)
            return rc;
        if (present) {
            if (tail_leaf.owner == USER_RESIDENT_COW) {
                struct user_vm_cow staged;
                rc = user_vm_cow_prepare(&tail_leaf, &staged);
                if (rc != 0) {
                    if (rc == -ENOMEM)
                        return -ENOMEM;
                    if (rc == -EINVAL && ops->invariant_fail)
                        ops->invariant_fail(ctx, "heap shrink tail cow: zero refs");
                    return -EFAULT;
                }
                rc = ops->install_tail_cow(ctx, new_page_base, &staged);
                if (rc != 0) {
                    user_vm_cow_cancel(&staged);
                    return rc;
                }
                if (ops->sync_tlb)
                    ops->sync_tlb(ctx);
                if (user_vm_cow_finish(&staged) < 0 && ops->invariant_fail)
                    ops->invariant_fail(ctx, "heap shrink tail cow finish failed");
            }
            ops->zero_tail_bytes(ctx, new_page_base, keep_bytes);
        }
    }

    if (aligned_new < aligned_old)
        ops->withdraw_suffix(ctx, aligned_new, aligned_old);

    mm->end_brk = requested;
    heap_vma->vm_end = target_vma_end;
    if (result)
        *result = requested;
    return 0;
}
