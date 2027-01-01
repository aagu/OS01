#ifndef _ARCH_AARCH64_USER_VM_LEAF_H
#define _ARCH_AARCH64_USER_VM_LEAF_H

/*
 * AArch64 anonymous-VM leaf adapter (private header).
 *
 * The anonymous policy (kernel/arch/aarch64/memory/user_vm_policy.c)
 * reasons about a user leaf in three semantic states.  The M3 backend
 * exposes them as three different return shapes:
 *
 *   0                       → PRESENT (valid descriptor, PA valid)
 *   -ENOENT                 → ABSENT  (no leaf at the VA)
 *   AARCH64_PT_EPROT_NONE   → STASHED (PA preserved, VALID clear)
 *
 * The adapter in kernel/arch/aarch64/memory/user_vm_leaf.c is the only
 * place that translates those shapes; the policy never reads ESR, a
 * descriptor or an M3 sentinel.  The caller owns the root and must
 * have detached it from TTBR0 before calling a mutating entry (same
 * contract as the M3 user-root branch).
 *
 * This header does NOT pull in the backend header: consumers name the
 * leaf states without dragging the M3 surface along.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Tri-state of one user virtual-address leaf. */
enum user_vm_leaf_state {
    USER_VM_ABSENT = 0,     /* no descriptor at the VA */
    USER_VM_PRESENT,        /* valid, user-accessible descriptor */
    USER_VM_STASHED,        /* PROT_NONE stash: PA preserved, VALID clear */
};

struct user_vm_leaf {
    enum user_vm_leaf_state state;
    uint64_t                pa;      /* valid for PRESENT and STASHED */
    uint32_t                flags;   /* VM_* semantic word (STASHED: VM_PROTNONE) */
};

/* Policy invariant failure: log the reason and stop the kernel.
 * Reached only when a commit-time check contradicts an earlier
 * preflight (the policy never repairs a broken invariant). */
_Noreturn void arch_user_vm_invariant(const char *reason);

/* Query one leaf.  Always returns 0 on success and fills *out with
 * one of the three states; returns the backend error unchanged for
 * any other failure (-EINVAL for a bad VA/window, -EBUSY if the root
 * is busy on a read, etc.). */
int arch_user_vm_query(uint64_t *root, uint64_t va, struct user_vm_leaf *out);

/* Remove one leaf.  Returns 0 when a PRESENT or STASHED leaf was
 * removed and fills *out with the state it had plus the PA that was
 * removed.  The caller holds release responsibility (borrowed types
 * keep the PA with the original owner; staging-only callers must not
 * free a PA still owned by another root).  An ABSENT leaf returns 0
 * with *out->state == USER_VM_ABSENT and pa == 0.  Other failures
 * pass through unchanged. */
struct aarch64_vmm_user_batch;

int arch_user_vm_remove(uint64_t *root, uint64_t va, struct user_vm_leaf *out);
int arch_user_vm_remove_batch(const struct aarch64_vmm_user_batch *batch,
                              uint64_t va, struct user_vm_leaf *out);

/* Checked replacement of one shared COW leaf with a private copy.
 * Implemented by the AArch64 leaf adapter on top of the M3 backend:
 * requires a detached managed user root, a present RO/NX leaf at va
 * whose PA is exactly old_pa, and a different allocated new_pa; the
 * new leaf is RW/NX.  The M3 break-before-make branch does the PA
 * change and the caller keeps ownership of old_pa (nothing is freed). */
int arch_user_vm_replace_cow(uint64_t *root, uint64_t va, uint64_t old_pa,
                             uint64_t new_pa);

/* Walk all PRESENT and STASHED leaves in [start_va, end_va) in ascending
 * VA order.  A non-zero callback return stops the walk and is returned
 * verbatim (< 0 error, > 0 early stop). */
typedef int (*user_vm_leaf_cb_t)(uint64_t va,
                                 const struct user_vm_leaf *leaf,
                                 void *ctx);
int arch_user_vm_walk(uint64_t *root, uint64_t start_va, uint64_t end_va,
                      user_vm_leaf_cb_t cb, void *ctx);
int arch_user_vm_teardown(uint64_t *root, user_vm_leaf_cb_t cb, void *ctx);

#endif /* _ARCH_AARCH64_USER_VM_LEAF_H */
