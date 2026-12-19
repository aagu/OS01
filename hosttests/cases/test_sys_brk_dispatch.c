/* @os01-test
 * id: test_sys_brk_dispatch
 * layer: host
 * subsystem: memory
 * timing: strict
 * tier: nightly
 * link: sys-brk-dispatch
 * mock: mm-brk
 * isolation: none
 * scenarios: []
 */
/*
 * test/cases/test_sys_brk_dispatch.c — the SYS_brk dispatcher contract.
 *
 * Replaces the source-text scan that used to grep
 * kernel/syscall/sys_mm.c for "case SYS_brk: {" and "syscall_result =
 * result".  The production dispatcher TU is LINKED into this binary, so
 * the contract is observed by RUNNING it:
 *
 *   - the handler delegates to mm_set_brk() instead of writing
 *     mm->end_brk behind mm_set_brk's back;
 *   - it publishes the value mm_set_brk() wrote through the result
 *     pointer, not the requested address.  The query path is the
 *     discriminator: the request is 0, the answer is the current break —
 *     a dispatcher that echoed the request would lose the query;
 *   - a rejected request propagates mm_set_brk()'s error code and leaves
 *     the break untouched;
 *   - a task without an address space is rejected, not dereferenced.
 */
#include "test_framework.h"
#include "brk_stubs.h"
#include <mock_core.h>

#include <errno.h>
#include <stdint.h>
#include <string.h>

#include <syscall/dispatch.h>
#include <uapi/syscall.h>
#include <sync/futex.h>
#include <memory/vma.h>
#include <arch/x86_64/vma.h>

/* The production dispatcher under test (kernel/syscall/sys_mm.c). */
int64_t sys_mm_dispatch(syscall_ctx_t *ctx);

/* mm_set_brk lives in kernel/arch/x86_64/memory/brk.c, linked into this
 * binary as brk_brk_production.o.  The public memory header only
 * forward-declares struct mm_struct, so the prototype is repeated here. */
int mm_set_brk(mm_t *mm, uint64_t requested, uint64_t *result);

/* ── Sibling cases of the same dispatcher ────────────────────
 * Only the SYS_brk case is under test here: the VMA cases belong to the
 * x86 VMA owner (covered by the mmap/mprotect systest cases) and the
 * futex case belongs to the sync layer.  They are stubbed so that the
 * production dispatcher TU links. */
int64_t do_mmap(uint64_t addr, uint64_t length, uint64_t prot,
                uint64_t flags, uint64_t fd, uint64_t offset)
{
    (void)addr; (void)length; (void)prot; (void)flags; (void)fd;
    (void)offset;
    return -ENOSYS;
}

int64_t do_mprotect(uint64_t addr, uint64_t length, uint64_t prot)
{
    (void)addr; (void)length; (void)prot;
    return -ENOSYS;
}

int64_t do_munmap(uint64_t addr, uint64_t length)
{
    (void)addr; (void)length;
    return -ENOSYS;
}

int64_t do_msync(uint64_t addr, uint64_t length, uint64_t flags)
{
    (void)addr; (void)length; (void)flags;
    return -ENOSYS;
}

int do_futex_wait(int *uaddr, int val)
{
    (void)uaddr; (void)val;
    return -ENOSYS;
}

int do_futex_wait_timeout(int *uaddr, int val, uint64_t timeout_ns)
{
    (void)uaddr; (void)val; (void)timeout_ns;
    return -ENOSYS;
}

int do_futex_wake(int *uaddr, int val)
{
    (void)uaddr; (void)val;
    return -ENOSYS;
}

/* ── Layout constants (mirror kernel/include/sched/task.h) ── */
#define USER_CODE_ADDR     0x400000UL
#define USER_ENVELOPE_SIZE 0x20000000UL
#define HEAP_LIMIT         (USER_CODE_ADDR + USER_ENVELOPE_SIZE - 0x1000UL)

/* ── Per-test fixture ─────────────────────────────────────── */

static mm_t fixture_mm;

