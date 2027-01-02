/* @os01-test
 * id: test_aarch64_signal_delivery
 * layer: host
 * subsystem: intr
 * timing: strict
 * tier: nightly
 * link: aarch64-signal-delivery
 * framework: none
 * isolation: none
 * scenarios: [intr.signal.aarch64_delivery]
 */
/*
 * hosttests/cases/test_aarch64_signal_delivery.c — AArch64 production-TU
 * behavior tests for the unified arch_do_signal_delivery(pt_regs_t *regs)
 * contract.
 *
 * Links kernel/arch/aarch64/intr/signal.c and kernel/sched/signal.c directly
 * into a host binary (with AArch64 pt_regs_t layout via the mock arch/regs.h)
 * to verify:
 *   1. cur == NULL returns 0 without side effects;
 *   2. kernel thread (user_task == NULL) returns 0 and preserves pending;
 *   3. regs == NULL clears default-ignored / SIG_IGN / PID-1 SIG_DFL signals,
 *      preserves fatal & custom-handler signals, and returns 0;
 *   4. non-EL0t frame (EL1h) behaves identically to regs == NULL without
 *      touching regs;
 *   5. EL0t frame with no deliverable signal returns 0 without touching regs;
 *   6. EL0t fatal default signal calls aarch64_vm_native_leave() before
 *      arch_syscall_exit(sig);
 *   7. EL0t handler without sa_restorer calls aarch64_vm_native_leave()
 *      before arch_syscall_exit(sig);
 *   8. EL0t normal handler delivery builds the 816-byte 16B-aligned sigframe
 *      (zeroed padding, saved regs/blocked/fp), brackets copy_to_user_ft with
 *      vm_native_enter/leave, pairs kmalloc/kfree, updates blocked/regs, and
 *      returns 1;
 *   9. kmalloc failure returns 0 while keeping pending and regs untouched;
 *  10. copy_to_user_ft failure returns 0, frees frame, leaves vm_native, and
 *      keeps pending and regs untouched.
 */
#include "test_framework.h"
#include "aarch64_signal_delivery_stubs.h"

#include <arch/aarch64/regs.h>
#include <arch/aarch64/syscall.h>
#include <arch/aarch64/user_image.h>
#include <arch/aarch64/user_task.h>
#include <arch/thread.h>
#include <errno.h>
#include <sched/signal.h>
#include <sched/task.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <uapi/syscall.h>

static task_t                   g_task;
static thread_t                 g_thread;
static struct aarch64_user_task g_user_owner;
static pt_regs_t                g_regs;

static void reset_user_fixture(void)
{
    memset(&g_task, 0, sizeof(g_task));
    memset(&g_thread, 0, sizeof(g_thread));
    memset(&g_user_owner, 0, sizeof(g_user_owner));
    memset(&g_regs, 0, sizeof(g_regs));

    g_thread.user_task = &g_user_owner;
    g_task.thread = &g_thread;
    g_task.pid = 42;
    g_task.blocked = 0;
    g_task.signal = 0;

    g_regs.x0 = 0x1111222233334444ULL;
    g_regs.x1 = 0x5555666677778888ULL;
    g_regs.x30 = 0x0000000000400800ULL;
    g_regs.sp_el0 = 0x00007fffffffe008ULL; /* intentionally 8B-only aligned */
    g_regs.elr_el1 = 0x0000000000401000ULL;
    g_regs.spsr_el1 = AARCH64_USER_TASK_PSTATE;

    host_test_current = &g_task;
    a64_sig_stubs_reset();
}

static void test_null_current_task_returns_zero(void)
{
    reset_user_fixture();
    host_test_current = NULL;

    pt_regs_t before = g_regs;
    int rc = arch_do_signal_delivery(&g_regs);
    assert_eq(rc, 0);
    assert_eq(memcmp(&g_regs, &before, sizeof(before)), 0);
    assert_eq(a64_sig_exit_calls, 0);
    assert_eq(a64_sig_kmalloc_calls, 0);
    assert_eq(a64_sig_copy_to_user_calls, 0);
}

