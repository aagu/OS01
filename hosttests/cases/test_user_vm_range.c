/* @os01-test
 * id: test_user_vm_range
 * layer: host
 * subsystem: memory
 * timing: strict
 * tier: pr
 * link: user-vm-range
 * scenarios: [memory.user_vm.range_edit]
 */
/*
 * hosttests/cases/test_user_vm_range.c — Unit tests for the shared
 * arch-neutral VMA range edit transaction (kernel/memory/user_vm_range.c).
 */
#include "test_framework.h"

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <fs/vfs.h>
#include <memory/shared_backing.h>
#include <memory/user_vm_range.h>
#include <memory/vm_area.h>
#include <memory/vma.h>

#define BASE UINT64_C(0x40000000)

struct range_test_ctx {
    int check_range_calls;
    int check_vma_calls;
    int withdraw_calls;
    int protect_calls;
    int removed_calls;
    uint64_t last_removed_lo;
    uint64_t last_removed_hi;
    uint64_t last_removed_old_start;
    uint64_t last_removed_old_end;
    uint64_t last_removed_old_pgoff;
    uint64_t last_protect_start;
    uint64_t last_protect_end;
    bool advance_only_backed;
};

static int test_check_range(void *ctxp, enum user_vm_edit_kind kind,
                            uint64_t start, uint64_t end)
{
    struct range_test_ctx *ctx = ctxp;
    (void)kind;
    (void)start;
    (void)end;
    ctx->check_range_calls++;
    return 0;
}

static int test_check_vma(void *ctxp, enum user_vm_edit_kind kind,
                          const vma_t *vma, uint64_t prot)
{
    struct range_test_ctx *ctx = ctxp;
    (void)kind;
    (void)prot;
    ctx->check_vma_calls++;
    if (vma->vm_flags & VMA_IO)
        return -EINVAL;
    return 0;
}

static bool test_advance_split_offset(void *ctxp, const vma_t *vma)
{
    struct range_test_ctx *ctx = ctxp;
    if (ctx->advance_only_backed)
        return vma->vm_file != NULL || vma->vm_shared_backing != NULL;
    return true;
}

static void test_withdraw(void *ctxp, const vma_t *old,
                          uint64_t lo, uint64_t hi)
{
    struct range_test_ctx *ctx = ctxp;
    (void)old;
    (void)lo;
    (void)hi;
    ctx->withdraw_calls++;
}

static void test_protect(void *ctxp, uint64_t start, uint64_t end,
                         uint64_t prot)
{
    struct range_test_ctx *ctx = ctxp;
    (void)prot;
    ctx->protect_calls++;
    ctx->last_protect_start = start;
    ctx->last_protect_end = end;
}

static void test_removed(void *ctxp, enum user_vm_edit_kind kind,
                         const vma_t *old, uint64_t lo, uint64_t hi)
{
    struct range_test_ctx *ctx = ctxp;
    (void)kind;
    ctx->removed_calls++;
    ctx->last_removed_lo = lo;
    ctx->last_removed_hi = hi;
    ctx->last_removed_old_start = old->vm_start;
    ctx->last_removed_old_end = old->vm_end;
    ctx->last_removed_old_pgoff = old->vm_pgoff;
}

static const struct user_vm_edit_ops g_test_ops = {
    .check_range = test_check_range,
    .check_vma = test_check_vma,
    .advance_split_offset = test_advance_split_offset,
    .withdraw = test_withdraw,
    .protect = test_protect,
    .removed = test_removed,
};

static mm_t *make_mm(void)
{
    mm_t *mm = calloc(1, sizeof(*mm));
    assert_not_null(mm);
    list_init(&mm->vma_list);
    spin_init(&mm->lock);
    mm->pgdir = (uint64_t *)(uintptr_t)0x8000;
    return mm;
}

static vma_t *add_vma(mm_t *mm, uint64_t start, uint64_t end, uint64_t flags,
                      uint64_t pgoff, vfs_node_t *file,
                      struct shared_backing *sb)
{
    vma_t *v = kmalloc(sizeof(*v));
    assert_not_null(v);
    memset(v, 0, sizeof(*v));
    list_init(&v->list);
    v->vm_start = start;
    v->vm_end = end;
    v->vm_flags = flags;
    v->vm_pgoff = pgoff;
    v->vm_file = file;
    v->vm_shared_backing = sb;
    if (file)
        vfs_node_get(file);
    if (sb) {
        shared_backing_get(sb);
        if (flags & VMA_SHARED_MAYWRITE)
            shared_backing_write_get(sb);
    }
    assert_eq(0, vm_area_insert_sorted(mm, v));
    return v;
}

