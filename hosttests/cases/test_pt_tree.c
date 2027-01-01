/* @os01-test
 * id: test_pt_tree
 * layer: host
 * subsystem: memory
 * timing: strict
 * tier: pr
 * link: pt-tree
 * scenarios: [memory.pt_tree.host]
 */

#include "test_framework.h"
#include <errno.h>
#include <memory/pt_tree.h>

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define FAKE_VALID     (1ULL << 0)
#define FAKE_HUGE      (1ULL << 7)
#define FAKE_PROTNONE  (1ULL << 58)
#define FAKE_ADDR_MASK 0x0000FFFFFFFFF000ULL

/* Host-backed fake table pool indexed by small 4K-aligned fake PAs. */
#define MAX_FAKE_TABLES 64

struct fake_pt_env {
    uint64_t *tables[MAX_FAKE_TABLES];
    bool      allocated[MAX_FAKE_TABLES];
    int       alloc_count;
    int       alloc_calls;
    int       fail_alloc_at;         /* 1-based alloc_calls to return 0 (OOM) */
    int       fail_created_at_level; /* level (1..3) to fail on_child_table_created */
    int       created_by_level[4];
    int       free_count_by_level[4];
    int       l3_leaf_count;
    int       l2_huge_count;
    int       sync_count;
    bool      slot_readable_in_cb;
    uint64_t  last_leaf_va;
    uint64_t  last_huge_va;
};

static uint64_t fake_alloc_table_raw(struct fake_pt_env *env)
{
    for (int i = 1; i < MAX_FAKE_TABLES; i++) {
        if (!env->allocated[i]) {
            env->tables[i] = (uint64_t *)calloc(PT_TREE_ENTRIES, sizeof(uint64_t));
            env->allocated[i] = true;
            env->alloc_count++;
            return (uint64_t)i << 12;
        }
    }
    return 0;
}

static uint64_t fake_ops_alloc_table(void *ctx, unsigned level)
{
    (void)level;
    struct fake_pt_env *env = (struct fake_pt_env *)ctx;
    env->alloc_calls++;
    if (env->fail_alloc_at > 0 && env->alloc_calls == env->fail_alloc_at)
        return 0;
    return fake_alloc_table_raw(env);
}

static uint64_t fake_make_table_pte(uint64_t child_pa, unsigned level)
{
    (void)level;
    return child_pa | FAKE_VALID;
}

static int fake_on_child_table_created(void *ctx, unsigned level, uint64_t child_pa)
{
    (void)child_pa;
    struct fake_pt_env *env = (struct fake_pt_env *)ctx;
    env->created_by_level[level]++;
    if (env->fail_created_at_level > 0 && (int)level == env->fail_created_at_level)
        return -EIO;
    return 0;
}

static bool fake_is_table(uint64_t pte, unsigned level)
{
    (void)level;
    return (pte & FAKE_VALID) != 0 && (pte & FAKE_HUGE) == 0;
}

static bool fake_is_l2_huge(uint64_t pte)
{
    return (pte & FAKE_VALID) != 0 && (pte & FAKE_HUGE) != 0;
}

static uint64_t fake_table_pa(uint64_t pte)
{
    return pte & FAKE_ADDR_MASK;
}

static uint64_t *fake_pa_to_va(void *ctx, uint64_t pa)
{
    struct fake_pt_env *env = (struct fake_pt_env *)ctx;
    uint64_t idx = pa >> 12;
    if (idx == 0 || idx >= MAX_FAKE_TABLES)
        return NULL;
    return env->tables[idx];
}

static bool fake_is_leaf_present(uint64_t pte)
{
    return (pte & (FAKE_VALID | FAKE_PROTNONE)) != 0;
}

static void fake_free_table(void *ctx, uint64_t table_pa, unsigned level)
{
    struct fake_pt_env *env = (struct fake_pt_env *)ctx;
    uint64_t idx = table_pa >> 12;
    assert_true(idx > 0 && idx < MAX_FAKE_TABLES);
    assert_true(env->allocated[idx]);
    free(env->tables[idx]);
    env->tables[idx] = NULL;
    env->allocated[idx] = false;
    env->alloc_count--;
    env->free_count_by_level[level]++;
}