static void test_kernel_thread_returns_zero_and_keeps_pending(void)
{
    reset_user_fixture();
    g_thread.user_task = NULL;
    g_task.signal = (int64_t)(1ULL << (SIGTERM - 1));
    g_task.sighand[SIGTERM].sa_handler = (void (*)(int))SIG_DFL;

    pt_regs_t before = g_regs;
    int rc = arch_do_signal_delivery(&g_regs);
    assert_eq(rc, 0);
    assert_eq(g_task.signal, (int64_t)(1ULL << (SIGTERM - 1)));
    assert_eq(memcmp(&g_regs, &before, sizeof(before)), 0);
    assert_eq(a64_sig_exit_calls, 0);
    assert_eq(a64_sig_kmalloc_calls, 0);
    assert_eq(a64_sig_copy_to_user_calls, 0);

    /* Also cover cur->thread == NULL. */
    g_task.thread = NULL;
    rc = arch_do_signal_delivery(NULL);
    assert_eq(rc, 0);
    assert_eq(g_task.signal, (int64_t)(1ULL << (SIGTERM - 1)));
    assert_eq(a64_sig_exit_calls, 0);
}

static void test_null_regs_clears_ignored_and_preserves_deliverable(void)
{
    reset_user_fixture();
    g_task.signal = (int64_t)((1ULL << (SIGCHLD - 1)) |
                              (1ULL << (SIGWINCH - 1)) |
                              (1ULL << (SIGINT - 1)) |
                              (1ULL << (SIGTERM - 1)) |
                              (1ULL << (SIGUSR1 - 1)));
    g_task.sighand[SIGCHLD].sa_handler = (void (*)(int))SIG_DFL;
    g_task.sighand[SIGWINCH].sa_handler = (void (*)(int))SIG_DFL;
    g_task.sighand[SIGINT].sa_handler = (void (*)(int))SIG_IGN;
    g_task.sighand[SIGTERM].sa_handler = (void (*)(int))SIG_DFL;
    g_task.sighand[SIGUSR1].sa_handler = (void (*)(int))0x402000ULL;
    g_task.sighand[SIGUSR1].sa_restorer = (void (*)(void))0x403000ULL;

    int rc = arch_do_signal_delivery(NULL);
    assert_eq(rc, 0);
    assert_eq(g_task.signal, (int64_t)((1ULL << (SIGTERM - 1)) | (1ULL << (SIGUSR1 - 1))));
    assert_eq(a64_sig_exit_calls, 0);
    assert_eq(a64_sig_kmalloc_calls, 0);
    assert_eq(a64_sig_copy_to_user_calls, 0);

    /* PID 1 default-fatal SIGTERM is cleared under regs == NULL. */
    reset_user_fixture();
    g_task.pid = 1;
    g_task.signal = (int64_t)(1ULL << (SIGTERM - 1));
    g_task.sighand[SIGTERM].sa_handler = (void (*)(int))SIG_DFL;

    rc = arch_do_signal_delivery(NULL);
    assert_eq(rc, 0);
    assert_eq(g_task.signal, 0);
    assert_eq(a64_sig_exit_calls, 0);
}

static void test_non_el0t_frame_clears_ignored_without_touching_regs(void)
{
    reset_user_fixture();
    g_regs.spsr_el1 = 0x5ULL; /* EL1h */
    g_task.signal = (int64_t)((1ULL << (SIGCHLD - 1)) |
                              (1ULL << (SIGINT - 1)) |
                              (1ULL << (SIGTERM - 1)));
    g_task.sighand[SIGCHLD].sa_handler = (void (*)(int))SIG_DFL;
    g_task.sighand[SIGINT].sa_handler = (void (*)(int))SIG_IGN;
    g_task.sighand[SIGTERM].sa_handler = (void (*)(int))SIG_DFL;

    pt_regs_t before = g_regs;
    int rc = arch_do_signal_delivery(&g_regs);
    assert_eq(rc, 0);
    assert_eq(g_task.signal, (int64_t)(1ULL << (SIGTERM - 1)));
    assert_eq(memcmp(&g_regs, &before, sizeof(before)), 0);
    assert_eq(a64_sig_exit_calls, 0);
    assert_eq(a64_sig_kmalloc_calls, 0);
    assert_eq(a64_sig_copy_to_user_calls, 0);
}

