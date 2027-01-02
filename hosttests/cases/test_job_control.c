/* @os01-test
 * id: test_job_control
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: pr
 * link: job-control
 * scenarios: [sched.job_control.host]
 */
#define BLOCKER_TEST_SPIES 1

#include "test_framework.h"
#include "../mock/blocker_runtime.h"
#include <sched/signal.h>
#include <sched/thread.h>
#include <sched/internal.h>
#include <syscall/dispatch.h>
#include <uapi/syscall.h>
#include <sys/wait.h>
extern int64_t do_waitpid(int64_t pid, int *user_status, int options);
extern int64_t do_wait4(int64_t pid, int *user_status, int options, struct rusage *user_rusage);
#include <memory/uaccess.h>
#include <errno.h>
#include <string.h>
#include "../mock/test_cpu_capacity.h"

/* Forward declarations for compat_sys_wait4 (from kernel/syscall/compat/proc.c). */
extern int64_t compat_sys_wait4(syscall_ctx_t *ctx);

/* ── Controlled stubs for core.c, wait.c & compat/proc.c ────── */
static int mock_copy_to_user_fail = 0;
ssize_t copy_to_user_ft_res(void *dst, const void *src, size_t n,
                            void (*on_fault)(void *), void *arg)
{
    (void)on_fault; (void)arg;
    if (mock_copy_to_user_fail)
        return -EFAULT;
    memcpy(dst, src, n);
    return (ssize_t)n;
}

ssize_t copy_from_user_ft_res(void *dst, const void *src, size_t n,
                              void (*on_fault)(void *), void *arg)
{
    (void)on_fault; (void)arg;
    memcpy(dst, src, n);
    return (ssize_t)n;
}

static int mock_remote_notify_calls = 0;
void sched_notify_remote_cpu(unsigned cpu)
{
    (void)cpu;
    mock_remote_notify_calls++;
}

void sched_balance(percpu_t *rq) { (void)rq; }

bool syscall_check_user_range(uint64_t addr, uint64_t len, bool write)
{
    (void)addr;
    (void)len;
    (void)write;
    return true;
}

static uint64_t mock_last_dispatch_nr = 0;
static uint64_t mock_last_dispatch_opts = 0;
int64_t syscall_dispatch(syscall_ctx_t *ctx)
{
    mock_last_dispatch_nr = ctx->nr;
    mock_last_dispatch_opts = ctx->args[2];
    return 0;
}

static int mock_free_reaped_calls = 0;
void sched_free_reaped_task(task_t *t)
{
    (void)t;
    mock_free_reaped_calls++;
}

void exec_retire_test_before_wait(task_t *waiter, int64_t pid)
{
    (void)waiter;
    (void)pid;
}

void exec_retire_test_task_freed(int64_t pid, uint64_t birth_id)
{
    (void)pid;
    (void)birth_id;
}

void sched_hook_note_wait_status(int req_pid, int child_pid, int exit_code, int rc)
{
    (void)req_pid;
    (void)child_pid;
    (void)exit_code;
    (void)rc;
}

/* Unused compat/proc.c symbols kept linkable with --gc-sections if needed */
int64_t sched_clone_thread(const struct os01_thread_create_args *args,
                           void *arch_frame, int *ptid, int *ctid, bool set_tls)
{
    (void)args; (void)arch_frame; (void)ptid; (void)ctid; (void)set_tls;
    return -ENOSYS;
}

/* ── --wrap=schedule & --wrap=task_wake spies ───────────────── */
extern void __real_schedule(void);
extern void __real_task_wake(task_t *t);

void __wrap_schedule(void)
{
    __real_schedule();
}

static int mock_wake_calls = 0;
static task_t *mock_last_woken = NULL;
void __wrap_task_wake(task_t *t)
{
    mock_wake_calls++;
    mock_last_woken = t;
    __atomic_store_n(&t->state, TASK_RUNNING, __ATOMIC_RELEASE);
}

/* ── Test environment helpers ───────────────────────────────── */
static uint64_t test_cpu_mask_word = 1ULL;
static thread_t test_threads[16];
static int test_thread_idx = 0;

