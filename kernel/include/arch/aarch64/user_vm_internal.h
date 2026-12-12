#ifndef _ARCH_AARCH64_USER_VM_INTERNAL_H
#define _ARCH_AARCH64_USER_VM_INTERNAL_H

/*
 * AArch64 anonymous-VM policy ↔ fork shared internals (private).
 *
 * kernel/arch/aarch64/memory/user_vm_fork.c and user_vm_policy.c are
 * the two physical owners of the VMA metadata and direct-mapped root
 * accessor.  Residency lives directly in the 4-level page-table tree.
 */

#include <stdint.h>

#include <memory/vma.h>   /* complete vma_t for the ref helpers */

struct mm_struct;
typedef struct mm_struct mm_t;

/* Managed user root of mm as a raw page-table pointer (the mm's pgdir
 * direct-mapped).  Policy entry points and the fork transaction both
 * reach the M3 primitives through it. */
uint64_t *aarch64_user_vm_root_va(mm_t *mm);

/* Shared no-file VMA drain: unlink and free every VMA node of mm.
 * Used by fork rollback (child metadata reset) and user_vm_destroy. */
void aarch64_user_vm_free_vmas(mm_t *mm);

/* VMA reference transaction: every construction that copies or splits
 * a fragment acquires one node + one shared-object reference for the
 * new fragment; every removal path releases both through the put
 * helper.  NULL members are skipped. */
void aarch64_user_vm_vma_get_refs(vma_t *v);
void aarch64_user_vm_vma_put_refs(vma_t *v);

#endif /* _ARCH_AARCH64_USER_VM_INTERNAL_H */