static void test_el0t_no_deliverable_signal_returns_zero(void)
{
    reset_user_fixture();
    /* Pending SIGUSR1, but masked in cur->blocked. */
    g_task.signal = (int64_t)(1ULL << (SIGUSR1 - 1));
    g_task.blocked = (int64_t)(1ULL << (SIGUSR1 - 1));
    g_task.sighand[SIGUSR1].sa_handler = (void (*)(int))0x402000ULL;
    g_task.sighand[SIGUSR1].sa_restorer = (void (*)(void))0x403000ULL;

    pt_regs_t before = g_regs;
    int rc = arch_do_signal_delivery(&g_regs);
    assert_eq(rc, 0);
    assert_eq(memcmp(&g_regs, &before, sizeof(before)), 0);
    assert_eq(a64_sig_exit_calls, 0);
    assert_eq(a64_sig_kmalloc_calls, 0);
    assert_eq(a64_sig_copy_to_user_calls, 0);
}

static void test_el0t_fatal_signal_leaves_vm_before_exit(void)
{
    reset_user_fixture();
    g_task.signal = (int64_t)(1ULL << (SIGTERM - 1));
    g_task.sighand[SIGTERM].sa_handler = (void (*)(int))SIG_DFL;

    a64_sig_exit_armed = true;
    int jumped = setjmp(a64_sig_exit_jmp);
    if (!jumped) {
        (void)arch_do_signal_delivery(&g_regs);
        assert_true(false); /* must not return */
    }

    assert_eq(a64_sig_vm_leave_calls, 1);
    assert_eq(a64_sig_exit_calls, 1);
    assert_eq(a64_sig_exit_status, (uint64_t)SIGTERM);
    assert_eq(a64_sig_event_count, 2);
    assert_eq(a64_sig_events[0], A64_SIG_EVT_VM_LEAVE);
    assert_eq(a64_sig_events[1], A64_SIG_EVT_SYSCALL_EXIT);
}

static void test_el0t_missing_restorer_leaves_vm_before_exit(void)
{
    reset_user_fixture();
    g_task.signal = (int64_t)(1ULL << (SIGUSR1 - 1));
    g_task.sighand[SIGUSR1].sa_handler = (void (*)(int))0x402000ULL;
    g_task.sighand[SIGUSR1].sa_restorer = NULL;

    a64_sig_exit_armed = true;
    int jumped = setjmp(a64_sig_exit_jmp);
    if (!jumped) {
        (void)arch_do_signal_delivery(&g_regs);
        assert_true(false); /* must not return */
    }

    assert_eq(a64_sig_vm_leave_calls, 1);
    assert_eq(a64_sig_exit_calls, 1);
    assert_eq(a64_sig_exit_status, (uint64_t)SIGUSR1);
    assert_eq(a64_sig_event_count, 2);
    assert_eq(a64_sig_events[0], A64_SIG_EVT_VM_LEAVE);
    assert_eq(a64_sig_events[1], A64_SIG_EVT_SYSCALL_EXIT);
}