static void setup_mm(uint64_t elf_end)
{
    brk_stubs_reset();
    mock_reset_all();
    memset(&fixture_mm, 0, sizeof(fixture_mm));
    list_init(&fixture_mm.vma_list);
    /* Identity pgdir: any non-NULL pointer (the host walker uses
     * identity Phy_To_Virt). */
    fixture_mm.pgdir = (uint64_t *)0x100000ULL;
    fixture_mm.mmap_base = 0x40000000UL;
    int rc = mm_init_user_heap(&fixture_mm, elf_end);
    assert_eq(0, rc);
    /* The production dispatcher reaches the current task through
     * brk_stub_current(); point it at this fixture. */
    brk_stub_set_mm(&fixture_mm);
}

static int64_t call_brk(uint64_t requested)
{
    syscall_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.nr = SYS_brk;
    ctx.args[0] = requested;
    return sys_mm_dispatch(&ctx);
}

static void test_sys_brk_query_publishes_current_break(void)
{
    TEST_SUITE("SYS_brk — query publishes mm_set_brk's result, not the request");

    setup_mm(USER_CODE_ADDR + 0x1000);

    uint64_t brk_now = fixture_mm.end_brk;
    int64_t rc = call_brk(0);
    /* mm_set_brk() wrote the current break through *result and the
     * dispatcher must publish THAT value.  Echoing the request (0) would
     * turn the query into a no-op. */
    assert_true(brk_now != 0);
    assert_eq((int64_t)brk_now, rc);
}

static void test_sys_brk_grow_publishes_new_break(void)
{
    TEST_SUITE("SYS_brk — grow publishes the committed break");

    setup_mm(USER_CODE_ADDR + 0x1000);

    uint64_t wanted = fixture_mm.end_brk + 0x500;
    int64_t rc = call_brk(wanted);
    /* mm_set_brk() returns 0 on success but writes the NEW break through
     * *result; the dispatcher publishes *result, so the syscall answers
     * with the new break (classic brk() semantics) rather than with
     * mm_set_brk()'s return code. */
    assert_eq((int64_t)wanted, rc);
    /* mm->end_brk is owned by mm_set_brk(); the dispatcher must reach it
     * through that call, so the break really moved. */
    assert_eq(wanted, fixture_mm.end_brk);
}

static void test_sys_brk_below_start_brk_is_rejected(void)
{
    TEST_SUITE("SYS_brk — request below start_brk is rejected, break untouched");

    setup_mm(USER_CODE_ADDR + 0x1000);

    uint64_t before = fixture_mm.end_brk;
    int64_t rc = call_brk(fixture_mm.start_brk - 1);
    assert_eq((int64_t)-EINVAL, rc);
    assert_eq(before, fixture_mm.end_brk);
}

static void test_sys_brk_above_heap_limit_is_rejected(void)
{
    TEST_SUITE("SYS_brk — request above the heap limit is rejected, break untouched");

    setup_mm(USER_CODE_ADDR + 0x1000);

    uint64_t before = fixture_mm.end_brk;
    int64_t rc = call_brk(HEAP_LIMIT + 1);
    assert_eq((int64_t)-ENOMEM, rc);
    assert_eq(before, fixture_mm.end_brk);
}

static void test_sys_brk_without_address_space_is_rejected(void)
{
    TEST_SUITE("SYS_brk — a task without an address space is rejected");

    setup_mm(USER_CODE_ADDR + 0x1000);
    brk_stub_set_mm(NULL);

    int64_t rc = call_brk(0);
    assert_eq((int64_t)-ENOMEM, rc);
}

/* ── Test list ─────────────────────────────────────────────── */

TEST_LIST_BEGIN
    TEST_ENTRY_EX(test_sys_brk_query_publishes_current_break, mock_reset_all, NULL),
    TEST_ENTRY_EX(test_sys_brk_grow_publishes_new_break, mock_reset_all, NULL),
    TEST_ENTRY_EX(test_sys_brk_below_start_brk_is_rejected, mock_reset_all, NULL),
    TEST_ENTRY_EX(test_sys_brk_above_heap_limit_is_rejected, mock_reset_all, NULL),
    TEST_ENTRY_EX(test_sys_brk_without_address_space_is_rejected, mock_reset_all, NULL),
TEST_LIST_END

int main(void)
{
    RUN_ALL_TESTS();
    return __test_stats.failed == 0 ? 0 : 1;
}