static void free_mm_vmas(mm_t *mm)
{
    list_t retired;
    list_init(&retired);
    while (!list_is_empty(&mm->vma_list)) {
        vma_t *v = container_of(mm->vma_list.next, vma_t, list);
        vm_area_unlink(v);
        list_add_to_before(&retired, &v->list);
    }
    user_vm_retired_put(&retired);
    free(mm);
}

static vfs_node_t *make_shared_file(const unsigned char *data, size_t size,
                                    struct shared_backing **out_sb)
{
    struct vfs_mount *m = user_vm_test_make_mount("tmpfs");
    assert_not_null(m);
    vfs_node_t *f = user_vm_test_make_mount_node(m, 42, data, size);
    assert_not_null(f);
    assert_eq(0, shared_backing_open_file(f, out_sb));
    assert_not_null(*out_sb);
    return f;
}

TEST_FUNC(test_interior_hole_allocates_one_node)
{
    user_vm_test_reset();
    mm_t *mm = make_mm();
    unsigned char data[4096] = {0};
    struct shared_backing *sb = NULL;
    vfs_node_t *f = make_shared_file(data, sizeof(data), &sb);

    add_vma(mm, BASE, BASE + 0x4000, VMA_PROT_READ | VMA_SHARED, 0, f, sb);
    add_vma(mm, BASE + 0x4000, BASE + 0xA000, VMA_PROT_READ | VMA_SHARED, 4, f, sb);
    add_vma(mm, BASE + 0xA000, BASE + 0xE000, VMA_PROT_READ | VMA_SHARED, 10, f, sb);

    struct range_test_ctx ctx = {0};
    struct user_vm_edit edit;
    assert_eq(0, user_vm_edit_check(mm, BASE + 0x5000, BASE + 0x7000,
                                    USER_VM_REMOVE, 0, &g_test_ops, &ctx, &edit));
    assert_eq(1, (int)edit.spare_needed);

    int allocs_before = user_vm_test_node_allocs();
    assert_eq(0, user_vm_edit_prepare(&edit));
    assert_eq(allocs_before + 1, user_vm_test_node_allocs());

    list_t retired;
    list_init(&retired);
    user_vm_edit_commit(&edit, &retired);
    assert_true(list_is_empty(&retired));
    assert_eq(1, ctx.withdraw_calls);
    assert_eq(1, ctx.removed_calls);
    assert_eq(BASE + 0x4000, ctx.last_removed_old_start);
    assert_eq(BASE + 0xA000, ctx.last_removed_old_end);
    assert_eq((uint64_t)4, ctx.last_removed_old_pgoff);
    assert_eq(BASE + 0x5000, ctx.last_removed_lo);
    assert_eq(BASE + 0x7000, ctx.last_removed_hi);

    vma_t *left = vm_area_lookup(mm, BASE + 0x4000);
    vma_t *right = vm_area_lookup(mm, BASE + 0x7000);
    assert_not_null(left);
    assert_not_null(right);
    assert_null(vm_area_lookup(mm, BASE + 0x5000));
    assert_eq(BASE + 0x5000, left->vm_end);
    assert_eq(BASE + 0x7000, right->vm_start);
    assert_eq(BASE + 0xA000, right->vm_end);
    assert_eq((uint64_t)7, right->vm_pgoff);

    shared_backing_put(sb);
    vfs_node_put(f);
    free_mm_vmas(mm);
}

TEST_FUNC(test_cross_vma_trim_allocates_zero_nodes)
{
    user_vm_test_reset();
    mm_t *mm = make_mm();
    unsigned char data[4096] = {0};
    struct shared_backing *sb = NULL;
    vfs_node_t *f = make_shared_file(data, sizeof(data), &sb);

    add_vma(mm, BASE, BASE + 0x3000, VMA_PROT_READ | VMA_SHARED, 0, f, sb);
    add_vma(mm, BASE + 0x3000, BASE + 0x6000, VMA_PROT_READ | VMA_SHARED, 3, f, sb);
    add_vma(mm, BASE + 0x6000, BASE + 0x9000, VMA_PROT_READ | VMA_SHARED, 6, f, sb);

    struct range_test_ctx ctx = {0};
    struct user_vm_edit edit;
    assert_eq(0, user_vm_edit_check(mm, BASE + 0x1000, BASE + 0x7000,
                                    USER_VM_REMOVE, 0, &g_test_ops, &ctx, &edit));
    assert_eq(0, (int)edit.spare_needed);

    int allocs_before = user_vm_test_node_allocs();
    assert_eq(0, user_vm_edit_prepare(&edit));
    assert_eq(allocs_before, user_vm_test_node_allocs());

    list_t retired;
    list_init(&retired);
    user_vm_edit_commit(&edit, &retired);
    assert_false(list_is_empty(&retired));
    assert_eq(3, ctx.withdraw_calls);
    assert_eq(3, ctx.removed_calls);

    vma_t *first = vm_area_lookup(mm, BASE);
    vma_t *third = vm_area_lookup(mm, BASE + 0x7000);
    assert_not_null(first);
    assert_not_null(third);
    assert_eq(BASE + 0x1000, first->vm_end);
    assert_eq(BASE + 0x7000, third->vm_start);
    assert_eq((uint64_t)7, third->vm_pgoff);
    assert_null(vm_area_lookup(mm, BASE + 0x3000));

    user_vm_retired_put(&retired);
    assert_true(list_is_empty(&retired));

    shared_backing_put(sb);
    vfs_node_put(f);
    free_mm_vmas(mm);
}