static void test_el0t_handler_delivery_builds_sigframe_and_updates_regs(void)
{
    reset_user_fixture();
    const uint64_t handler_va = 0x0000000000402000ULL;
    const uint64_t restorer_va = 0x0000000000403000ULL;
    const int64_t old_blocked = (int64_t)(1ULL << (SIGALRM - 1));
    const int64_t extra_mask = (int64_t)((1ULL << (SIGUSR2 - 1)) | (1ULL << (SIGKILL - 1)));

    g_task.blocked = old_blocked;
    g_task.signal = (int64_t)(1ULL << (SIGUSR1 - 1));
    g_task.sighand[SIGUSR1].sa_handler = (void (*)(int))handler_va;
    g_task.sighand[SIGUSR1].sa_restorer = (void (*)(void))restorer_va;
    g_task.sighand[SIGUSR1].sa_mask = (uint64_t)extra_mask;

    pt_regs_t before = g_regs;
    uint64_t expected_sp = (before.sp_el0 - sizeof(struct aarch64_sigframe)) & ~UINT64_C(0xf);

    int rc = arch_do_signal_delivery(&g_regs);
    assert_eq(rc, 1);

    /* Allocation & VM bracketing order. */
    assert_eq(a64_sig_kmalloc_calls, 1);
    assert_eq(a64_sig_kfree_calls, 1);
    assert_eq(a64_sig_fp_save_calls, 1);
    assert_eq(a64_sig_vm_enter_calls, 1);
    assert_eq(a64_sig_vm_enter_regs, &g_regs);
    assert_eq(a64_sig_vm_enter_nr, (uint64_t)SYS_sigreturn);
    assert_eq(a64_sig_vm_leave_calls, 1);
    assert_eq(a64_sig_copy_to_user_calls, 1);
    assert_eq(a64_sig_event_count, 3);
    assert_eq(a64_sig_events[0], A64_SIG_EVT_VM_ENTER);
    assert_eq(a64_sig_events[1], A64_SIG_EVT_COPY_TO_USER);
    assert_eq(a64_sig_events[2], A64_SIG_EVT_VM_LEAVE);

    /* Copied sigframe address, alignment, size, and content. */
    assert_eq(expected_sp & 0xfULL, 0ULL);
    assert_eq(a64_sig_copy_to_user_dst, expected_sp);
    assert_eq(a64_sig_copy_to_user_len, sizeof(struct aarch64_sigframe));
    assert_eq(sizeof(struct aarch64_sigframe), (size_t)816);

    struct aarch64_sigframe copied;
    memcpy(&copied, a64_sig_copy_to_user_buf, sizeof(copied));
    assert_eq(memcmp(&copied.regs, &before, sizeof(before)), 0);
    assert_eq(copied.blocked, (uint64_t)old_blocked);
    for (size_t i = 0; i < sizeof(copied.reserved); i++)
        assert_eq(copied.reserved[i], 0);
    for (size_t i = 0; i < 520; i++)
        assert_eq(copied.fp[i], (uint8_t)((i * 37u + 0x5au) & 0xffu));
    for (size_t i = 520; i < sizeof(copied.fp); i++)
        assert_eq(copied.fp[i], 0);

    /* Pending cleared, blocked updated (without SIGKILL), regs redirected. */
    assert_eq(g_task.signal, 0);
    assert_eq(g_task.blocked,
              (int64_t)((uint64_t)old_blocked | (1ULL << (SIGUSR2 - 1)) | (1ULL << (SIGUSR1 - 1))));
    assert_eq(g_regs.x0, (uint64_t)SIGUSR1);
    assert_eq(g_regs.x30, restorer_va);
    assert_eq(g_regs.sp_el0, expected_sp);
    assert_eq(g_regs.elr_el1, handler_va);
    assert_eq(g_regs.spsr_el1, AARCH64_USER_TASK_PSTATE);
}

static void test_el0t_kmalloc_failure_keeps_pending_and_regs(void)
{
    reset_user_fixture();
    g_task.signal = (int64_t)(1ULL << (SIGUSR1 - 1));
    g_task.sighand[SIGUSR1].sa_handler = (void (*)(int))0x402000ULL;
    g_task.sighand[SIGUSR1].sa_restorer = (void (*)(void))0x403000ULL;
    a64_sig_kmalloc_fail = true;

    pt_regs_t before = g_regs;
    int rc = arch_do_signal_delivery(&g_regs);
    assert_eq(rc, 0);
    assert_eq(g_task.signal, (int64_t)(1ULL << (SIGUSR1 - 1)));
    assert_eq(memcmp(&g_regs, &before, sizeof(before)), 0);
    assert_eq(a64_sig_kmalloc_calls, 1);
    assert_eq(a64_sig_kfree_calls, 0);
    assert_eq(a64_sig_copy_to_user_calls, 0);
    assert_eq(a64_sig_vm_enter_calls, 0);
    assert_eq(a64_sig_vm_leave_calls, 0);
}

