/* @os01-test
 * id: test_signal_wait_rules
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: pr
 * link: signal-wait-rules
 */
#define BLOCKER_TEST_SPIES 1
#include "test_framework.h"
#include "../mock/blocker_runtime.h"
#include <sched/signal.h>
#include <string.h>

spinlock_T task_list_lock = { .lock = 1 };
task_union_t init_task_union = { .task = INIT_TASK(init_task_union.task) };
static int mock_task_wake_calls;

list_t *task_list_next(list_t *pos) { return pos->next; }
void task_wake(task_t *t)
{
    mock_task_wake_calls++;
    if (t) t->state = TASK_RUNNING;
}

extern int task_send_signal(int pid, int sig);
extern int signal_pgrp(pid_t target, int sig);

static void dummy_handler(int sig) { (void)sig; }

static void init_user_task(task_t *t, int pid)
{
    memset(t, 0, sizeof(*t));
    t->pid = pid;
    t->state = TASK_RUNNING;
}

static void suite_handler_and_default_fatal(void)
{
    TEST_SUITE("signal_abort_mask: handler and default fatal signals");
    task_t t;
    init_user_task(&t, 42);

    t.sighand[SIGALRM].sa_handler = dummy_handler;
    uint64_t mask = signal_abort_mask(&t);

    assert_true((mask & (1ULL << SIGALRM)) != 0);
    assert_true((mask & (1ULL << SIGTERM)) != 0);
    assert_true((mask & (1ULL << SIGINT)) != 0);
    assert_true((mask & (1ULL << 0)) == 0);

    __atomic_store_n(&t.signal, 1ULL << SIGALRM, __ATOMIC_RELAXED);
    assert_true(signal_wait_should_abort(&t));
    /* Must not clear pending signal bit. */
    assert_eq(1ULL << SIGALRM, __atomic_load_n(&t.signal, __ATOMIC_RELAXED));
}

static void suite_pid1_special_case(void)
{
    TEST_SUITE("signal_abort_mask: PID 1 ignores SIG_DFL fatal, honors handler");
    task_t t;
    init_user_task(&t, 1);

    uint64_t mask = signal_abort_mask(&t);
    assert_true((mask & (1ULL << SIGTERM)) == 0);
    assert_true((mask & (1ULL << SIGALRM)) == 0);
    assert_true((mask & (1ULL << SIGINT)) == 0);

    __atomic_store_n(&t.signal, (1ULL << SIGTERM) | (1ULL << SIGALRM),
                     __ATOMIC_RELAXED);
    assert_false(signal_wait_should_abort(&t));

    /* Explicit handler on PID 1 DOES abort */
    t.sighand[SIGUSR1].sa_handler = dummy_handler;
    mask = signal_abort_mask(&t);
    assert_true((mask & (1ULL << SIGUSR1)) != 0);

    __atomic_store_n(&t.signal, 1ULL << SIGUSR1, __ATOMIC_RELAXED);
    assert_true(signal_wait_should_abort(&t));
}

static void suite_default_and_explicit_ignore(void)
{
    TEST_SUITE("signal_abort_mask: default ignored and SIG_IGN do not abort");
    task_t t;
    init_user_task(&t, 10);

    t.sighand[SIGTERM].sa_handler = SIG_IGN;
    t.sighand[SIGALRM].sa_handler = SIG_IGN;
    uint64_t mask = signal_abort_mask(&t);

    assert_true((mask & (1ULL << SIGCHLD)) == 0);
    assert_true((mask & (1ULL << SIGURG)) == 0);
    assert_true((mask & (1ULL << SIGWINCH)) == 0);
    assert_true((mask & (1ULL << SIGCONT)) == 0);
    assert_true((mask & (1ULL << SIGTSTP)) == 0);
    assert_true((mask & (1ULL << SIGTTIN)) == 0);
    assert_true((mask & (1ULL << SIGTTOU)) == 0);
    assert_true((mask & (1ULL << SIGTERM)) == 0);
    assert_true((mask & (1ULL << SIGALRM)) == 0);

    __atomic_store_n(&t.signal,
                     (1ULL << SIGCHLD) | (1ULL << SIGURG) |
                     (1ULL << SIGWINCH) | (1ULL << SIGCONT) |
                     (1ULL << SIGTSTP) | (1ULL << SIGTTIN) |
                     (1ULL << SIGTTOU) | (1ULL << SIGTERM) |
                     (1ULL << SIGALRM),
                     __ATOMIC_RELAXED);
    assert_false(signal_wait_should_abort(&t));
}