static void init_test_task(task_t *t, int64_t pid, pid_t pgrp, pid_t sess, task_t *parent)
{
    memset(t, 0, sizeof(*t));
    thread_t *th = &test_threads[(test_thread_idx++) % 16];
    memset(th, 0, sizeof(*th));
    list_init(&t->list);
    list_init(&t->tg_node);
    list_init(&t->io_wait_node);
    list_init(&t->wait_list);
    t->thread = th;
    t->pid = pid;
    t->tgid = pid;
    t->pgrp = pgrp;
    t->session = sess;
    t->parent = parent;
    t->flags = PF_PROCESS;
    t->state = TASK_RUNNING;
    t->cpu = 0;
    t->allowed_cpus.bits = &test_cpu_mask_word;
}

static void reset_env(void)
{
    sched_notify_reset();
    mock_copy_to_user_fail = 0;
    mock_free_reaped_calls = 0;
    mock_switch_calls = 0;
    mock_wake_calls = 0;
    mock_last_woken = NULL;
    mock_last_dispatch_nr = 0;
    mock_last_dispatch_opts = 0;

    test_thread_idx = 0;
    list_init(&init_task_union.task.list);
    user_init_task = NULL;
}

static void add_task_to_list(task_t *t)
{
    list_add_to_before(&init_task_union.task.list, &t->list);
}

/* ── 1. Signal classification, dequeue & PID 1 immunity ─────── */
static void test_signal_classification_and_dequeue(void)
{
    reset_env();

    assert_true(signal_is_stop_sig(SIGSTOP));
    assert_true(signal_is_stop_sig(SIGTSTP));
    assert_true(signal_is_stop_sig(SIGTTIN));
    assert_true(signal_is_stop_sig(SIGTTOU));
    assert_true(!signal_is_stop_sig(SIGCONT));
    assert_true(!signal_is_stop_sig(SIGKILL));

    assert_true(signal_is_default_ignored(SIGCHLD));
    assert_true(signal_is_default_ignored(SIGCONT));
    assert_true(signal_is_default_ignored(SIGURG));
    assert_true(signal_is_default_ignored(SIGWINCH));
    assert_true(!signal_is_default_ignored(SIGSTOP));
    assert_true(!signal_is_default_ignored(SIGTSTP));
    assert_true(!signal_is_default_ignored(SIGTTIN));
    assert_true(!signal_is_default_ignored(SIGTTOU));

    task_t t;
    init_test_task(&t, 42, 42, 42, NULL);
    t.cont_seq = 7;

    /* SIGSTOP aborts wait, is NOT fatal, dequeues SIGNAL_ACTION_STOP */
    t.signal = (1ULL << (SIGSTOP - 1));
    assert_true(signal_wait_should_abort(&t));
    assert_true(!signal_pending_fatal_for(&t));

    struct signal_delivery_action act = signal_dequeue_action(&t);
    assert_eq(act.kind, SIGNAL_ACTION_STOP);
    assert_eq(act.sig, SIGSTOP);
    assert_eq(act.cont_seq, 7U);
    assert_eq(t.signal, 0);

    /* SIGTSTP with SIG_IGN is ignored and does not abort wait */
    t.sighand[SIGTSTP].sa_handler = SIG_IGN;
    t.signal = (1ULL << (SIGTSTP - 1));
    assert_true(!signal_wait_should_abort(&t));
    act = signal_dequeue_action(&t);
    assert_eq(act.kind, SIGNAL_ACTION_NONE);

    /* PID 1 is immune to SIG_DFL stop signals */
    task_t init_t;
    init_test_task(&init_t, 1, 1, 1, NULL);
    init_t.signal = (1ULL << (SIGSTOP - 1)) | (1ULL << (SIGTSTP - 1));
    assert_true(!signal_wait_should_abort(&init_t));
    act = signal_dequeue_action(&init_t);
    assert_eq(act.kind, SIGNAL_ACTION_NONE);
    assert_eq(init_t.signal, 0);
}

/* ── 2. SIGCONT/stop cancellation, SIGKILL wake, cont_seq race ─ */
static task_t *g_stop_victim = NULL;
static void wake_victim_on_schedule(task_t *prev, task_t *next)
{
    (void)prev; (void)next;
    if (g_stop_victim) {
        uint64_t f = spin_lock_irqsave(&task_list_lock);
        sched_signal_post_locked(g_stop_victim, SIGCONT);
        spin_unlock_irqrestore(&task_list_lock, f);
    }
}