TEST_FUNC(test_three_way_protect_split_advances_pgoff)
{
    user_vm_test_reset();
    mm_t *mm = make_mm();
    unsigned char data[4096] = {0};
    struct shared_backing *sb = NULL;
    vfs_node_t *f = make_shared_file(data, sizeof(data), &sb);

    add_vma(mm, BASE, BASE + 0x6000,
            VMA_PROT_READ | VMA_PROT_WRITE | VMA_SHARED, 10, f, sb);

    struct range_test_ctx ctx = { .advance_only_backed = true };
    struct user_vm_edit edit;
    assert_eq(0, user_vm_edit_check(mm, BASE + 0x1000, BASE + 0x4000,
                                    USER_VM_PROTECT, VMA_PROT_READ,
                                    &g_test_ops, &ctx, &edit));
    assert_eq(2, (int)edit.spare_needed);
    assert_eq(0, user_vm_edit_prepare(&edit));

    user_vm_edit_commit(&edit, NULL);
    assert_eq(1, ctx.protect_calls);
    assert_eq(BASE + 0x1000, ctx.last_protect_start);
    assert_eq(BASE + 0x4000, ctx.last_protect_end);

    vma_t *v0 = vm_area_lookup(mm, BASE);
    vma_t *v1 = vm_area_lookup(mm, BASE + 0x1000);
    vma_t *v2 = vm_area_lookup(mm, BASE + 0x4000);
    assert_not_null(v0);
    assert_not_null(v1);
    assert_not_null(v2);
    assert_eq((uint64_t)10, v0->vm_pgoff);
    assert_eq((uint64_t)11, v1->vm_pgoff);
    assert_eq((uint64_t)14, v2->vm_pgoff);
    assert_eq((uint64_t)VMA_PROT_READ, v1->vm_flags & (VMA_PROT_READ | VMA_PROT_WRITE | VMA_PROT_EXEC));

    shared_backing_put(sb);
    vfs_node_put(f);
    free_mm_vmas(mm);
}

TEST_FUNC(test_protect_second_node_oom_leaves_everything_unchanged)
{
    user_vm_test_reset();
    mm_t *mm = make_mm();
    unsigned char data[4096] = {0};
    struct shared_backing *sb = NULL;
    vfs_node_t *f = make_shared_file(data, sizeof(data), &sb);

    vma_t *v = add_vma(mm, BASE, BASE + 0x6000,
                       VMA_PROT_READ | VMA_PROT_WRITE | VMA_SHARED, 10, f, sb);

    struct range_test_ctx ctx = { .advance_only_backed = true };
    struct user_vm_edit edit;
    assert_eq(0, user_vm_edit_check(mm, BASE + 0x1000, BASE + 0x4000,
                                    USER_VM_PROTECT, VMA_PROT_READ,
                                    &g_test_ops, &ctx, &edit));
    assert_eq(2, (int)edit.spare_needed);

    user_vm_test_fail_node_after(1);
    assert_eq(-ENOMEM, user_vm_edit_prepare(&edit));
    assert_eq(0, ctx.protect_calls);
    assert_eq(BASE, v->vm_start);
    assert_eq(BASE + 0x6000, v->vm_end);
    assert_eq((uint64_t)(VMA_PROT_READ | VMA_PROT_WRITE | VMA_SHARED), v->vm_flags);

    shared_backing_put(sb);
    vfs_node_put(f);
    free_mm_vmas(mm);
}

TEST_FUNC(test_same_object_map_fixed_node_oom_preserves_object_and_state)
{
    user_vm_test_reset();
    mm_t *mm = make_mm();
    unsigned char data[4096];
    memset(data, 0x3C, sizeof(data));
    struct shared_backing *sb = NULL;
    vfs_node_t *f = make_shared_file(data, sizeof(data), &sb);

    vma_t *v = add_vma(mm, BASE, BASE + 0x5000,
                       VMA_PROT_READ | VMA_PROT_WRITE | VMA_SHARED, 0, f, sb);

    struct range_test_ctx ctx = {0};
    struct user_vm_edit edit;
    assert_eq(0, user_vm_edit_check(mm, BASE + 0x1000, BASE + 0x3000,
                                    USER_VM_REPLACE, 0, &g_test_ops, &ctx, &edit));
    assert_eq(1, (int)edit.spare_needed);

    /* Fail retained-fragment spare node allocation. */
    user_vm_test_fail_node_after(0);
    assert_eq(-ENOMEM, user_vm_edit_prepare(&edit));
    user_vm_edit_cancel(&edit);
    assert_eq(BASE, v->vm_start);
    assert_eq(BASE + 0x5000, v->vm_end);
    assert_eq(0, ctx.withdraw_calls);

    shared_backing_put(sb);
    vfs_node_put(f);
    free_mm_vmas(mm);
}

