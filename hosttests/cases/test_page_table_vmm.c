#include <arch/x86_64/vmm.h>
#include "page_table_test_runner.h"
#include <errno.h>
#include <stdint.h>
#include <string.h>
#include <memory/vmm.h>
#include <arch/x86_64/pte.h>   // PAGE_* x86 hardware PTE bits (Task 14 split)
static uint64_t tables[2][512] __attribute__((aligned(4096)));
static int allocations, fail_at;
void *__wrap_calloc(size_t n, size_t size)
{
    (void)n;
    (void)size;
    if (allocations++ == fail_at)
        return NULL;
    return tables[allocations - 1];
}
TEST_FUNC(test_each_intermediate_oom_leaves_descriptor_invalid)
{
    uint64_t root[512] = {0}, pa = 0;
    allocations = 0;
    fail_at = 0;
    assert_eq(-ENOMEM, vmm_get_next_level_checked(root, 0, PAGE_KERNEL_PGD, &pa));
    assert_eq(0, root[0]);
    allocations = 0;
    fail_at = 1;
    memset(tables, 0, sizeof(tables));
    assert_eq(0, vmm_get_next_level_checked(root, 0, PAGE_KERNEL_PGD, &pa));
    uint64_t *next = (uint64_t *)(uintptr_t)pa;
    assert_eq(-ENOMEM, vmm_get_next_level_checked(next, 0, PAGE_KERNEL_PUD, &pa));
    assert_eq(0, next[0]);
}
TEST_FUNC(test_x86_vmm_map_user_stack_2m_oom_and_success)
{
    uint64_t pgd[512] = {0};
    const uintptr_t va = 0x800000UL;
    const uintptr_t pa = 0x400000UL;
    size_t pgd_idx = (size_t)(va >> PAGE_PGD_SHIFT) & 0x1ff;
    size_t pud_idx = (size_t)(va >> PAGE_1G_SHIFT)  & 0x1ff;
    size_t pmd_idx = (size_t)(va >> PAGE_2M_SHIFT)  & 0x1ff;

    /* 1. OOM at level 1 (PUD allocation fails) */
    allocations = 0;
    fail_at = 0;
    memset(pgd, 0, sizeof(pgd));
    memset(tables, 0, sizeof(tables));
    assert_eq(-ENOMEM, x86_vmm_map_user_stack_2m(pgd, pa, va));
    assert_eq(0ULL, pgd[pgd_idx]);

    /* 2. OOM at level 2 (PMD allocation fails) */
    allocations = 0;
    fail_at = 1;
    memset(pgd, 0, sizeof(pgd));
    memset(tables, 0, sizeof(tables));
    assert_eq(-ENOMEM, x86_vmm_map_user_stack_2m(pgd, pa, va));
    assert_true(pgd[pgd_idx] != 0ULL);
    assert_eq(0ULL, tables[0][pud_idx]);

    /* 3. Success: check intermediate flags and 2M PMD leaf encoding */
    allocations = 0;
    fail_at = 2;
    memset(pgd, 0, sizeof(pgd));
    memset(tables, 0, sizeof(tables));
    assert_eq(0, x86_vmm_map_user_stack_2m(pgd, pa, va));
    assert_eq((uint64_t)(uintptr_t)tables[0] | PAGE_USER_PGD, pgd[pgd_idx]);
    assert_eq((uint64_t)(uintptr_t)tables[1] | PAGE_USER_PUD, tables[0][pud_idx]);
    assert_eq(x86_pte_2m_make(pa, PAGE_USER_PMD | PAGE_NO_EXEC), tables[1][pmd_idx]);
}

TEST_LIST_BEGIN
TEST_ENTRY(test_each_intermediate_oom_leaves_descriptor_invalid),
TEST_ENTRY(test_x86_vmm_map_user_stack_2m_oom_and_success),
TEST_LIST_END int main(void)
{
    int failed = PAGE_TABLE_RUN_ALL_TESTS();
    return failed;
}