static void fake_sync_stores(void *ctx)
{
    struct fake_pt_env *env = (struct fake_pt_env *)ctx;
    env->sync_count++;
}

static void fake_on_l3_leaf(void *ctx, uint64_t va, uint64_t *pte_slot)
{
    struct fake_pt_env *env = (struct fake_pt_env *)ctx;
    /* Slot must still be readable (not pre-zeroed) when callback runs. */
    if (*pte_slot != 0)
        env->slot_readable_in_cb = true;
    env->l3_leaf_count++;
    env->last_leaf_va = va;
}

static void fake_on_l2_huge(void *ctx, uint64_t va, uint64_t *pte_slot)
{
    struct fake_pt_env *env = (struct fake_pt_env *)ctx;
    assert_true((*pte_slot & FAKE_HUGE) != 0);
    env->l2_huge_count++;
    env->last_huge_va = va;
}

static int fake_lockstep_l3_copy(void *ctx, uint64_t va,
                                 uint64_t *parent_pte, uint64_t *child_pte)
{
    struct fake_pt_env *env = (struct fake_pt_env *)ctx;
    *child_pte = *parent_pte;
    env->l3_leaf_count++;
    env->last_leaf_va = va;
    return 0;
}

static int fake_lockstep_l2_huge_copy(void *ctx, uint64_t va,
                                      uint64_t *parent_pte, uint64_t *child_pte)
{
    struct fake_pt_env *env = (struct fake_pt_env *)ctx;
    *child_pte = *parent_pte;
    env->l2_huge_count++;
    env->last_huge_va = va;
    return 0;
}

static const struct pt_tree_ops g_fake_ops = {
    .is_table               = fake_is_table,
    .is_l2_huge_leaf        = fake_is_l2_huge,
    .table_pa               = fake_table_pa,
    .pa_to_va               = fake_pa_to_va,
    .is_leaf_present        = fake_is_leaf_present,
    .make_table_pte         = fake_make_table_pte,
    .alloc_table            = fake_ops_alloc_table,
    .free_table             = fake_free_table,
    .on_child_table_created = fake_on_child_table_created,
    .sync_stores            = fake_sync_stores,
    .user_l0_limit          = 256,
};

static void test_teardown_empty_root(void)
{
    struct fake_pt_env env;
    memset(&env, 0, sizeof(env));
    uint64_t root[PT_TREE_ENTRIES];
    memset(root, 0, sizeof(root));

    pt_tree_teardown_user(root, &g_fake_ops, fake_on_l3_leaf, fake_on_l2_huge, &env);
    assert_eq(env.l3_leaf_count, 0);
    assert_eq(env.l2_huge_count, 0);
    assert_eq(env.sync_count, 1);
}

