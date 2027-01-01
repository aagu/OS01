/* kernel/memory/pt_tree.c — arch-neutral 4-level 512-way page-table tree walker. */

#include <memory/pt_tree.h>

void pt_tree_teardown_user(uint64_t *root,
                           const struct pt_tree_ops *ops,
                           pt_tree_teardown_leaf_fn on_l3_leaf,
                           pt_tree_teardown_leaf_fn on_l2_huge_leaf,
                           void *ctx)
{
    if (!root || !ops || !ops->is_table || !ops->table_pa || !ops->pa_to_va)
        return;

    uint16_t l0_limit = ops->user_l0_limit;
    if (l0_limit > PT_TREE_ENTRIES)
        l0_limit = PT_TREE_ENTRIES;

    for (uint32_t i0 = 0; i0 < l0_limit; i0++) {
        uint64_t e0 = root[i0];
        if (!ops->is_table(e0, 0))
            continue;

        uint64_t l1_pa = ops->table_pa(e0);
        uint64_t *l1 = ops->pa_to_va(ctx, l1_pa);
        uint64_t va0 = (uint64_t)i0 << PT_TREE_L0_SHIFT;

        for (uint32_t i1 = 0; i1 < PT_TREE_ENTRIES; i1++) {
            uint64_t e1 = l1[i1];
            if (!ops->is_table(e1, 1))
                continue;

            uint64_t l2_pa = ops->table_pa(e1);
            uint64_t *l2 = ops->pa_to_va(ctx, l2_pa);
            uint64_t va1 = va0 | ((uint64_t)i1 << PT_TREE_L1_SHIFT);

            for (uint32_t i2 = 0; i2 < PT_TREE_ENTRIES; i2++) {
                uint64_t e2 = l2[i2];
                uint64_t va2 = va1 | ((uint64_t)i2 << PT_TREE_L2_SHIFT);

                if (ops->is_l2_huge_leaf && ops->is_l2_huge_leaf(e2)) {
                    if (on_l2_huge_leaf)
                        on_l2_huge_leaf(ctx, va2, &l2[i2]);
                    l2[i2] = 0;
                    continue;
                }

                if (!ops->is_table(e2, 2))
                    continue;

                uint64_t l3_pa = ops->table_pa(e2);
                uint64_t *l3 = ops->pa_to_va(ctx, l3_pa);

                for (uint32_t i3 = 0; i3 < PT_TREE_ENTRIES; i3++) {
                    uint64_t e3 = l3[i3];
                    if (ops->is_leaf_present && ops->is_leaf_present(e3)) {
                        uint64_t va3 = va2 | ((uint64_t)i3 << PT_TREE_L3_SHIFT);
                        if (on_l3_leaf)
                            on_l3_leaf(ctx, va3, &l3[i3]);
                        l3[i3] = 0;
                    } else if (e3 != 0) {
                        l3[i3] = 0;
                    }
                }

                l2[i2] = 0;
                if (ops->free_table)
                    ops->free_table(ctx, l3_pa, 3);
            }

            l1[i1] = 0;
            if (ops->free_table)
                ops->free_table(ctx, l2_pa, 2);
        }

        root[i0] = 0;
        if (ops->free_table)
            ops->free_table(ctx, l1_pa, 1);
    }

    if (ops->sync_stores)
        ops->sync_stores(ctx);
}
