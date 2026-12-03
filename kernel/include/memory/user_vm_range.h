#ifndef _KERNEL_MEMORY_USER_VM_RANGE_H
#define _KERNEL_MEMORY_USER_VM_RANGE_H

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <list.h>
#include <memory/vma.h>

enum user_vm_edit_kind {
    USER_VM_REMOVE = 0,
    USER_VM_REPLACE,
    USER_VM_PROTECT,
};

struct user_vm_edit_ops {
    int (*check_range)(void *ctx, enum user_vm_edit_kind kind,
                       uint64_t start, uint64_t end);
    int (*check_vma)(void *ctx, enum user_vm_edit_kind kind,
                     const vma_t *vma, uint64_t prot);
    bool (*advance_split_offset)(void *ctx, const vma_t *vma);
    void (*withdraw)(void *ctx, const vma_t *old, uint64_t lo, uint64_t hi);
    void (*protect)(void *ctx, uint64_t start, uint64_t end, uint64_t prot);
    void (*removed)(void *ctx, enum user_vm_edit_kind kind,
                    const vma_t *old, uint64_t lo, uint64_t hi);
};

struct user_vm_edit {
    mm_t *mm;
    const struct user_vm_edit_ops *ops;
    void *ctx;
    uint64_t start;
    uint64_t end;
    uint64_t prot;
    enum user_vm_edit_kind kind;
    vma_t *spare[2];
    uint8_t spare_needed;
    bool checked;
    bool prepared;
};

int user_vm_edit_check(mm_t *mm, uint64_t start, uint64_t end,
                       enum user_vm_edit_kind kind, uint64_t prot,
                       const struct user_vm_edit_ops *ops, void *ctx,
                       struct user_vm_edit *edit);
int user_vm_edit_prepare(struct user_vm_edit *edit);
void user_vm_edit_cancel(struct user_vm_edit *edit);
void user_vm_edit_commit(struct user_vm_edit *edit, list_t *retired);
void user_vm_retired_put(list_t *retired);

/* Compute the 4 KiB page index for `va` within `vma`.
 * Allows `va == vma->vm_end` (exclusive end index) and rejects
 * out-of-range VAs or page-index addition overflow. */
static inline int user_vm_vma_index(const vma_t *vma, uint64_t va,
                                    uint64_t *index)
{
    if (!vma || !index)
        return -EINVAL;
    if (vma->vm_start > vma->vm_end)
        return -EINVAL;
    if (va < vma->vm_start || va > vma->vm_end)
        return -EINVAL;

    uint64_t delta_pages = (va - vma->vm_start) >> 12;
    if (vma->vm_pgoff > UINT64_MAX - delta_pages)
        return -EINVAL;

    *index = vma->vm_pgoff + delta_pages;
    return 0;
}

#endif /* _KERNEL_MEMORY_USER_VM_RANGE_H */
