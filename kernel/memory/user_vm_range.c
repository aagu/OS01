/* kernel/memory/user_vm_range.c — arch-neutral VMA range edit transactions. */

#include <errno.h>
#include <stddef.h>
#include <string.h>
#include <kernel.h>
#include <list.h>
#include <fs/vfs.h>
#include <memory/pmm.h>
#include <memory/shared_backing.h>
#include <memory/slab.h>
#include <memory/user_vm_range.h>
#include <memory/vm_area.h>
#include <memory/vma.h>
#include <sched/task.h>

static bool should_advance_split(const struct user_vm_edit *edit,
                                 const vma_t *vma)
{
    if (edit->ops && edit->ops->advance_split_offset)
        return edit->ops->advance_split_offset(edit->ctx, vma);
    return vma->vm_file != NULL || vma->vm_shared_backing != NULL;
}

static void split_vma_with_spare(const struct user_vm_edit *edit,
                                 vma_t *left, uint64_t at, vma_t *right)
{
    memcpy(right, left, sizeof(*right));
    list_init(&right->list);
    right->vm_start = at;
    right->vm_end = left->vm_end;
    if (should_advance_split(edit, left)) {
        right->vm_pgoff =
            left->vm_pgoff + ((at - left->vm_start) >> PAGE_4K_SHIFT);
    }
    if (right->vm_file)
        vfs_node_get(right->vm_file);
    if (right->vm_shared_backing) {
        shared_backing_get(right->vm_shared_backing);
        if (right->vm_flags & VMA_SHARED_MAYWRITE)
            shared_backing_write_get(right->vm_shared_backing);
    }
    left->vm_end = at;
    vm_area_insert_sorted(edit->mm, right);
}

int user_vm_edit_check(mm_t *mm, uint64_t start, uint64_t end,
                       enum user_vm_edit_kind kind, uint64_t prot,
                       const struct user_vm_edit_ops *ops, void *ctx,
                       struct user_vm_edit *edit)
{
    if (!edit)
        return -EINVAL;
    memset(edit, 0, sizeof(*edit));

    if (!mm || !ops || start >= end)
        return -EINVAL;
    if ((start & (PAGE_4K_SIZE - 1)) || (end & (PAGE_4K_SIZE - 1)))
        return -EINVAL;
    if (kind != USER_VM_REMOVE && kind != USER_VM_REPLACE &&
        kind != USER_VM_PROTECT)
        return -EINVAL;

    if (ops->check_range) {
        int rc = ops->check_range(ctx, kind, start, end);
        if (rc != 0)
            return rc;
    }

    if (kind == USER_VM_PROTECT) {
        uint64_t scan_addr = start;
        vma_t *first = NULL;
        vma_t *last = NULL;

        for (list_t *pos = mm->vma_list.next; pos != &mm->vma_list;
             pos = pos->next) {
            vma_t *v = container_of(pos, vma_t, list);
            if (v->vm_end <= scan_addr)
                continue;
            if (v->vm_start >= end)
                break;
            if (v->vm_start > scan_addr)
                return -ENOMEM;
            if (ops->check_vma) {
                int rc = ops->check_vma(ctx, kind, v, prot);
                if (rc != 0)
                    return rc;
            }
            if (!first)
                first = v;
            last = v;
            scan_addr = v->vm_end;
            if (scan_addr >= end)
                break;
        }
        if (scan_addr < end || !first || !last)
            return -ENOMEM;

        bool need_start = first->vm_start < start;
        bool need_end = last->vm_end > end;
        edit->spare_needed = (uint8_t)((need_start ? 1 : 0) +
                                       (need_end ? 1 : 0));
    } else {
        bool need_right = false;
        for (list_t *pos = mm->vma_list.next; pos != &mm->vma_list;
             pos = pos->next) {
            vma_t *v = container_of(pos, vma_t, list);
            if (v->vm_end <= start)
                continue;
            if (v->vm_start >= end)
                break;
            if (ops->check_vma) {
                int rc = ops->check_vma(ctx, kind, v, prot);
                if (rc != 0)
                    return rc;
            }
            if (start > v->vm_start && end < v->vm_end)
                need_right = true;
        }
        edit->spare_needed = need_right ? 1 : 0;
    }

    edit->mm = mm;
    edit->ops = ops;
    edit->ctx = ctx;
    edit->start = start;
    edit->end = end;
    edit->prot = prot;
    edit->kind = kind;
    edit->checked = true;
    return 0;
}

int user_vm_edit_prepare(struct user_vm_edit *edit)
{
    if (!edit || !edit->checked || edit->prepared)
        return -EINVAL;

    for (uint8_t i = 0; i < edit->spare_needed; i++) {
        edit->spare[i] = (vma_t *)kmalloc(sizeof(vma_t));
        if (!edit->spare[i]) {
            for (uint8_t j = 0; j < i; j++) {
                kfree(edit->spare[j]);
                edit->spare[j] = NULL;
            }
            return -ENOMEM;
        }
    }

    edit->prepared = true;
    return 0;
}

