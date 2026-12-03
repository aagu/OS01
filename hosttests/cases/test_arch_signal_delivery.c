/* @os01-test
 * id: test_arch_signal_delivery
 * layer: host
 * subsystem: intr
 * timing: strict
 * tier: nightly
 * isolation: none
 * scenarios: []
 */
/*
 * test/cases/test_arch_signal_delivery.c — the x86_64 signal delivery
 * CPL gate.
 *
 * Replaces the source-text pins that used to grep
 * kernel/arch/x86_64/intr/trap.c for the "regs->cs & 3" CPL guard.
 * The PRODUCTION translation unit is linked into this binary
 * (x86_trap_production.o), so the contract is observed by RUNNING
 * arch_do_signal_delivery():
 *
 *   - a fatal SIG_DFL signal on a CPL0 (ring0) frame stays PENDING:
 *     the task was interrupted inside a syscall, so the delivery must
 *     wait for the normal return to user space;
 *   - the same signal on a CPL3 (ring3) frame is delivered: the task
 *     is killed with the signal number.
 *
 * The positive control matters: the CPL0 case alone would also pass
 * if the delivery never happened at all.
 */
#include "test_framework.h"
#include "arch_signal_delivery_stubs.h"

#include <sched/task.h>
#include <arch/x86_64/regs.h>
#include <uapi/time.h>
#include <errno.h>
#include <string.h>

/* The production delivery path under test
 * (kernel/arch/x86_64/intr/trap.c). */
int arch_do_signal_delivery(pt_regs_t *regs);

/* A ring0 code selector: RPL 0 with the kernel code segment. */
#define CS_RING0 0x08ULL
/* A ring3 code selector: RPL 3 with the kernel code segment. */
#define CS_RING3 0x23ULL

static task_t g_task;
static pt_regs_t g_regs;

static void reset_fixture(void)
{
    memset(&g_task, 0, sizeof(g_task));
    memset(&g_regs, 0, sizeof(g_regs));
    g_task.pid = 42;                 /* not PID 1: PID 1 only clears */
    g_task.signal = (int64_t)(1ULL << SIGTERM);
    g_task.sighand[SIGTERM].sa_handler = (void (*)(int))SIG_DFL;
    g_task.blocked = 0;
    /* No IF bit: the CPL3 delivery path restores it with a privileged
     * sti, which a user-space host process may not execute. */
    g_regs.rflags = 0;
    host_test_current = &g_task;
    arch_signal_exit_calls = 0;
    arch_signal_exit_status = 0;
    arch_signal_stubs_reset();
}

static void test_cpl0_frame_keeps_the_signal_pending(void)
{
    TEST_SUITE("arch_do_signal_delivery — a CPL0 frame keeps the signal pending");
    reset_fixture();
    g_regs.cs = CS_RING0;
    int rc = arch_do_signal_delivery(&g_regs);
    /* Nothing was delivered, so the task was NOT killed. */
    assert_eq(0, arch_signal_exit_calls);
    /* And the signal is still pending for the ring3 return. */
    assert_eq((int64_t)(1ULL << SIGTERM), (int64_t)g_task.signal);
    assert_eq(0, rc);
}

static void test_cpl3_frame_delivers_the_fatal_signal(void)
{
    TEST_SUITE("arch_do_signal_delivery — a CPL3 frame delivers the fatal signal");
    reset_fixture();
    g_regs.cs = CS_RING3;
    if (setjmp(arch_signal_exit_jmp) == 0) {
        arch_do_signal_delivery(&g_regs);
        /* Unreachable: the production path terminates the task. */
        assert_true(0);
    }
    assert_eq(1, arch_signal_exit_calls);
    assert_eq(SIGTERM, (int)arch_signal_exit_status);
}

static void test_cpl0_frame_with_no_pending_signal_is_a_noop(void)
{
    TEST_SUITE("arch_do_signal_delivery — a CPL0 frame without a pending signal does nothing");
    reset_fixture();
    g_task.signal = 0;
    g_regs.cs = CS_RING0;
    int rc = arch_do_signal_delivery(&g_regs);
    assert_eq(0, arch_signal_exit_calls);
    assert_eq(0, rc);
}

static void test_null_frame_keeps_a_fatal_signal_pending(void)
{
    TEST_SUITE("arch_do_signal_delivery — a NULL frame keeps a fatal signal pending");
    reset_fixture();
    /* A NULL frame is the tty.c inline-clear path: a fatal signal must
     * NOT be delivered and NOT be dropped — it stays pending for the
     * normal return to user space. */
    int rc = arch_do_signal_delivery(NULL);
    assert_eq(0, arch_signal_exit_calls);
    assert_eq((int64_t)(1ULL << SIGTERM), (int64_t)g_task.signal);
    assert_eq(0, rc);
}

static void test_null_frame_clears_a_default_ignored_signal(void)
{
    TEST_SUITE("arch_do_signal_delivery — a NULL frame clears a default-ignored signal");
    reset_fixture();
    g_task.signal = (int64_t)(1ULL << SIGCHLD);
    g_task.sighand[SIGCHLD].sa_handler = (void (*)(int))SIG_DFL;
    int rc = arch_do_signal_delivery(NULL);
    assert_eq(0, arch_signal_exit_calls);
    assert_eq(0, (int64_t)g_task.signal);
    assert_eq(0, rc);
}