static void test_stop_cont_and_races(void)
{
    reset_env();

    task_t parent, child;
    init_test_task(&parent, 10, 10, 10, NULL);
    init_test_task(&child, 20, 20, 10, &parent);
    add_task_to_list(&parent);
    add_task_to_list(&child);

    /* Normal single-thread sched_do_stop + SIGCONT wake */
    mock_sched_current = (&child);
    g_stop_victim = &child;
    mock_switch_hook = wake_victim_on_schedule;
    sched_do_stop(SIGTSTP, child.cont_seq);

    assert_eq(mock_switch_calls, 1);
    assert_eq(child.state, TASK_RUNNING);
    assert_eq(child.stop_sig, SIGTSTP);
    assert_eq(child.wait_stop_pending, false);
    assert_eq(child.wait_cont_pending, true);
    assert_eq(child.cont_seq, 1U);
    assert_true((parent.signal & (1ULL << (SIGCHLD - 1))) != 0);

    /* cont_seq race: SIGCONT posted between dequeue and sched_do_stop */
    mock_switch_calls = 0;
    uint32_t sampled = child.cont_seq;
    {
        uint64_t f = spin_lock_irqsave(&task_list_lock);
        sched_signal_post_locked(&child, SIGCONT);
        spin_unlock_irqrestore(&task_list_lock, f);
    }
    assert_eq(child.cont_seq, sampled + 1U);
    sched_do_stop(SIGSTOP, sampled);
    assert_eq(mock_switch_calls, 0);
    assert_eq(child.state, TASK_RUNNING);

    /* Stop signal clears pending SIGCONT; SIGCONT clears pending stop signals */
    child.signal = (1ULL << (SIGCONT - 1));
    {
        uint64_t f = spin_lock_irqsave(&task_list_lock);
        sched_signal_post_locked(&child, SIGTSTP);
        spin_unlock_irqrestore(&task_list_lock, f);
    }
    assert_true((child.signal & (1ULL << (SIGCONT - 1))) == 0);
    assert_true((child.signal & (1ULL << (SIGTSTP - 1))) != 0);

    {
        uint64_t f = spin_lock_irqsave(&task_list_lock);
        sched_signal_post_locked(&child, SIGCONT);
        spin_unlock_irqrestore(&task_list_lock, f);
    }
    assert_true((child.signal & SIGNAL_STOP_MASK) == 0);

    /* SIGTERM does NOT wake TASK_STOPPED; SIGKILL DOES wake TASK_STOPPED */
    child.state = TASK_STOPPED;
    mock_wake_calls = 0;
    {
        uint64_t f = spin_lock_irqsave(&task_list_lock);
        sched_signal_post_locked(&child, SIGTERM);
        spin_unlock_irqrestore(&task_list_lock, f);
    }
    assert_eq(mock_wake_calls, 0);
    assert_eq(child.state, TASK_STOPPED);

    {
        uint64_t f = spin_lock_irqsave(&task_list_lock);
        sched_signal_post_locked(&child, SIGKILL);
        spin_unlock_irqrestore(&task_list_lock, f);
    }
    assert_eq(mock_wake_calls, 1);
    assert_eq(child.state, TASK_RUNNING);
}

