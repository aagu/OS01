#ifndef OS01_X86_USER_RESIDENT_MOCK_H
#define OS01_X86_USER_RESIDENT_MOCK_H

/* Shared x86_user_resident_* mock implementation for host harnesses that
 * model page tables via vmm_pt_walk / x86_vmm_take_4k / x86_vmm_has_2m /
 * x86_vmm_take_2m and link the real kernel/memory/user_resident.c.
 *
 * Including TU must already provide:
 *   - vmm_pt_walk, x86_vmm_take_4k, x86_vmm_has_2m, x86_vmm_take_2m
 *   - page_cow_put, free_4k_page
 *   - static bool mock_peek_2m(uint64_t *root, uint64_t va, uint64_t *entry_out)
 *   - static void mock_free_2m(uint64_t pa)
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <memory/vma.h>
#include <memory/user_resident.h>
#include <arch/x86_64/pte.h>
#include <arch/x86_64/vmm.h>

int pmm_cow_release(uint64_t phys, bool *last)
{
    bool is_last = page_cow_put(phys);
    if (last)
        *last = is_last;
    return 0;
}

_Noreturn void x86_user_resident_invariant(const char *reason)
{
    (void)reason;
    abort();
}

int x86_user_resident_query(uint64_t *root, uint64_t va,
                            const struct vm_area_struct *vma,
                            struct user_resident_leaf *out)
{
    if (!root || !out)
        return -EINVAL;
    *out = (struct user_resident_leaf){0};

    if ((va >> PAGE_PGD_SHIFT) >= 256)
        return -EINVAL;

    uint64_t pmd_entry = 0;
    if (x86_vmm_has_2m(root, va) && mock_peek_2m(root, va, &pmd_entry)) {
        if (!(pmd_entry & PAGE_USER) ||
            (pmd_entry & (PAGE_COW | PAGE_PROTNONE)))
            return -EINVAL;
        uint64_t base_va = va & PAGE_2M_MASK;
        enum user_resident_owner owner = USER_RESIDENT_EXCLUSIVE;
        if (vma) {
            if (vma->vm_start > base_va ||
                vma->vm_end < base_va + PAGE_2M_SIZE)
                return -EINVAL;
            if (vma->vm_shared_backing != NULL)
                return -EINVAL;
            if (vma->vm_flags & VMA_IO)
                owner = USER_RESIDENT_DEVICE;
        }
        struct user_resident_leaf cand = {
            .va    = base_va,
            .pa    = x86_pte_2m_pa(pmd_entry),
            .span  = USER_RESIDENT_SPAN_2M,
            .state = USER_RESIDENT_PRESENT,
            .owner = owner,
        };
        int rc = user_resident_validate(&cand);
        if (rc < 0)
            return rc;
        *out = cand;
        return 0;
    }

    uint64_t *pte_ptr = vmm_pt_walk(root, va, 0, 0);
    if (!pte_ptr)
        return 0;
    uint64_t pte = *pte_ptr;
    if (!(pte & (PAGE_VALID | PAGE_PROTNONE)))
        return 0;
    if ((pte & PAGE_VALID) && (pte & PAGE_PROTNONE))
        return -EINVAL;

    uint64_t base_va = va & PAGE_4K_MASK;
    bool is_cow = (pte & PAGE_COW) != 0;
    enum user_resident_owner owner;
    if (vma) {
        if (vma->vm_start > base_va || vma->vm_end <= base_va)
            return -EINVAL;
        bool is_io = (vma->vm_flags & VMA_IO) != 0;
        bool is_backing = (vma->vm_shared_backing != NULL);
        if ((is_io && is_backing) || ((is_io || is_backing) && is_cow))
            return -EINVAL;
        if (is_io)
            owner = USER_RESIDENT_DEVICE;
        else if (is_backing)
            owner = USER_RESIDENT_BACKING;
        else if (is_cow)
            owner = USER_RESIDENT_COW;
        else
            owner = USER_RESIDENT_EXCLUSIVE;
    } else {
        owner = is_cow ? USER_RESIDENT_COW : USER_RESIDENT_EXCLUSIVE;
    }

    struct user_resident_leaf cand = {
        .va    = base_va,
        .pa    = x86_pte_4k_pa(pte),
        .span  = USER_RESIDENT_SPAN_4K,
        .state = (pte & PAGE_VALID) ? USER_RESIDENT_PRESENT : USER_RESIDENT_STASHED,
        .owner = owner,
    };
    int rc = user_resident_validate(&cand);
    if (rc < 0)
        return rc;
    *out = cand;
    return 0;
}

int x86_user_resident_take(uint64_t *root, uint64_t va,
                           const struct vm_area_struct *vma,
                           struct user_resident_leaf *out, uint64_t *old_word)
{
    int rc = x86_user_resident_query(root, va, vma, out);
    if (rc < 0)
        return rc;
    if (out->state == USER_RESIDENT_ABSENT) {
        if (old_word)
            *old_word = 0;
        return 0;
    }
    uint64_t old = 0;
    if (out->span == USER_RESIDENT_SPAN_2M)
        old = x86_vmm_take_2m(root, out->va);
    else
        old = x86_vmm_take_4k(root, out->va);
    if (old_word)
        *old_word = old;
    return 0;
}

void x86_user_resident_finish(struct user_resident_leaf *leaf)
{
    if (!leaf || leaf->state == USER_RESIDENT_ABSENT)
        return;
    if (user_resident_release(leaf, mock_free_2m) < 0)
        x86_user_resident_invariant("mock finish failed");
}

#endif /* OS01_X86_USER_RESIDENT_MOCK_H */