static void suite_blocked_and_adjacent_bits(void)
{
    TEST_SUITE("signal_abort_mask: blocked bit N-1 and adjacent bits");
    task_t t;
    init_user_task(&t, 11);

    /* Block SIGALRM (14 -> bit 13) */
    t.blocked = (1ULL << (SIGALRM - 1));
    uint64_t mask = signal_abort_mask(&t);
    assert_true((mask & (1ULL << SIGALRM)) == 0);
    assert_true((mask & (1ULL << SIGPIPE)) != 0);
    assert_true((mask & (1ULL << SIGTERM)) != 0);

    __atomic_store_n(&t.signal, 1ULL << SIGALRM, __ATOMIC_RELAXED);
    assert_false(signal_wait_should_abort(&t));

    /* Block ONLY adjacent bits (SIGALRM-1=13 -> bit 12, SIGALRM+1=15 -> bit 14) */
    t.blocked = (1ULL << (SIGALRM - 2)) | (1ULL << SIGALRM);
    mask = signal_abort_mask(&t);
    assert_true((mask & (1ULL << SIGALRM)) != 0);
    assert_true((mask & (1ULL << SIGPIPE)) == 0);
    assert_true((mask & (1ULL << SIGTERM)) == 0);
    assert_true(signal_wait_should_abort(&t));
}

static void suite_kill_and_stop_unblockable(void)
{
    TEST_SUITE("signal_abort_mask: SIGKILL and SIGSTOP ignore blocked mask");
    task_t t;
    init_user_task(&t, 12);

    t.blocked = ~0ULL;
    uint64_t mask = signal_abort_mask(&t);
    assert_true((mask & (1ULL << SIGKILL)) != 0);
    assert_true((mask & (1ULL << SIGSTOP)) != 0);
    assert_true((mask & (1ULL << SIGTERM)) == 0);

    __atomic_store_n(&t.signal, 1ULL << SIGKILL, __ATOMIC_RELAXED);
    assert_true(signal_wait_should_abort(&t));

    __atomic_store_n(&t.signal, 1ULL << SIGSTOP, __ATOMIC_RELAXED);
    assert_true(signal_wait_should_abort(&t));
}

static void suite_sig_zero_probe(void)
{
    TEST_SUITE("task_send_signal & signal_pgrp: sig == 0 probes liveness without delivery");
    list_init(&init_task_union.task.list);
    mock_task_wake_calls = 0;

    task_t t;
    init_user_task(&t, 77);
    t.pgrp = 77;
    t.state = TASK_INTERRUPTIBLE;
    list_add_to_before(&init_task_union.task.list, &t.list);

    task_t kt;
    init_user_task(&kt, 78);
    kt.pgrp = 77;
    kt.flags = PF_KTHREAD;
    list_add_to_before(&init_task_union.task.list, &kt.list);

    /* sig == 0 probes liveness without setting signal bits or waking */
    assert_eq(0, task_send_signal(77, 0));
    assert_eq(0ULL, __atomic_load_n(&t.signal, __ATOMIC_RELAXED));
    assert_eq(TASK_INTERRUPTIBLE, t.state);
    assert_eq(0, mock_task_wake_calls);

    assert_eq(-ESRCH, task_send_signal(999, 0));
    assert_eq(-EPERM, task_send_signal(78, 0));

    /* signal_pgrp with sig == 0 probes process group without delivery */
    assert_eq(0, signal_pgrp(77, 0));
    assert_eq(0ULL, __atomic_load_n(&t.signal, __ATOMIC_RELAXED));
    assert_eq(0, mock_task_wake_calls);
    assert_eq(-ESRCH, signal_pgrp(999, 0));
    assert_eq(-EINVAL, signal_pgrp(77, -1));
    assert_eq(-EINVAL, signal_pgrp(77, NSIG));

    /* Non-zero signal delivers and wakes interruptible target */
    assert_eq(0, task_send_signal(77, SIGTERM));
    assert_eq(1ULL << SIGTERM, __atomic_load_n(&t.signal, __ATOMIC_RELAXED));
    assert_eq(TASK_RUNNING, t.state);
    assert_eq(1, mock_task_wake_calls);

    list_init(&init_task_union.task.list);
}