TEST_FUNC(test_check_vma_across_hole_rejects_device_vma)
{
    user_vm_test_reset();
    mm_t *mm = make_mm();
    add_vma(mm, BASE, BASE + 0x1000, VMA_PROT_READ | VMA_ANON, 0, NULL, NULL);
    add_vma(mm, BASE + 0x2000, BASE + 0x3000, VMA_PROT_READ | VMA_IO, 0, NULL, NULL);

    struct range_test_ctx ctx = {0};
    struct user_vm_edit edit;
    int allocs_before = user_vm_test_node_allocs();
    assert_eq(-EINVAL, user_vm_edit_check(mm, BASE, BASE + 0x3000,
                                          USER_VM_REPLACE, 0,
                                          &g_test_ops, &ctx, &edit));
    assert_eq(2, ctx.check_vma_calls);
    assert_eq(allocs_before, user_vm_test_node_allocs());

    free_mm_vmas(mm);
}

TEST_FUNC(test_vma_index_boundary_and_overflow)
{
    vma_t vma;
    memset(&vma, 0, sizeof(vma));
    vma.vm_start = BASE;
    vma.vm_end = BASE + 0x3000;
    vma.vm_pgoff = 10;

    uint64_t idx = 0;
    assert_eq(0, user_vm_vma_index(&vma, BASE, &idx));
    assert_eq((uint64_t)10, idx);

    assert_eq(0, user_vm_vma_index(&vma, BASE + 0x3000, &idx));
    assert_eq((uint64_t)13, idx);

    assert_eq(-EINVAL, user_vm_vma_index(&vma, BASE - 1, &idx));
    assert_eq(-EINVAL, user_vm_vma_index(&vma, BASE + 0x3001, &idx));

    vma.vm_pgoff = UINT64_MAX;
    assert_eq(-EINVAL, user_vm_vma_index(&vma, BASE + 0x1000, &idx));
}

TEST_FUNC(test_retired_put_drops_once_per_retired_vma)
{
    user_vm_test_reset();
    mm_t *mm = make_mm();
    unsigned char data[4096] = {0};
    struct shared_backing *sb = NULL;
    vfs_node_t *f = make_shared_file(data, sizeof(data), &sb);

    add_vma(mm, BASE, BASE + 0x1000, VMA_PROT_READ | VMA_SHARED, 0, f, sb);
    add_vma(mm, BASE + 0x1000, BASE + 0x2000, VMA_PROT_READ | VMA_SHARED, 1, f, sb);

    struct range_test_ctx ctx = {0};
    struct user_vm_edit edit;
    assert_eq(0, user_vm_edit_check(mm, BASE, BASE + 0x2000,
                                    USER_VM_REMOVE, 0, &g_test_ops, &ctx, &edit));
    assert_eq(0, user_vm_edit_prepare(&edit));

    list_t retired;
    list_init(&retired);
    user_vm_edit_commit(&edit, &retired);
    assert_false(list_is_empty(&retired));

    int puts_before = user_vm_test_node_puts(f);
    user_vm_retired_put(&retired);
    assert_true(list_is_empty(&retired));
    assert_eq(puts_before + 2, user_vm_test_node_puts(f));

    shared_backing_put(sb);
    vfs_node_put(f);
    free_mm_vmas(mm);
}

TEST_LIST_BEGIN
    TEST_ENTRY(test_interior_hole_allocates_one_node),
    TEST_ENTRY(test_cross_vma_trim_allocates_zero_nodes),
    TEST_ENTRY(test_three_way_protect_split_advances_pgoff),
    TEST_ENTRY(test_protect_second_node_oom_leaves_everything_unchanged),
    TEST_ENTRY(test_same_object_map_fixed_node_oom_preserves_object_and_state),
    TEST_ENTRY(test_check_vma_across_hole_rejects_device_vma),
    TEST_ENTRY(test_vma_index_boundary_and_overflow),
    TEST_ENTRY(test_retired_put_drops_once_per_retired_vma),
TEST_LIST_END

int main(void)
{
    RUN_ALL_TESTS();
    return __test_stats.failed > 0 ? 1 : 0;
}