static void test_null_frame_clears_a_fatal_signal_for_pid1(void)
{
    TEST_SUITE("arch_do_signal_delivery — a NULL frame clears a fatal signal for PID 1");
    reset_fixture();
    /* PID 1 only clears the signal: the init process must not be
     * killed by a signal it never registered a handler for. */
    g_task.pid = 1;
    int rc = arch_do_signal_delivery(NULL);
    assert_eq(0, arch_signal_exit_calls);
    assert_eq(0, (int64_t)g_task.signal);
    assert_eq(0, rc);
}

static void test_frame_segment_failure_keeps_signal_pending_and_regs_intact(void)
{
    TEST_SUITE("arch_do_signal_delivery — a failing frame segment keeps the signal pending and regs intact");
    reset_fixture();

    static const uint64_t restorer = 0x7FFFF7A0BEEF1234ULL;
    g_task.signal = (int64_t)(1ULL << SIGUSR1);
    g_task.sighand[SIGUSR1].sa_handler = (void (*)(int))(uintptr_t)0x400100ULL;
    g_task.sighand[SIGUSR1].sa_restorer = (void (*)(void))(uintptr_t)restorer;
    g_task.sighand[SIGUSR1].sa_mask = 0;
    g_task.sighand[SIGUSR1].sa_flags = 0;
    g_task.blocked = 0;

    g_regs.cs = CS_RING3;
    g_regs.ss = 0x33ULL;
    g_regs.ds = 0x33ULL;
    g_regs.es = 0x33ULL;
    g_regs.rflags = 0x202ULL;
    g_regs.rip = 0x401000ULL;
    g_regs.rsp = 0x7FFFFFFFE000ULL;
    g_regs.rax = 0x1111111111111111ULL;
    g_regs.rbx = 0x2222222222222222ULL;
    g_regs.rcx = 0x3333333333333333ULL;
    g_regs.rdx = 0x4444444444444444ULL;
    g_regs.rsi = 0x5555555555555555ULL;
    g_regs.rdi = 0x6666666666666666ULL;
    g_regs.rbp = 0x7777777777777777ULL;
    g_regs.r8  = 0x8888888888888888ULL;
    g_regs.r9  = 0x9999999999999999ULL;
    g_regs.r10 = 0xAAAAAAAAAAAAAAAAULL;
    g_regs.r11 = 0xBBBBBBBBBBBBBBBBULL;
    g_regs.r12 = 0xCCCCCCCCCCCCCCCCULL;
    g_regs.r13 = 0xDDDDDDDDDDDDDDDDULL;
    g_regs.r14 = 0xEEEEEEEEEEEEEEEEULL;
    g_regs.r15 = 0xFFFFFFFFFFFFFFFFULL;

    /* 第一段 restorer 成功，第二段 frame 的替身返回 -ENOMEM。 */
    arch_signal_range_ok = true;
    arch_signal_copy_fail_at = 2;
    arch_signal_copy_fail_rc = -ENOMEM;

    pt_regs_t before = g_regs;
    int rc = arch_do_signal_delivery(&g_regs);

    assert_eq(0, rc);
    assert_eq(0, arch_signal_exit_calls);
    /* 待处理位与 blocked 原样。 */
    assert_eq((int64_t)(1ULL << SIGUSR1), (int64_t)g_task.signal);
    assert_eq(0ULL, (uint64_t)g_task.blocked);
    /* 完整 pt_regs 原样。 */
    assert_eq(0, memcmp(&before, &g_regs, sizeof(before)));
    /* 写入次数为 2。 */
    assert_eq(1, arch_signal_range_calls);
    assert_eq(2, arch_signal_copy_calls);
    /* 已完成的 8 B restorer 保留。 */
    assert_eq(8, (int)arch_signal_copy_len[0]);
    assert_eq(0, memcmp(arch_signal_copy_bytes[0], &restorer, 8));
    /* 第二段一个字节都没写。 */
    assert_eq(0, (int)arch_signal_copy_len[1]);
    /* 两段落在同一个用户帧上：第二段紧跟第一段。 */
    assert_eq(arch_signal_copy_dst[0] + 8, arch_signal_copy_dst[1]);
}

/* ── Test list ─────────────────────────────────────────────── */

TEST_LIST_BEGIN
    TEST_ENTRY_EX(test_cpl0_frame_keeps_the_signal_pending, reset_fixture, NULL),
    TEST_ENTRY_EX(test_cpl3_frame_delivers_the_fatal_signal, reset_fixture, NULL),
    TEST_ENTRY_EX(test_cpl0_frame_with_no_pending_signal_is_a_noop, reset_fixture, NULL),
    TEST_ENTRY_EX(test_null_frame_keeps_a_fatal_signal_pending, reset_fixture, NULL),
    TEST_ENTRY_EX(test_null_frame_clears_a_default_ignored_signal, reset_fixture, NULL),
    TEST_ENTRY_EX(test_null_frame_clears_a_fatal_signal_for_pid1, reset_fixture, NULL),
    TEST_ENTRY_EX(test_frame_segment_failure_keeps_signal_pending_and_regs_intact, reset_fixture, NULL),
TEST_LIST_END

int main(void)
{
    RUN_ALL_TESTS();
    return __test_stats.failed == 0 ? 0 : 1;
}