static void suite_pending_fatal_rules(void)
{
    TEST_SUITE("signal_pending_fatal: fatal vs ignored, caught, blocked, PID 1, SIGKILL");
    task_t t;
    init_user_task(&t, 42);
    mock_sched_current = &t;

    /* Empty pending mask -> false */
    assert_false(signal_pending_fatal_for(NULL));
    assert_false(signal_pending_fatal_for(&t));
    assert_false(signal_pending_fatal());

    /* Default-ignored signals are not fatal */
    __atomic_store_n(&t.signal,
                     (1ULL << SIGCHLD) | (1ULL << SIGURG) |
                     (1ULL << SIGWINCH) | (1ULL << SIGCONT) |
                     (1ULL << SIGTSTP) | (1ULL << SIGTTIN) |
                     (1ULL << SIGTTOU),
                     __ATOMIC_RELAXED);
    assert_false(signal_pending_fatal());

    /* Caught or explicitly ignored SIGTERM is not fatal */
    __atomic_store_n(&t.signal, 1ULL << SIGTERM, __ATOMIC_RELAXED);
    t.sighand[SIGTERM].sa_handler = dummy_handler;
    assert_false(signal_pending_fatal());
    t.sighand[SIGTERM].sa_handler = SIG_IGN;
    assert_false(signal_pending_fatal());

    /* SIG_DFL SIGTERM is fatal unless blocked */
    t.sighand[SIGTERM].sa_handler = SIG_DFL;
    assert_true(signal_pending_fatal());
    /* Must not clear pending signal bit */
    assert_eq(1ULL << SIGTERM, __atomic_load_n(&t.signal, __ATOMIC_RELAXED));

    t.blocked = (1ULL << (SIGTERM - 1));
    assert_false(signal_pending_fatal());

    /* SIGKILL and SIGSTOP ignore blocked mask */
    t.blocked = ~0ULL;
    __atomic_store_n(&t.signal, 1ULL << SIGKILL, __ATOMIC_RELAXED);
    assert_true(signal_pending_fatal());
    __atomic_store_n(&t.signal, 1ULL << SIGSTOP, __ATOMIC_RELAXED);
    assert_true(signal_pending_fatal());

    /* PID 1 is immune to SIG_DFL fatal signals */
    t.pid = 1;
    t.blocked = 0;
    __atomic_store_n(&t.signal, (1ULL << SIGTERM) | (1ULL << SIGKILL),
                     __ATOMIC_RELAXED);
    assert_false(signal_pending_fatal());

    mock_sched_current = &init_task_union.task;
}

static void dummy_restorer(void) {}