static void free_spares(struct user_vm_edit *edit)
{
    for (int i = 0; i < 2; i++) {
        if (edit->spare[i]) {
            kfree(edit->spare[i]);
            edit->spare[i] = NULL;
        }
    }
}

void user_vm_edit_cancel(struct user_vm_edit *edit)
{
    if (!edit)
        return;

    free_spares(edit);
    edit->prepared = false;
    edit->checked = false;
}

static void commit_remove_or_replace(struct user_vm_edit *edit, list_t *retired)
{
    mm_t *mm = edit->mm;
    const struct user_vm_edit_ops *ops = edit->ops;
    uint64_t start = edit->start;
    uint64_t end = edit->end;
    vma_t *interior = NULL;
    uint64_t interior_start = 0;
    uint64_t interior_end = 0;

    list_t *pos = mm->vma_list.next;
    while (pos != &mm->vma_list) {
        vma_t *v = container_of(pos, vma_t, list);
        pos = pos->next;
        if (v->vm_end <= start)
            continue;
        if (v->vm_start >= end)
            break;

        uint64_t lo = (start > v->vm_start) ? start : v->vm_start;
        uint64_t hi = (end < v->vm_end) ? end : v->vm_end;

        if (ops->withdraw)
            ops->withdraw(edit->ctx, v, lo, hi);
        if (ops->removed)
            ops->removed(edit->ctx, edit->kind, v, lo, hi);

        if (lo <= v->vm_start && hi >= v->vm_end) {
            vm_area_unlink(v);
            if (retired)
                list_add_to_before(retired, &v->list);
        } else if (lo > v->vm_start && hi < v->vm_end) {
            interior = v;
            interior_start = lo;
            interior_end = hi;
        } else if (lo > v->vm_start) {
            v->vm_end = lo;
        } else {
            v->vm_pgoff += (hi - v->vm_start) >> PAGE_4K_SHIFT;
            v->vm_start = hi;
        }
    }

    if (interior && edit->spare[0]) {
        vma_t *right = edit->spare[0];
        edit->spare[0] = NULL;
        split_vma_with_spare(edit, interior, interior_end, right);
        interior->vm_end = interior_start;
    }

    free_spares(edit);
}

static void commit_protect(struct user_vm_edit *edit)
{
    mm_t *mm = edit->mm;
    const struct user_vm_edit_ops *ops = edit->ops;
    uint64_t start = edit->start;
    uint64_t end = edit->end;
    uint64_t prot_mask = VMA_PROT_READ | VMA_PROT_WRITE | VMA_PROT_EXEC;
    uint64_t new_prot = edit->prot & prot_mask;

    vma_t *first = NULL;
    vma_t *last = NULL;
    for (list_t *pos = mm->vma_list.next; pos != &mm->vma_list;
         pos = pos->next) {
        vma_t *v = container_of(pos, vma_t, list);
        if (v->vm_end <= start)
            continue;
        if (v->vm_start >= end)
            break;
        if (!first)
            first = v;
        last = v;
    }

    int si = 0;
    if (first && first->vm_start < start && edit->spare[si]) {
        vma_t *node = edit->spare[si];
        edit->spare[si++] = NULL;
        split_vma_with_spare(edit, first, start, node);
    }

    last = NULL;
    for (list_t *pos = mm->vma_list.next; pos != &mm->vma_list;
         pos = pos->next) {
        vma_t *v = container_of(pos, vma_t, list);
        if (v->vm_end <= start)
            continue;
        if (v->vm_start >= end)
            break;
        last = v;
    }
    if (last && last->vm_end > end && si < 2 && edit->spare[si]) {
        vma_t *node = edit->spare[si];
        edit->spare[si++] = NULL;
        split_vma_with_spare(edit, last, end, node);
    }

    for (list_t *pos = mm->vma_list.next; pos != &mm->vma_list;
         pos = pos->next) {
        vma_t *v = container_of(pos, vma_t, list);
        if (v->vm_end <= start)
            continue;
        if (v->vm_start >= end)
            break;
        v->vm_flags &= ~prot_mask;
        v->vm_flags |= new_prot;
    }

    if (ops->protect)
        ops->protect(edit->ctx, start, end, edit->prot);

    free_spares(edit);
}

void user_vm_edit_commit(struct user_vm_edit *edit, list_t *retired)
{
    if (!edit || !edit->checked || !edit->prepared)
        return;

    if (edit->kind == USER_VM_PROTECT)
        commit_protect(edit);
    else
        commit_remove_or_replace(edit, retired);

    edit->prepared = false;
    edit->checked = false;
}

void user_vm_retired_put(list_t *retired)
{
    if (!retired)
        return;

    while (!list_is_empty(retired)) {
        vma_t *v = container_of(retired->next, vma_t, list);
        list_del(&v->list);
        if (v->vm_shared_backing) {
            if (v->vm_flags & VMA_SHARED_MAYWRITE)
                shared_backing_write_put(v->vm_shared_backing);
            shared_backing_put(v->vm_shared_backing);
            v->vm_shared_backing = NULL;
        }
        if (v->vm_file) {
            vfs_node_put(v->vm_file);
            v->vm_file = NULL;
        }
        kfree(v);
    }
}