/* ── 3. waitpid WUNTRACED / WCONTINUED / pgrp / -EFAULT / compat */
static void test_waitpid_and_compat(void)
{
    reset_env();

    /* Verify libc wait.h macros */
    int st_stop = WAIT_STATUS_STOPPED(SIGTSTP);
    assert_true(WIFSTOPPED(st_stop));
    assert_eq(WSTOPSIG(st_stop), SIGTSTP);
    assert_true(!WIFEXITED(st_stop));
    assert_true(!WIFSIGNALED(st_stop));
    assert_true(!WIFCONTINUED(st_stop));

    int st_cont = WAIT_STATUS_CONTINUED;
    assert_true(WIFCONTINUED(st_cont));
    assert_true(!WIFSIGNALED(st_cont));
    assert_true(!WIFSTOPPED(st_cont));
    assert_true(!WIFEXITED(st_cont));

    task_t parent, child1, child2;
    init_test_task(&parent, 100, 100, 100, NULL);
    init_test_task(&child1, 101, 100, 100, &parent);
    init_test_task(&child2, 102, 200, 100, &parent);
    add_task_to_list(&parent);
    add_task_to_list(&child1);
    add_task_to_list(&child2);
    mock_sched_current = (&parent);

    /* Invalid options rejected */
    assert_eq(do_wait4(-1, NULL, 0x40, NULL), -EINVAL);

    /* Mark child1 stopped (in parent's pgrp 100), child2 continued (in pgrp 200) */
    child1.state = TASK_STOPPED;
    child1.stop_sig = SIGSTOP;
    child1.wait_stop_pending = true;

    child2.state = TASK_RUNNING;
    child2.wait_cont_pending = true;

    /* pid == 0 matches child1 (same pgrp), WUNTRACED reports once */
    int status = 0;
    int64_t r = do_waitpid(0, &status, WNOHANG | WUNTRACED);
    assert_eq(r, 101);
    assert_true(WIFSTOPPED(status));
    assert_eq(WSTOPSIG(status), SIGSTOP);
    assert_eq(child1.wait_stop_pending, false);
    assert_eq(mock_free_reaped_calls, 0);

    /* Second WNOHANG returns 0 (already consumed) */
    assert_eq(do_waitpid(0, &status, WNOHANG | WUNTRACED), 0);

    /* pid < -1 matches child2 (pgrp 200), WCONTINUED reports 0xffff */
    status = 0;
    r = do_waitpid(-200, &status, WNOHANG | WCONTINUED);
    assert_eq(r, 102);
    assert_true(WIFCONTINUED(status));
    assert_eq(child2.wait_cont_pending, false);
    assert_eq(mock_free_reaped_calls, 0);

    /* Non-zombie -EFAULT does NOT free or unlink child */
    child1.wait_stop_pending = true;
    mock_copy_to_user_fail = 1;
    r = do_waitpid(101, &status, WNOHANG | WUNTRACED);
    mock_copy_to_user_fail = 0;
    assert_eq(r, -EFAULT);
    assert_eq(mock_free_reaped_calls, 0);
    assert_true(child1.list.next != NULL);

    /* SA_NOCLDSTOP suppresses SIGCHLD on stop notification */
    parent.signal = 0;
    parent.sighand[SIGCHLD].sa_flags = SA_NOCLDSTOP;
    mock_sched_current = (&child1);
    g_stop_victim = &child1;
    mock_switch_hook = wake_victim_on_schedule;
    sched_do_stop(SIGSTOP, child1.cont_seq);
    assert_eq((parent.signal & (1ULL << (SIGCHLD - 1))), 0ULL);

    /* compat_sys_wait4 option translation: Linux WUNTRACED(2) -> OS01(4) */
    syscall_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.args[2] = 1ULL | 2ULL | 8ULL; /* WNOHANG | Linux WUNTRACED | WCONTINUED */
    assert_eq(compat_sys_wait4(&ctx), 0);
    assert_eq(mock_last_dispatch_nr, (uint64_t)SYS_wait4);
    assert_eq(mock_last_dispatch_opts, (uint64_t)(WNOHANG | WUNTRACED | WCONTINUED));

    memset(&ctx, 0, sizeof(ctx));
    ctx.args[2] = 4ULL; /* unknown Linux bit */
    assert_eq(compat_sys_wait4(&ctx), -EINVAL);
}

