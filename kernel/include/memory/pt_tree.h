#ifndef _KERNEL_MEMORY_PT_TREE_H
#define _KERNEL_MEMORY_PT_TREE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Arch-neutral 4-level 512-way page-table tree walker (L0->L1->L2->L3).
 *
 * Both x86_64 (PML4->PDPT->PD->PT) and AArch64 (4 KiB granule L0->L1->L2->L3)
 * share the exact 9-9-9-9-12 48-bit radix tree geometry. Architecture-specific
 * PTE bitfields, allocators, TLB/store barriers, and huge-page policies are
 * injected via struct pt_tree_ops.
 */

#define PT_TREE_ENTRIES 512u
#define PT_TREE_L0_SHIFT 39u
#define PT_TREE_L1_SHIFT 30u
#define PT_TREE_L2_SHIFT 21u
#define PT_TREE_L3_SHIFT 12u

struct pt_tree_ops {
    /* Non-leaf levels (level = 0, 1, 2): return true if pte points to a child table. */
    bool      (*is_table)(uint64_t pte, unsigned level);
    /* Optional L2 (level = 2) 2 MiB huge-page leaf predicate (NULL on 4K-only trees). */
    bool      (*is_l2_huge_leaf)(uint64_t pte);
    /* Extract physical address of a child table from a non-leaf table descriptor. */
    uint64_t  (*table_pa)(uint64_t pte);
    /* Translate a child table physical address to a kernel-accessible virtual pointer. */
    uint64_t *(*pa_to_va)(void *ctx, uint64_t table_pa);
    /* Leaf level (level = 3): return true if pte requires leaf callback handling.
     * Note: AArch64 must match both VALID=1 and VALID=0 && SOFTWARE_PROTNONE. */
    bool      (*is_leaf_present)(uint64_t pte);
    /* Encode a non-leaf table descriptor pointing to child_pa (lockstep walk only). */
    uint64_t  (*make_table_pte)(uint64_t child_pa, unsigned level);
    /* Allocate a zeroed 4 KiB child table page and return its physical address (0 on OOM). */
    uint64_t  (*alloc_table)(void *ctx, unsigned level);
    /* Free an empty 4 KiB child table page at level (1=L1, 2=L2, 3=L3). */
    void      (*free_table)(void *ctx, uint64_t table_pa, unsigned level);
    /* Optional hook invoked immediately after a new child table is linked at `level` (1, 2, 3). */
    int       (*on_child_table_created)(void *ctx, unsigned level, uint64_t child_pa);
    /* Optional store-ordering barrier invoked once after bulk teardown or walk mutations. */
    void      (*sync_stores)(void *ctx);
    /* Upper bound (exclusive) for L0 user-space index scan (typically 256). */
    uint16_t   user_l0_limit;
};

/* Teardown leaf callback.
 * Invoked BEFORE pt_tree_teardown_user() clears *pte_slot to 0, so callers such as
 * x86_mm_resident_take() may inspect or clear the slot themselves; the walker ensures
 * *pte_slot == 0 after the callback returns. */
typedef void (*pt_tree_teardown_leaf_fn)(void *ctx, uint64_t va, uint64_t *pte_slot);

/* Single-pass post-order teardown of all user-space leaves and intermediate tables
 * (L3, L2, L1) under `root`. Clears L0[0..user_l0_limit-1] and invokes ops->sync_stores
 * once at completion. Does NOT free `root` itself. */
void pt_tree_teardown_user(uint64_t *root,
                           const struct pt_tree_ops *ops,
                           pt_tree_teardown_leaf_fn on_l3_leaf,
                           pt_tree_teardown_leaf_fn on_l2_huge_leaf,
                           void *ctx);

/* Lockstep dual-tree leaf callback (used by fork()).
 * Return 0 to continue or a negative errno to abort immediately. */
typedef int (*pt_tree_lockstep_leaf_fn)(void *ctx, uint64_t va,
                                        uint64_t *parent_pte,
                                        uint64_t *child_pte);

/* Walk user-space entries of `parent_root` and `child_root` in lockstep,
 * allocating missing child intermediate tables on demand via ops->alloc_table
 * and ops->make_table_pte. Any newly created child table is linked into
 * `child_root` before invoking ops->on_child_table_created, so on failure
 * pt_tree_teardown_user(child_root, ...) reclaims all allocated tables cleanly. */
int pt_tree_walk_lockstep(uint64_t *parent_root,
                          uint64_t *child_root,
                          const struct pt_tree_ops *ops,
                          pt_tree_lockstep_leaf_fn on_l3_leaf,
                          pt_tree_lockstep_leaf_fn on_l2_huge_leaf,
                          void *ctx);

#endif /* _KERNEL_MEMORY_PT_TREE_H */