static void test_teardown_sparse_huge_protnone_and_kernel_guard(void)
{
    struct fake_pt_env env;
    memset(&env, 0, sizeof(env));
    uint64_t root[PT_TREE_ENTRIES];
    memset(root, 0, sizeof(root));

    /* Populate user entry at L0=1, L1=2, L2=3 (4K leaves) and L2=4 (2M huge leaf). */
    uint64_t l1_pa = fake_alloc_table_raw(&env);
    uint64_t l2_pa = fake_alloc_table_raw(&env);
    uint64_t l3_pa = fake_alloc_table_raw(&env);
    root[1] = l1_pa | FAKE_VALID;
    fake_pa_to_va(&env, l1_pa)[2] = l2_pa | FAKE_VALID;
    fake_pa_to_va(&env, l2_pa)[3] = l3_pa | FAKE_VALID;
    fake_pa_to_va(&env, l2_pa)[4] = 0x200000ULL | FAKE_VALID | FAKE_HUGE;

    /* One valid leaf at i3=5 and one PROT_NONE stashed leaf at i3=9. */
    uint64_t *l3 = fake_pa_to_va(&env, l3_pa);
    l3[5] = 0x10000ULL | FAKE_VALID;
    l3[9] = 0x20000ULL | FAKE_PROTNONE;

    /* Kernel half sentinel at L0=256 MUST remain untouched. */
    root[256] = 0xDEADB000ULL | FAKE_VALID;

    pt_tree_teardown_user(root, &g_fake_ops, fake_on_l3_leaf, fake_on_l2_huge, &env);

    assert_true(env.slot_readable_in_cb);
    assert_eq(env.l3_leaf_count, 2);
    assert_eq(env.l2_huge_count, 1);
    assert_eq(env.free_count_by_level[3], 1);
    assert_eq(env.free_count_by_level[2], 1);
    assert_eq(env.free_count_by_level[1], 1);
    assert_eq(env.alloc_count, 0);
    assert_eq(env.sync_count, 1);

    uint64_t expected_leaf_va = (1ULL << 39) | (2ULL << 30) | (3ULL << 21) | (9ULL << 12);
    uint64_t expected_huge_va = (1ULL << 39) | (2ULL << 30) | (4ULL << 21);
    assert_eq(env.last_leaf_va, expected_leaf_va);
    assert_eq(env.last_huge_va, expected_huge_va);

    /* User L0 cleared, kernel L0 preserved. */
    assert_eq(root[1], 0ULL);
    assert_eq(root[256], 0xDEADB000ULL | FAKE_VALID);
}

static void build_sample_parent_tree(struct fake_pt_env *env, uint64_t *parent_root)
{
    uint64_t l1_pa = fake_alloc_table_raw(env);
    uint64_t l2_pa = fake_alloc_table_raw(env);
    uint64_t l3_pa = fake_alloc_table_raw(env);
    parent_root[1] = l1_pa | FAKE_VALID;
    fake_pa_to_va(env, l1_pa)[2] = l2_pa | FAKE_VALID;
    fake_pa_to_va(env, l2_pa)[3] = l3_pa | FAKE_VALID;
    fake_pa_to_va(env, l2_pa)[4] = 0x400000ULL | FAKE_VALID | FAKE_HUGE;

    uint64_t *l3 = fake_pa_to_va(env, l3_pa);
    l3[5] = 0x10000ULL | FAKE_VALID;
    l3[9] = 0x20000ULL | FAKE_PROTNONE;

    /* Kernel half sentinel must not be visited or cloned. */
    parent_root[256] = 0xCAFE0000ULL | FAKE_VALID;
}

static void test_lockstep_clone_and_huge_leaf(void)
{
    struct fake_pt_env env;
    memset(&env, 0, sizeof(env));
    uint64_t parent_root[PT_TREE_ENTRIES];
    uint64_t child_root[PT_TREE_ENTRIES];
    memset(parent_root, 0, sizeof(parent_root));
    memset(child_root, 0, sizeof(child_root));

    build_sample_parent_tree(&env, parent_root);
    assert_eq(env.alloc_count, 3);

    int rc = pt_tree_walk_lockstep(parent_root, child_root, &g_fake_ops,
                                   fake_lockstep_l3_copy,
                                   fake_lockstep_l2_huge_copy, &env);
    assert_eq(rc, 0);
    assert_eq(env.alloc_count, 6);
    assert_eq(env.created_by_level[1], 1);
    assert_eq(env.created_by_level[2], 1);
    assert_eq(env.created_by_level[3], 1);
    assert_eq(env.l3_leaf_count, 2);
    assert_eq(env.l2_huge_count, 1);
    assert_eq(env.sync_count, 1);
    assert_eq(child_root[256], 0ULL);

    /* Verify cloned child tree contents directly. */
    uint64_t *cl1 = fake_pa_to_va(&env, fake_table_pa(child_root[1]));
    uint64_t *cl2 = fake_pa_to_va(&env, fake_table_pa(cl1[2]));
    uint64_t *cl3 = fake_pa_to_va(&env, fake_table_pa(cl2[3]));
    assert_eq(cl2[4], 0x400000ULL | FAKE_VALID | FAKE_HUGE);
    assert_eq(cl3[5], 0x10000ULL | FAKE_VALID);
    assert_eq(cl3[9], 0x20000ULL | FAKE_PROTNONE);

    /* Teardown both trees: zero leaked tables. */
    pt_tree_teardown_user(child_root, &g_fake_ops, NULL, NULL, &env);
    pt_tree_teardown_user(parent_root, &g_fake_ops, NULL, NULL, &env);
    assert_eq(env.alloc_count, 0);
}

