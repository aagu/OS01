/* @os01-test
 * id: test_arch_fork_validate
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: nightly
 * isolation: none
 * scenarios: []
 */
/*
 * test/cases/test_arch_fork_validate.c — the arch fork validation gate.
 *
 * Replaces the source-text pins that used to grep
 * kernel/arch/x86_64/sched/fork.c for the "regs->cs & 3" ring check and
 * the "parent->mm->pgdir" address-space check.  The PRODUCTION
 * translation unit is linked into this binary (arch_fork_production.o),
 * so the contract is observed by RUNNING arch_fork_validate():
 *
 *   - a NULL parent or a NULL frame is rejected with -EINVAL;
 *   - a ring0 caller (cs & 3 != 3) is rejected with -EINVAL;
 *   - a task without an address space (mm == NULL) is rejected;
 *   - an address space without a page table (mm->pgdir == NULL) is
 *     rejected;
 *   - a ring3 caller with a real address space is ACCEPTED — the
 *     positive control that proves the checks above are not vacuously
 *     true.
 */
#include "test_framework.h"

#include <sched/task.h>
#include <arch/x86_64/regs.h>
#include <errno.h>
#include <string.h>

/* The production validator under test
 * (kernel/arch/x86_64/sched/fork.c). */
int arch_fork_validate(task_t *parent, void *arch_frame);

/* A ring3 code selector: RPL 3 with the kernel code segment. */
#define CS_RING3 0x23ULL
/* A ring0 code selector: RPL 0 with the kernel code segment. */
#define CS_RING0 0x08ULL

static task_t g_parent;
static mm_t g_mm;
static pt_regs_t g_regs;

static void reset_fixture(void)
{
    memset(&g_parent, 0, sizeof(g_parent));
    memset(&g_mm, 0, sizeof(g_mm));
    memset(&g_regs, 0, sizeof(g_regs));
    g_parent.mm = &g_mm;
    g_mm.pgdir = (uint64_t *)0x1000;
    g_regs.cs = CS_RING3;
}

static void test_ring3_caller_with_address_space_is_accepted(void)
{
    TEST_SUITE("arch_fork_validate — a ring3 caller with an address space is accepted");
    reset_fixture();
    assert_eq(0, arch_fork_validate(&g_parent, &g_regs));
}

static void test_ring0_caller_is_rejected(void)
{
    TEST_SUITE("arch_fork_validate — a ring0 caller is rejected");
    reset_fixture();
    g_regs.cs = CS_RING0;
    assert_eq((int)-EINVAL, arch_fork_validate(&g_parent, &g_regs));
}

static void test_caller_without_address_space_is_rejected(void)
{
    TEST_SUITE("arch_fork_validate — a caller without an address space is rejected");
    reset_fixture();
    g_parent.mm = NULL;
    assert_eq((int)-EINVAL, arch_fork_validate(&g_parent, &g_regs));
}

static void test_caller_without_page_table_is_rejected(void)
{
    TEST_SUITE("arch_fork_validate — an address space without a page table is rejected");
    reset_fixture();
    g_mm.pgdir = NULL;
    assert_eq((int)-EINVAL, arch_fork_validate(&g_parent, &g_regs));
}

static void test_null_parent_is_rejected(void)
{
    TEST_SUITE("arch_fork_validate — a NULL parent is rejected");
    reset_fixture();
    assert_eq((int)-EINVAL, arch_fork_validate(NULL, &g_regs));
}

static void test_null_frame_is_rejected(void)
{
    TEST_SUITE("arch_fork_validate — a NULL frame is rejected");
    reset_fixture();
    assert_eq((int)-EINVAL, arch_fork_validate(&g_parent, NULL));
}

/* ── Test list ─────────────────────────────────────────────── */

TEST_LIST_BEGIN
    TEST_ENTRY_EX(test_ring3_caller_with_address_space_is_accepted, reset_fixture, NULL),
    TEST_ENTRY_EX(test_ring0_caller_is_rejected, reset_fixture, NULL),
    TEST_ENTRY_EX(test_caller_without_address_space_is_rejected, reset_fixture, NULL),
    TEST_ENTRY_EX(test_caller_without_page_table_is_rejected, reset_fixture, NULL),
    TEST_ENTRY_EX(test_null_parent_is_rejected, reset_fixture, NULL),
    TEST_ENTRY_EX(test_null_frame_is_rejected, reset_fixture, NULL),
TEST_LIST_END

int main(void)
{
    RUN_ALL_TESTS();
    return __test_stats.failed == 0 ? 0 : 1;
}