static void suite_dequeue_priority_and_states(void)
{
    TEST_SUITE("signal_dequeue_action: SIGKILL priority, ordering, SIG_IGN, SIG_DFL, PID 1");
    task_t t;
    init_user_task(&t, 42);

    /* NULL and empty return NONE */
    struct signal_delivery_action act = signal_dequeue_action(NULL);
    assert_eq(SIGNAL_ACTION_NONE, act.kind);
    act = signal_dequeue_action(&t);
    assert_eq(SIGNAL_ACTION_NONE, act.kind);

    /* SIGKILL takes priority over lower-numbered caught/fatal signals */
    t.sighand[SIGHUP].sa_handler = dummy_handler;
    t.sighand[SIGHUP].sa_restorer = dummy_restorer;
    t.blocked = ~0ULL; /* SIGKILL is unblockable */
    __atomic_store_n(&t.signal, (1ULL << SIGHUP) | (1ULL << SIGKILL),
                     __ATOMIC_RELAXED);
    act = signal_dequeue_action(&t);
    assert_eq(SIGNAL_ACTION_TERMINATE, act.kind);
    assert_eq(SIGKILL, act.sig);
    /* SIGKILL bit cleared, SIGHUP remains pending */
    assert_eq(1ULL << SIGHUP, __atomic_load_n(&t.signal, __ATOMIC_RELAXED));

    /* Lowest-numbered unblocked signal wins when SIGKILL not pending;
     * SIG_IGN and default-ignored SIG_DFL are consumed transparently. */
    t.blocked = 0;
    t.sighand[SIGINT].sa_handler = SIG_IGN;
    t.sighand[SIGUSR1].sa_handler = dummy_handler;
    t.sighand[SIGUSR1].sa_restorer = dummy_restorer;
    t.sighand[SIGUSR1].sa_mask = (1ULL << (SIGUSR2 - 1)) |
                                 (1ULL << (SIGKILL - 1)) |
                                 (1ULL << (SIGSTOP - 1));
    __atomic_store_n(&t.signal,
                     (1ULL << SIGINT) | (1ULL << SIGCHLD) |
                     (1ULL << SIGUSR1) | (1ULL << SIGTERM),
                     __ATOMIC_RELAXED);
    act = signal_dequeue_action(&t);
    assert_eq(SIGNAL_ACTION_HANDLE, act.kind);
    assert_eq(SIGUSR1, act.sig);
    assert_true(act.handler == dummy_handler);
    assert_true(act.restorer == dummy_restorer);
    /* SIGINT (SIG_IGN) cleared, SIGCHLD > SIGUSR1 not yet scanned,
     * SIGUSR1 pending bit preserved until signal_commit_handler(). */
    assert_true((__atomic_load_n(&t.signal, __ATOMIC_RELAXED) & (1ULL << SIGINT)) == 0);
    assert_true((__atomic_load_n(&t.signal, __ATOMIC_RELAXED) & (1ULL << SIGUSR1)) != 0);

    /* Commit masks SIGUSR1 + sa_mask, strips SIGKILL/SIGSTOP, clears pending bit */
    signal_commit_handler(&t, act.sig, act.sa_mask);
    assert_true((__atomic_load_n(&t.signal, __ATOMIC_RELAXED) & (1ULL << SIGUSR1)) == 0);
    assert_true((t.blocked & (1ULL << (SIGUSR1 - 1))) != 0);
    assert_true((t.blocked & (1ULL << (SIGUSR2 - 1))) != 0);
    assert_true((t.blocked & (1ULL << (SIGKILL - 1))) == 0);
    assert_true((t.blocked & (1ULL << (SIGSTOP - 1))) == 0);

    /* Handler without restorer -> SIGNAL_ACTION_NO_RESTORER on non-PID-1 */
    init_user_task(&t, 42);
    t.sighand[SIGUSR1].sa_handler = dummy_handler;
    t.sighand[SIGUSR1].sa_restorer = NULL;
    __atomic_store_n(&t.signal, 1ULL << SIGUSR1, __ATOMIC_RELAXED);
    act = signal_dequeue_action(&t);
    assert_eq(SIGNAL_ACTION_NO_RESTORER, act.kind);
    assert_eq(SIGUSR1, act.sig);
    assert_eq(0ULL, __atomic_load_n(&t.signal, __ATOMIC_RELAXED));

    /* PID 1 ignores SIG_DFL fatal and missing-restorer, honors valid handler */
    init_user_task(&t, 1);
    t.sighand[SIGUSR1].sa_handler = dummy_handler;
    t.sighand[SIGUSR1].sa_restorer = NULL;
    t.sighand[SIGUSR2].sa_handler = dummy_handler;
    t.sighand[SIGUSR2].sa_restorer = dummy_restorer;
    __atomic_store_n(&t.signal,
                     (1ULL << SIGTERM) | (1ULL << SIGUSR1) | (1ULL << SIGUSR2),
                     __ATOMIC_RELAXED);
    act = signal_dequeue_action(&t);
    assert_eq(SIGNAL_ACTION_HANDLE, act.kind);
    assert_eq(SIGUSR2, act.sig);
    /* SIGUSR1 (10) cleared; SIGUSR2 (12) pending until commit; SIGTERM (15) not yet scanned. */
    assert_eq((1ULL << SIGUSR2) | (1ULL << SIGTERM),
              __atomic_load_n(&t.signal, __ATOMIC_RELAXED));
    signal_commit_handler(&t, act.sig, act.sa_mask);
    /* Next dequeue consumes PID 1's SIG_DFL SIGTERM and returns NONE. */
    act = signal_dequeue_action(&t);
    assert_eq(SIGNAL_ACTION_NONE, act.kind);
    assert_eq(0ULL, __atomic_load_n(&t.signal, __ATOMIC_RELAXED));
}

static void suite_clear_ignored(void)
{
    TEST_SUITE("signal_clear_ignored: clears ignored/PID1, preserves fatal and caught");
    task_t t;
    init_user_task(&t, 42);
    t.sighand[SIGINT].sa_handler = SIG_IGN;
    t.sighand[SIGUSR1].sa_handler = dummy_handler;
    t.sighand[SIGUSR1].sa_restorer = dummy_restorer;
    __atomic_store_n(&t.signal,
                     (1ULL << SIGINT) | (1ULL << SIGCHLD) |
                     (1ULL << SIGTERM) | (1ULL << SIGUSR1),
                     __ATOMIC_RELAXED);
    signal_clear_ignored(&t);
    assert_eq((1ULL << SIGTERM) | (1ULL << SIGUSR1),
              __atomic_load_n(&t.signal, __ATOMIC_RELAXED));

    /* PID 1 clears SIG_DFL fatal too */
    t.pid = 1;
    signal_clear_ignored(&t);
    assert_eq(1ULL << SIGUSR1, __atomic_load_n(&t.signal, __ATOMIC_RELAXED));
}

int main(void)
{
    suite_handler_and_default_fatal();
    suite_pid1_special_case();
    suite_default_and_explicit_ignore();
    suite_blocked_and_adjacent_bits();
    suite_kill_and_stop_unblockable();
    suite_sig_zero_probe();
    suite_pending_fatal_rules();
    suite_dequeue_priority_and_states();
    suite_clear_ignored();

    printf("\n%s: %d total, %d passed, %d failed\n", "test_signal_wait_rules",
           __test_stats.total, __test_stats.passed, __test_stats.failed);
    return __test_stats.failed > 0 ? 1 : 0;
}