static void test_el0t_copy_to_user_failure_rolls_back_and_frees(void)
{
    reset_user_fixture();
    g_task.signal = (int64_t)(1ULL << (SIGUSR1 - 1));
    g_task.sighand[SIGUSR1].sa_handler = (void (*)(int))0x402000ULL;
    g_task.sighand[SIGUSR1].sa_restorer = (void (*)(void))0x403000ULL;
    a64_sig_copy_to_user_rc = -EFAULT;

    pt_regs_t before = g_regs;
    int rc = arch_do_signal_delivery(&g_regs);
    assert_eq(rc, 0);
    assert_eq(g_task.signal, (int64_t)(1ULL << (SIGUSR1 - 1)));
    assert_eq(memcmp(&g_regs, &before, sizeof(before)), 0);
    assert_eq(a64_sig_kmalloc_calls, 1);
    assert_eq(a64_sig_kfree_calls, 1);
    assert_eq(a64_sig_vm_enter_calls, 1);
    assert_eq(a64_sig_vm_leave_calls, 1);
    assert_eq(a64_sig_copy_to_user_calls, 1);
}

HOST_CASE(aarch64_signal_delivery, test_null_current_task_returns_zero, NULL, test_null_current_task_returns_zero, NULL);
HOST_CASE(aarch64_signal_delivery, test_kernel_thread_returns_zero_and_keeps_pending, NULL, test_kernel_thread_returns_zero_and_keeps_pending, NULL);
HOST_CASE(aarch64_signal_delivery, test_null_regs_clears_ignored_and_preserves_deliverable, NULL, test_null_regs_clears_ignored_and_preserves_deliverable, NULL);
HOST_CASE(aarch64_signal_delivery, test_non_el0t_frame_clears_ignored_without_touching_regs, NULL, test_non_el0t_frame_clears_ignored_without_touching_regs, NULL);
HOST_CASE(aarch64_signal_delivery, test_el0t_no_deliverable_signal_returns_zero, NULL, test_el0t_no_deliverable_signal_returns_zero, NULL);
HOST_CASE(aarch64_signal_delivery, test_el0t_fatal_signal_leaves_vm_before_exit, NULL, test_el0t_fatal_signal_leaves_vm_before_exit, NULL);
HOST_CASE(aarch64_signal_delivery, test_el0t_missing_restorer_leaves_vm_before_exit, NULL, test_el0t_missing_restorer_leaves_vm_before_exit, NULL);
HOST_CASE(aarch64_signal_delivery, test_el0t_handler_delivery_builds_sigframe_and_updates_regs, NULL, test_el0t_handler_delivery_builds_sigframe_and_updates_regs, NULL);
HOST_CASE(aarch64_signal_delivery, test_el0t_kmalloc_failure_keeps_pending_and_regs, NULL, test_el0t_kmalloc_failure_keeps_pending_and_regs, NULL);
HOST_CASE(aarch64_signal_delivery, test_el0t_copy_to_user_failure_rolls_back_and_frees, NULL, test_el0t_copy_to_user_failure_rolls_back_and_frees, NULL);


