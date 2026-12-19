#ifndef _KERNEL_MEMORY_USER_VM_HEAP_H
#define _KERNEL_MEMORY_USER_VM_HEAP_H

#include <stdbool.h>
#include <stdint.h>
#include <memory/user_resident.h>
#include <memory/user_vm_cow.h>
#include <memory/user_vm_fault.h>
#include <memory/vma.h>

struct user_vm_heap_ops {
    enum user_vm_commit_mode mode;
    uint64_t heap_limit;
    bool vma_end_page_aligned;

    int (*alloc_log)(void *ctx, uint64_t pages, void **log_out);
    void (*free_log)(void *ctx, void *log);
    bool (*leaf_occupied)(void *ctx, uint64_t va);
    /* Optional DEMAND-mode guard: true iff [start_va, end_va) holds any
     * existing leaf (present or stashed).  A demand heap grows its VMA
     * without touching leaves, so a foreign image/interpreter leaf in
     * the window must refuse the whole grow instead of letting later
     * faults collide with it. */
    bool (*range_occupied)(void *ctx, uint64_t start_va, uint64_t end_va);
    int (*map_new_page)(void *ctx, void *log, uint64_t va, uint64_t pa);
    void (*rollback_grow)(void *ctx, void *log);

    int (*query_tail)(void *ctx, uint64_t tail_va,
                      struct user_resident_leaf *leaf_out, bool *present_out);
    int (*install_tail_cow)(void *ctx, uint64_t tail_va,
                            const struct user_vm_cow *staged);
    void (*sync_tlb)(void *ctx);
    void (*zero_tail_bytes)(void *ctx, uint64_t tail_va, uint64_t keep_bytes);

    void (*withdraw_suffix)(void *ctx, uint64_t drop_start, uint64_t drop_end);
    void (*invariant_fail)(void *ctx, const char *reason);
};

int user_vm_heap_resize(mm_t *mm, uint64_t requested, uint64_t *result,
                        const struct user_vm_heap_ops *ops, void *ctx);

#endif /* _KERNEL_MEMORY_USER_VM_HEAP_H */