/* ── 4. Orphaned process group detection & SIGHUP+SIGCONT ───── */
static void test_orphan_pgrp_reparent(void)
{
    reset_env();

    task_t init_t, mid_parent, stopped_child;
    init_test_task(&init_t, 1, 1, 1, NULL);
    init_test_task(&mid_parent, 50, 50, 50, &init_t);
    init_test_task(&stopped_child, 51, 51, 50, &mid_parent);
    stopped_child.state = TASK_STOPPED;
    add_task_to_list(&init_t);
    add_task_to_list(&mid_parent);
    add_task_to_list(&stopped_child);
    user_init_task = &init_t;

    /* Before mid_parent exits: pgrp 51 has parent in same session (50) with pgrp 50 != 51 */
    {
        uint64_t f = spin_lock_irqsave(&task_list_lock);
        assert_true(!sched_pgrp_is_orphaned_locked(51, 50));
        list_t reap;
        list_init(&reap);
        sched_reparent_children_locked(&mid_parent, &reap);
        assert_true(sched_pgrp_is_orphaned_locked(51, 50));
        spin_unlock_irqrestore(&task_list_lock, f);
    }

    /* Stopped child in newly orphaned pgrp received SIGHUP + SIGCONT and was woken */
    assert_eq(stopped_child.parent, &init_t);
    assert_true((stopped_child.signal & (1ULL << (SIGHUP - 1))) != 0);
    assert_eq(stopped_child.state, TASK_RUNNING);
}

/* ── 5. Orphan-group stop discard (POSIX 2.4.3) ─────────────── */
static void test_orphan_pgrp_stop_discard(void)
{
    reset_env();

    /* Session 50: leader 100 (pgrp 100) with child 101 in the SAME
     * pgrp; the leader's parent lives in session 1.  No member of
     * pgrp 100 has a parent in session 50 outside pgrp 100 — child
     * 101's in-session parent shares its pgrp — so the group is
     * orphaned. */
    task_t outside, leader, child;
    init_test_task(&outside, 1, 1, 1, NULL);
    init_test_task(&leader, 100, 100, 50, &outside);
    init_test_task(&child, 101, 100, 50, &leader);
    add_task_to_list(&outside);
    add_task_to_list(&leader);
    add_task_to_list(&child);
    user_init_task = &outside;

    {
        uint64_t f = spin_lock_irqsave(&task_list_lock);
        assert_true(sched_pgrp_is_orphaned_locked(100, 50));
        spin_unlock_irqrestore(&task_list_lock, f);
    }

    /* SIGTSTP on the orphaned member is discarded, not parked */
    mock_sched_current = &child;
    sched_do_stop(SIGTSTP, child.cont_seq);
    assert_eq(mock_switch_calls, 0);
    assert_eq(child.state, TASK_RUNNING);
    assert_eq(child.stop_sig, 0);
    assert_true((leader.signal & (1ULL << (SIGCHLD - 1))) == 0);

    /* SIGTTIN / SIGTTOU likewise never stop */
    sched_do_stop(SIGTTIN, child.cont_seq);
    assert_eq(child.state, TASK_RUNNING);
    sched_do_stop(SIGTTOU, child.cont_seq);
    assert_eq(child.state, TASK_RUNNING);

    /* SIGSTOP is exempt: it still stops (park + parent SIGCHLD) */
    g_stop_victim = &child;
    mock_switch_hook = wake_victim_on_schedule;
    sched_do_stop(SIGSTOP, child.cont_seq);
    assert_eq(mock_switch_calls, 1);
    assert_eq(child.stop_sig, SIGSTOP);
    assert_true((leader.signal & (1ULL << (SIGCHLD - 1))) != 0);

    /* Moving the child to its own pgrp clears orphanhood — its parent
     * is in-session with a different pgrp — so SIGTSTP now stops it.
     * The switch hook is one-shot (consumed by the stop above), so
     * rearm it for this park. */
    child.pgrp = 101;
    mock_switch_calls = 0;
    leader.signal = 0;
    mock_switch_hook = wake_victim_on_schedule;
    sched_do_stop(SIGTSTP, child.cont_seq);
    assert_eq(mock_switch_calls, 1);
    assert_eq(child.stop_sig, SIGTSTP);
    assert_true((leader.signal & (1ULL << (SIGCHLD - 1))) != 0);

    mock_switch_hook = NULL;
    g_stop_victim = NULL;
}

HOST_CASE(HOSTTEST_SUITE_ID, signal_classification_and_dequeue, NULL, test_signal_classification_and_dequeue, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, stop_cont_and_races, NULL, test_stop_cont_and_races, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, waitpid_and_compat, NULL, test_waitpid_and_compat, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, orphan_pgrp_reparent, NULL, test_orphan_pgrp_reparent, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, orphan_pgrp_stop_discard, NULL, test_orphan_pgrp_stop_discard, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