static void test_el0t_sa_siginfo_and_sa_restart(void)
{
    TEST_SUITE("aarch64 arch_do_signal_delivery — SA_SIGINFO and SA_RESTART");

    /* Part 1: SA_SIGINFO pushes 128B siginfo_t and sets x0/x1/x2 */
    reset_user_fixture();
    int rtsig = SIGRTMIN_KERNEL + 2;
    g_task.sighand[rtsig].sa_handler = (void (*)(int))0x407000ULL;
    g_task.sighand[rtsig].sa_restorer = (void (*)(void))0x408000ULL;
    g_task.sighand[rtsig].sa_flags = SA_SIGINFO;
    g_task.sigq[0].used = 1;
    g_task.sigq[0].sig = (uint8_t)rtsig;
    g_task.sigq[0].si_code = SI_QUEUE;
    g_task.sigq[0].sender_pid = 654;
    g_task.sigq[0].sender_uid = 0;
    g_task.sigq[0].seq = 1;
    g_task.sigq[0].sigval_raw = 0x13572468ULL;
    __atomic_store_n(&g_task.signal, SIG_BIT(rtsig), __ATOMIC_RELAXED);

    int rc = arch_do_signal_delivery(&g_regs);
    assert_eq(1, rc);
    assert_eq(2, a64_sig_copy_to_user_calls);
    assert_eq((uint64_t)rtsig, g_regs.x0);
    assert_eq(g_regs.sp_el0 + sizeof(struct aarch64_sigframe), g_regs.x1);
    assert_eq(0ULL, g_regs.x1 & 15ULL);
    assert_eq(0ULL, g_regs.x2);
    assert_eq(g_regs.x1, a64_sig_copy_to_user_dst);
    assert_eq(sizeof(siginfo_t), a64_sig_copy_to_user_len);

    siginfo_t got_si;
    memcpy(&got_si, a64_sig_copy_to_user_buf, sizeof(got_si));
    assert_eq(rtsig, got_si.si_signo);
    assert_eq(SI_QUEUE, got_si.si_code);
    assert_eq(654, got_si.si_pid);
    assert_eq(0x13572468ULL, (uint64_t)(uintptr_t)got_si.si_ptr);
    assert_eq(a64_sig_kmalloc_calls, a64_sig_kfree_calls);

    /* Part 2: SA_RESTART rewinds elr_el1 by 4 and restores orig x0 */
    reset_user_fixture();
    g_regs.elr_el1 = 0x402004ULL;
    g_regs.x0 = (uint64_t)(int64_t)-EINTR;
    g_task.syscall_restart_pending = true;
    g_task.syscall_restart_arg0 = 0x555ULL;
    g_task.sighand[SIGUSR1].sa_handler = (void (*)(int))0x407000ULL;
    g_task.sighand[SIGUSR1].sa_restorer = (void (*)(void))0x408000ULL;
    g_task.sighand[SIGUSR1].sa_flags = SA_RESTART;
    __atomic_store_n(&g_task.signal, SIG_BIT(SIGUSR1), __ATOMIC_RELAXED);

    assert_eq(1, arch_do_signal_delivery(&g_regs));
    assert_true(!g_task.syscall_restart_pending);
    assert_eq(1, a64_sig_copy_to_user_calls);

    struct aarch64_sigframe saved;
    memcpy(&saved, a64_sig_copy_to_user_buf, sizeof(saved));
    assert_eq(0x402000ULL, saved.regs.elr_el1);
    assert_eq(0x555ULL, saved.regs.x0);
    assert_eq(a64_sig_kmalloc_calls, a64_sig_kfree_calls);

    /* Part 3: Without SA_RESTART, saved frame keeps -EINTR and original elr_el1 */
    reset_user_fixture();
    g_regs.elr_el1 = 0x402004ULL;
    g_regs.x0 = (uint64_t)(int64_t)-EINTR;
    g_task.syscall_restart_pending = true;
    g_task.syscall_restart_arg0 = 0x555ULL;
    g_task.sighand[SIGUSR1].sa_handler = (void (*)(int))0x407000ULL;
    g_task.sighand[SIGUSR1].sa_restorer = (void (*)(void))0x408000ULL;
    g_task.sighand[SIGUSR1].sa_flags = 0;
    __atomic_store_n(&g_task.signal, SIG_BIT(SIGUSR1), __ATOMIC_RELAXED);

    assert_eq(1, arch_do_signal_delivery(&g_regs));
    memcpy(&saved, a64_sig_copy_to_user_buf, sizeof(saved));
    assert_eq(0x402004ULL, saved.regs.elr_el1);
    assert_eq((uint64_t)(int64_t)-EINTR, saved.regs.x0);
}

HOST_CASE(aarch64_signal_delivery, test_el0t_sa_siginfo_and_sa_restart, NULL, test_el0t_sa_siginfo_and_sa_restart, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