static void test_lockstep_alloc_oom_rollback(void)
{
    struct fake_pt_env env;
    memset(&env, 0, sizeof(env));
    uint64_t parent_root[PT_TREE_ENTRIES];
    uint64_t child_root[PT_TREE_ENTRIES];
    memset(parent_root, 0, sizeof(parent_root));
    memset(child_root, 0, sizeof(child_root));

    build_sample_parent_tree(&env, parent_root);
    /* Fail the 3rd child table allocation (L3). */
    env.fail_alloc_at = 3;

    int rc = pt_tree_walk_lockstep(parent_root, child_root, &g_fake_ops,
                                   fake_lockstep_l3_copy,
                                   fake_lockstep_l2_huge_copy, &env);
    assert_eq(rc, -ENOMEM);
    assert_eq(env.alloc_count, 5); /* 3 parent + 2 child (L1, L2) */

    /* Teardown child reclaims L1 and L2 cleanly with zero leak. */
    pt_tree_teardown_user(child_root, &g_fake_ops, NULL, NULL, &env);
    assert_eq(env.alloc_count, 3);
    pt_tree_teardown_user(parent_root, &g_fake_ops, NULL, NULL, &env);
    assert_eq(env.alloc_count, 0);
}

static void test_lockstep_on_child_table_created_failure_rollback(void)
{
    struct fake_pt_env env;
    memset(&env, 0, sizeof(env));
    uint64_t parent_root[PT_TREE_ENTRIES];
    uint64_t child_root[PT_TREE_ENTRIES];
    memset(parent_root, 0, sizeof(parent_root));
    memset(child_root, 0, sizeof(child_root));

    build_sample_parent_tree(&env, parent_root);
    /* Fail on_child_table_created at L3 after child L3 is linked. */
    env.fail_created_at_level = 3;

    int rc = pt_tree_walk_lockstep(parent_root, child_root, &g_fake_ops,
                                   fake_lockstep_l3_copy,
                                   fake_lockstep_l2_huge_copy, &env);
    assert_eq(rc, -EIO);
    assert_eq(env.alloc_count, 6); /* 3 parent + 3 child (L1, L2, L3 linked) */

    /* Teardown child reclaims L3, L2, and L1 with zero leak. */
    pt_tree_teardown_user(child_root, &g_fake_ops, NULL, NULL, &env);
    assert_eq(env.alloc_count, 3);
    pt_tree_teardown_user(parent_root, &g_fake_ops, NULL, NULL, &env);
    assert_eq(env.alloc_count, 0);
}

HOST_CASE(pt_tree, test_teardown_empty_root, NULL, test_teardown_empty_root, NULL);
HOST_CASE(pt_tree, test_teardown_sparse_huge_protnone_and_kernel_guard, NULL, test_teardown_sparse_huge_protnone_and_kernel_guard, NULL);
HOST_CASE(pt_tree, test_lockstep_clone_and_huge_leaf, NULL, test_lockstep_clone_and_huge_leaf, NULL);
HOST_CASE(pt_tree, test_lockstep_alloc_oom_rollback, NULL, test_lockstep_alloc_oom_rollback, NULL);
HOST_CASE(pt_tree, test_lockstep_on_child_table_created_failure_rollback, NULL, test_lockstep_on_child_table_created_failure_rollback, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
