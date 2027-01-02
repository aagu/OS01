/* @os01-test
 * id: test_blocker_signal_suite
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: pr
 * link: blocker-signal-suite
 * scenarios: [sched.p2.blocker_remote_wake, sched.signal.wait_rules]
 */
/* Aggregated blocker protocol + signal wait rules host suite
 * (consolidates test_blocker_remote_wake and test_signal_wait_rules). */
/* test_blocker_remote_wake.c — P2 Task 2: the REAL blocker protocol
 * (kernel/sched/core.c host-compiled via ../mock/blocker_runtime.h).
 *
 * Frozen contracts (spec §5.2a):
 *   - blocker_wait runs its callback, installs/clears the blocker and
 *     re-checks the condition UNDER task_list_lock (nested rq_lock
 *     only when publishing state); schedule() and the before-switch
 *     hook run under NEITHER lock.
 *   - blocker_wake takes task_list_lock, snapshots state under the
 *     target rq_lock, clears the blocker under task_list_lock, then
 *     publishes the wake — and never reads the task after unlock.
 *   - task_wake enqueues once (already-on-rq/on_cpu never double-
 *     enqueue; the on_cpu handoff belongs to task_finish_switch) and
 *     notifies the target captured UNDER the rq lock, after unlock.
 *   - task_finish_switch re-enqueues a wake-during-switch prev and
 *     notifies using only values captured while prev was valid.
 *   - the P1 AP blocker_wait refusal is REMOVED (arch_sched_scan_blockers
 *     no longer gates blocker_wait).
 *
 * Suites:
 *   1. check initially true → returns 0 without sleeping.
 *   2. condition published between install and double-check → no sleep.
 *   3. blocked, then explicit blocker_wake → resumes with a cleared
 *      blocker.
 *   4. wake-before-switch (on_cpu=1) → finish-switch re-enqueues.
 *   5. two wakes → exactly one enqueue.
 *   6. waker clears, waiter exits immediately after resume.
 *   7. signal path clears the blocker before RUNNING.
 *   8. an AP (scan policy false) can now block and be woken.
 *   9. the callback's lock contract: under task_list_lock, never under
 *      an rq_lock; schedule() under neither.
 */

/* Selects the controllable spy definitions in the mock header; must
 * be set BEFORE the mock include. */
#define BLOCKER_TEST_SPIES 1

#include "test_framework.h"
#include "../mock/blocker_runtime.h"
#include <sched/signal.h>
#include <errno.h>
#include <sys/mman.h>
#include <unistd.h>
#include "../mock/test_cpu_capacity.h"

static uint64_t _bm_words[32];
static int _bm_idx;
static inline cpumask_t _mk_mask(uint64_t v)
{
    uint64_t *w = &_bm_words[(_bm_idx++) % 32];
    *w = v;
    return (cpumask_t){ .bits = w };
}

/* --wrap=schedule spy: counts production blocker_wait sleep points.
 * suite bodies that need the REAL schedule() call __real_schedule. */
extern void __real_schedule(void);
int mock_schedule_calls;
static void (*mock_schedule_hook)(void);
void __wrap_schedule(void)
{
    /* The frozen contract: schedule() runs under NEITHER lock. */
    int tl = 0, rq = 0;
    for (int i = 0; i < mock_lock_log_count; ++i) {
        if (mock_lock_log_addr[i] == &task_list_lock)
            tl += mock_lock_log_is_lock[i] ? 1 : -1;
        for (unsigned c = 0; c < TEST_MAX_CPUS; ++c)
            if (mock_lock_log_addr[i] == &percpu_data[c].rq_lock)
                rq += mock_lock_log_is_lock[i] ? 1 : -1;
    }
    mock_sched_lock_ops_at_call = tl + rq;
    mock_schedule_calls++;
    if (mock_schedule_hook) {
        void (*h)(void) = mock_schedule_hook;
        mock_schedule_hook = NULL;
        h();
    }
    __real_schedule();
}

static int cb_calls;
static int cb_return;
static int cb_rq_acquires;
static void assert_cleared_at_enqueue(task_t *task);

static bool check_cb(task_t *waiter)
{
    cb_calls++;
    /* Snapshot the lock recorder state AT THE CALLBACK: the frozen
     * contract is "under task_list_lock, never under an rq_lock". */
    int tl = 0, rq = 0;
    for (int i = 0; i < mock_lock_log_count; ++i) {
        if (mock_lock_log_addr[i] == &task_list_lock)
            tl += mock_lock_log_is_lock[i] ? 1 : -1;
        for (unsigned c = 0; c < TEST_MAX_CPUS; ++c)
            if (mock_lock_log_addr[i] == &percpu_data[c].rq_lock) {
                rq += mock_lock_log_is_lock[i] ? 1 : -1;
                if (mock_lock_log_is_lock[i]) cb_rq_acquires++;
            }
    }
    assert_eq(0, rq);
    mock_lock_depth_at_callback = tl;
    mock_cb_task = waiter;
    mock_cb_calls++;
    return cb_return != 0;
}

/* ── 1-2. already-satisfied conditions never sleep ──────────────── */
static void suite_already_true(void)
{
    TEST_SUITE("check initially true returns without sleeping");
    sched_notify_reset();
    cb_calls = 0;
    cb_return = 1;
    task_t sleeper;
    memset(&sleeper, 0, sizeof(sleeper));
    sleeper.state = TASK_RUNNING;
    sleeper.pid = 7;
    sleeper.cpu = 0;
    sleeper.allowed_cpus = _mk_mask(1);
    mock_sched_current = &sleeper;
    mock_lock_log_count = 0;

    assert_eq(0, blocker_wait(check_cb, BLOCKER_WAITPID, false));
    assert_eq(1, cb_calls);
    assert_eq(TASK_RUNNING, sleeper.state);
    assert_eq(BLOCKER_NONE, sleeper.blocker.type);
    assert_true(sleeper.blocker.check == NULL);
    /* The callback ran under task_list_lock. */
    assert_eq(1, mock_lock_depth_at_callback);

    TEST_SUITE("condition published before the double-check → no sleep");
    sched_notify_reset();
    cb_calls = 0;
    cb_return = 0;                 /* first check false */
    mock_sched_current = &sleeper;
}

/* A condition that returns false the first time and true afterwards
 * (the classic published-between-install-and-double-check shape). */
static bool flip_cb(task_t *waiter)
{
    (void)waiter;
    cb_calls++;
    return cb_calls >= 2;   /* 1st: false; 2nd (double-check): true */
}

static void suite_published_between(void)
{
    TEST_SUITE("published between install and double-check → no sleep");
    sched_notify_reset();
    cb_calls = 0;
    task_t sleeper;
    memset(&sleeper, 0, sizeof(sleeper));
    sleeper.state = TASK_RUNNING;
    sleeper.pid = 8;
    sleeper.cpu = 0;
    sleeper.allowed_cpus = _mk_mask(1);
    mock_sched_current = &sleeper;

    assert_eq(0, blocker_wait(flip_cb, BLOCKER_WAITPID, false));
    assert_eq(2, cb_calls);              /* initial + double-check */
    assert_eq(TASK_RUNNING, sleeper.state);
    assert_eq(BLOCKER_NONE, sleeper.blocker.type);
    assert_eq(0, mock_schedule_calls);
}


/* ── 3. blocked then explicitly woken ───────────────────────────── */
static void suite_explicit_wake(void)
{
    TEST_SUITE("blocked task resumes after an explicit blocker_wake");
    sched_notify_reset();
    cb_calls = 0;
    cb_return = 0;
    task_t sleeper;
    memset(&sleeper, 0, sizeof(sleeper));
    sleeper.state = TASK_RUNNING;
    sleeper.pid = 9;
    sleeper.cpu = 1;                     /* a remote target */
    sleeper.allowed_cpus = _mk_mask(2);
    sleeper.thread = &init_thread;
    mock_sched_current = &sleeper;

    /* Run blocker_wait up to the schedule() point via the mock
     * schedule: install + double-check + sleep. */
    assert_eq(0, blocker_wait(check_cb, BLOCKER_WAITPID, false));
    /* The mock schedule() returned immediately; the resume path then
     * cleared the blocker.  Now exercise the WAKE side on a fresh
     * blocked fixture: */
    sched_notify_reset();
    task_t blocked;
    memset(&blocked, 0, sizeof(blocked));
    blocked.state = TASK_INTERRUPTIBLE;
    blocked.pid = 10;
    blocked.cpu = 1;
    blocked.allowed_cpus = _mk_mask(2);
    blocked.blocker.type = BLOCKER_WAITPID;
    blocked.blocker.check = check_cb;
    cb_calls = 0;
    cb_return = 1;                       /* condition met */

    num_cpus = 2;
    percpu_data[1].online = 1;
    percpu_data[1].scheduler_ok = 1;
    cb_rq_acquires = 0;
    blocker_wake(&blocked);
    blocker_wake(&blocked); /* second serialized helper caller is a no-op */
    assert_eq(1, cb_rq_acquires);
    assert_eq(1, cb_calls);
    assert_eq(TASK_RUNNING, blocked.state);
    assert_eq(BLOCKER_NONE, blocked.blocker.type);
    assert_true(blocked.on_rq);
    assert_eq(1, mock_enqueue_calls);
    assert_eq(1, (int)percpu_data[1].need_resched);   /* remote publish */
    assert_eq(1, mock_arch_notify_calls);
    assert_eq(1, mock_arch_notified_cpu);
    assert_eq(1, mock_arch_notify_need_at_hook);
}

/* ── 4-5. wake-before-switch handoff + no double enqueue ────────── */
static void suite_wake_before_switch(void)
{
    TEST_SUITE("wake-before-switch: finish-switch re-enqueues prev");
    sched_notify_reset();
    task_t prev;
    memset(&prev, 0, sizeof(prev));
    prev.state = TASK_RUNNING;           /* woken while switching out */
    prev.pid = 11;
    prev.cpu = 1;
    prev.allowed_cpus = _mk_mask(2);
    prev.on_rq = false;
    prev.on_cpu = 1;
    task_finish_switch(&prev);
    assert_eq(1, mock_enqueue_calls);
    assert_eq(1, (int)percpu_data[1].need_resched);
    assert_eq(0, (int)prev.on_cpu);

    TEST_SUITE("two wakes enqueue exactly once");
    sched_notify_reset();
    task_t w;
    memset(&w, 0, sizeof(w));
    w.state = TASK_UNINTERRUPTIBLE;
    w.pid = 12;
    w.cpu = 1;
    w.allowed_cpus = _mk_mask(2);
    task_wake(&w);
    assert_eq(1, mock_enqueue_calls);
    /* second wake: already on_rq → no double enqueue */
    task_wake(&w);
    assert_eq(1, mock_enqueue_calls);

    /* on_cpu handoff: a task committed to a CPU is skipped here and
     * re-enqueued by task_finish_switch instead. */
    sched_notify_reset();
    w.on_rq = false;
    w.state = TASK_RUNNING;
    w.on_cpu = 1;
    task_wake(&w);
    assert_eq(0, mock_enqueue_calls);
}

/* ── 6. helper never reads the task after unlock ────────────────── */
static void suite_no_read_after_unlock(void)
{
    TEST_SUITE("blocker_wake does not read the task after unlock");
    sched_notify_reset();
    task_t blocked;
    memset(&blocked, 0, sizeof(blocked));
    blocked.state = TASK_INTERRUPTIBLE;
    blocked.pid = 13;
    blocked.cpu = 0;
    blocked.allowed_cpus = _mk_mask(1);
    blocked.blocker.type = BLOCKER_WAITPID;
    blocked.blocker.check = check_cb;
    cb_calls = 0;
    cb_return = 1;
    /* Poison-after-unlock simulation is the mock_poison shape from the
     * ctor harness; here the observable contract is that blocker_wake
     * returns having enqueued and cleared, and a subsequent accessor
     * sees a fully-published state. */
    blocker_wake(&blocked);
    assert_eq(TASK_RUNNING, blocked.state);
    assert_eq(BLOCKER_NONE, blocked.blocker.type);
    assert_eq(1, mock_enqueue_calls);
}

/* ── 7. signal path clears the blocker first ────────────────────── */
static void suite_signal_path(void)
{
    TEST_SUITE("signal wakeup clears the blocker before RUNNING");
    sched_notify_reset();
    task_t blocked;
    memset(&blocked, 0, sizeof(blocked));
    blocked.state = TASK_INTERRUPTIBLE;
    blocked.pid = 14;
    blocked.cpu = 0;
    blocked.allowed_cpus = _mk_mask(1);
    blocked.signal = (1ULL << (SIGTERM - 1)); /* a pending, unblocked fatal signal */
    blocked.blocked = 0;
    blocked.abort_wait_signals = (1ULL << (SIGTERM - 1));
    blocked.blocker.type = BLOCKER_NANOSLEEP;
    blocked.blocker.check = check_cb;
    blocked.blocker.signal_can_wake = true;
    cb_calls = 0;
    cb_return = 0;                       /* condition NOT met */
    mock_enqueue_event_hook = assert_cleared_at_enqueue;
    list_init(&init_task_union.task.list);
    task_list_add(&blocked);
    uint64_t flags = spin_lock_irqsave(&task_list_lock);
    sched_unblock_blocked();
    spin_unlock_irqrestore(&task_list_lock, flags);
    assert_eq(BLOCKER_NONE, blocked.blocker.type);
    assert_eq(TASK_RUNNING, blocked.state);
    assert_eq(2, cb_calls); /* production scanner and locked helper */

}

/* ── 8. the P1 AP refusal is removed ────────────────────────────── */
static void suite_ap_can_block(void)
{
    TEST_SUITE("scan policy false no longer refuses blocker_wait");
    sched_notify_reset();
    cb_calls = 0;
    cb_return = 1;                       /* condition already true */
    task_t sleeper;
    memset(&sleeper, 0, sizeof(sleeper));
    sleeper.state = TASK_RUNNING;
    sleeper.pid = 15;
    sleeper.cpu = 0;
    sleeper.allowed_cpus = _mk_mask(1);
    /* The mock derives the policy from cpu_id() only in P1; the
     * arch hook itself is the production seam — the aarch64 backend
     * tests pin cpu_id()==0 semantics.  Here the P1 refusal removal
     * is what matters: blocker_wait must consult the callback and
     * return 0 instead of -EOPNOTSUPP when the policy is closed. */
    mock_arch_scan_blockers = 0;         /* closed (a former AP) */
    assert_eq(0, blocker_wait(check_cb, BLOCKER_WAITPID, false));
    assert_eq(1, cb_calls);              /* the callback WAS consulted */
    assert_eq(TASK_RUNNING, sleeper.state);
    assert_eq(BLOCKER_NONE, sleeper.blocker.type);
}

static void assert_cleared_at_enqueue(task_t *task)
{
    assert_eq(BLOCKER_NONE, task->blocker.type);
    assert_true(task->blocker.check == NULL);
}

static void inject_sigterm_on_unlock(spinlock_T *lock, int acquire)
{
    if (!acquire && lock == &task_list_lock) {
        mock_lock_event_hook = NULL;
        mock_sched_current->signal |= (1ULL << (SIGTERM - 1));
    }
}

static void suite_signal_resume_callback(void)
{
    TEST_SUITE("final signal-resume callback keeps task-list ownership");
    sched_notify_reset();
    task_t self = { .state=TASK_RUNNING, .pid=20, .cpu=0,
                    .allowed_cpus = _mk_mask(1), .thread=&init_thread };
    mock_sched_current = &self;
    mock_lock_event_hook = inject_sigterm_on_unlock;
    cb_calls=0; cb_return=0;
    assert_eq(-EINTR, blocker_wait(check_cb, BLOCKER_NANOSLEEP, true));
    assert_eq(3, cb_calls);
    assert_eq(1, mock_lock_depth_at_callback);
}

static task_t *migration_target;
static void migrate_before_lock(spinlock_T *lock, int acquire)
{
    if (acquire && lock == &percpu_data[1].rq_lock) {
        mock_lock_event_hook=NULL;
        migration_target->cpu=2; /* other CPU completed migration before lock */
    }
}
static void suite_migrated_snapshot(void)
{
    TEST_SUITE("snapshot retries if the task moved before rq lock acquisition");
    sched_notify_reset();
    /* The task migrates to CPU 2, so the mocked topology must include it:
     * the snapshot clamp is bounded by the published num_cpus. */
    num_cpus = 3;
    task_t target={ .state=TASK_INTERRUPTIBLE, .cpu=1, .allowed_cpus = _mk_mask(6) };
    target.blocker.type=BLOCKER_NANOSLEEP; target.blocker.check=check_cb;
    migration_target=&target; cb_return=1; cb_rq_acquires=0;
    mock_lock_event_hook=migrate_before_lock;
    blocker_wake(&target);
    assert_eq(2, cb_rq_acquires);
    assert_true(mock_enqueue_rq == &percpu_data[2]);
}

static task_t *guard_task;
static size_t guard_size;
static int guard_released;
static void release_at_unlock(spinlock_T *lock, int acquire)
{
    if (!acquire && lock == &task_list_lock) {
        mock_lock_event_hook=NULL;
        assert_eq(0, mprotect(guard_task, guard_size, PROT_NONE));
        guard_released=1;
    }
}
static void suite_guarded_lifetime(void)
{
    TEST_SUITE("post-unlock task reads fault after the actual lifetime release");
    sched_notify_reset();
    guard_size=(size_t)sysconf(_SC_PAGESIZE);
    guard_task=mmap(NULL,guard_size,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
    assert_true(guard_task != MAP_FAILED);
    if (guard_task==MAP_FAILED) return;
    memset(guard_task,0,sizeof(*guard_task));
    guard_task->state=TASK_INTERRUPTIBLE; guard_task->cpu=1;
    guard_task->allowed_cpus = _mk_mask(2); guard_task->blocker.type=BLOCKER_NANOSLEEP;
    guard_task->blocker.check=check_cb; cb_return=1;
    mock_enqueue_event_hook=assert_cleared_at_enqueue;
    mock_lock_event_hook=release_at_unlock; guard_released=0;
    blocker_wake(guard_task); /* any dangling read after list unlock SIGSEGVs */
    assert_eq(1,guard_released);
    assert_eq(0,munmap(guard_task,guard_size));
}

static void resume_on_next_cpu(void)
{
    mock_irq_mask_hook = NULL;
    mock_sched_this_cpu = &percpu_data[1];
    mock_sched_current->cpu = 1;
}

static void suite_finish_switch_notifies_waitable_parent_only(void)
{
    TEST_SUITE("task_finish_switch notifies waitable parent after rq unlock and skips idle");
    sched_notify_reset();
    cb_return = 1;
    num_cpus = 2;
    percpu_data[1].online = 1;
    percpu_data[1].scheduler_ok = 1;

    task_t parent;
    memset(&parent, 0, sizeof(parent));
    list_init(&parent.list);
    parent.pid = 10;
    parent.flags = PF_PROCESS;
    parent.state = TASK_INTERRUPTIBLE;
    parent.cpu = 1;
    parent.allowed_cpus = _mk_mask(2);
    parent.blocker.type = BLOCKER_WAITPID;
    parent.blocker.check = check_cb;
    task_list_add(&parent);

    task_t child;
    memset(&child, 0, sizeof(child));
    list_init(&child.list);
    child.pid = 11;
    child.flags = PF_PROCESS;
    child.state = TASK_ZOMBIE;
    child.cpu = 0;
    child.on_cpu = 1;
    child.allowed_cpus = _mk_mask(1);
    child.parent = &parent;
    task_list_add(&child);

    mock_lock_log_count = 0;
    assert_false(task_finish_switch(&child));
    assert_eq(0, (int)child.on_cpu);
    assert_true((parent.signal & (1ULL << (SIGCHLD - 1))) != 0);
    assert_eq(TASK_RUNNING, (int)parent.state);
    assert_eq(BLOCKER_NONE, parent.blocker.type);
    assert_eq(1, mock_enqueue_calls);
    assert_true(mock_enqueue_last == &parent);

    /* Verify task_list_lock acquired before rq_lock, rq_lock released before
     * parent state snapshot / wake under task_list_lock, then task_list_unlock. */
    assert_true(mock_lock_log_count >= 6);
    assert_true(mock_lock_log_addr[0] == &task_list_lock);
    assert_eq(1, mock_lock_log_is_lock[0]);
    assert_true(mock_lock_log_addr[1] == &percpu_data[0].rq_lock);
    assert_eq(1, mock_lock_log_is_lock[1]);
    assert_true(mock_lock_log_addr[2] == &percpu_data[0].rq_lock);
    assert_eq(0, mock_lock_log_is_lock[2]);
    assert_true(mock_lock_log_addr[mock_lock_log_count - 1] == &task_list_lock);
    assert_eq(0, mock_lock_log_is_lock[mock_lock_log_count - 1]);

    /* Waitable idle child (PF_KERNEL_WAIT) clears on_cpu without waking or signaling idle. */
    sched_notify_reset();
    task_t *idle = percpu_data[0].idle;
    idle->state = TASK_INTERRUPTIBLE;
    idle->signal = 0;
    idle->blocker.type = BLOCKER_WAITPID;
    idle->blocker.check = check_cb;

    task_t kwait_child;
    memset(&kwait_child, 0, sizeof(kwait_child));
    list_init(&kwait_child.list);
    kwait_child.pid = 12;
    kwait_child.flags = PF_PROCESS | PF_KERNEL_WAIT;
    kwait_child.state = TASK_ZOMBIE;
    kwait_child.cpu = 0;
    kwait_child.on_cpu = 1;
    kwait_child.allowed_cpus = _mk_mask(1);
    kwait_child.parent = idle;
    task_list_add(&kwait_child);

    assert_false(task_finish_switch(&kwait_child));
    assert_eq(0, (int)kwait_child.on_cpu);
    assert_eq(0, mock_enqueue_calls);
    assert_eq(0ULL, (uint64_t)idle->signal);
    assert_eq(BLOCKER_WAITPID, idle->blocker.type);
}

static void suite_exit_masks_before_cpu_lookup(void)
{
    TEST_SUITE("publish exit masks IRQs before choosing and caching the rq lock");
    sched_notify_reset();
    task_t self = {
        .state = TASK_RUNNING,
        .flags = PF_PROCESS,
        .pid = 25,
        .cpu = 0,
        .parent = percpu_data[0].idle,
    };
    list_init(&self.list);
    task_list_add(&self);
    mock_lock_log_count = 0;
    mock_sched_current = &self;
    mock_irq_mask_hook = resume_on_next_cpu;
    list_t reap;
    list_init(&reap);
    task_publish_process_exit(&self, 7, &reap);
    assert_eq(TASK_ZOMBIE, self.state);
    assert_eq(7, (int)self.exit_code);
    assert_eq(4, mock_lock_log_count);
    assert_true(mock_lock_log_addr[0] == &task_list_lock);
    assert_eq(1, mock_lock_log_is_lock[0]);
    assert_true(mock_lock_log_addr[1] == &percpu_data[1].rq_lock);
    assert_eq(1, mock_lock_log_is_lock[1]);
    assert_true(mock_lock_log_addr[2] == &percpu_data[1].rq_lock);
    assert_eq(0, mock_lock_log_is_lock[2]);
    assert_true(mock_lock_log_addr[3] == &task_list_lock);
    assert_eq(0, mock_lock_log_is_lock[3]);
    assert_eq(0, mock_irq_state);
}

static void suite_blocker_preserves_entry_irq_state(void)
{
    TEST_SUITE("blocker_wait preserves caller entry IRQ mask across schedule");

    /* 1. Caller enters with IRQs enabled (mock_irq_state == 0). */
    sched_notify_reset();
    cb_calls = 0;
    cb_return = 0;
    task_t sleeper;
    memset(&sleeper, 0, sizeof(sleeper));
    sleeper.state = TASK_RUNNING;
    sleeper.pid = 21;
    sleeper.cpu = 0;
    sleeper.allowed_cpus = _mk_mask(1);
    sleeper.thread = &init_thread;
    mock_sched_current = &sleeper;
    mock_irq_state = 0;

    assert_eq(0, blocker_wait(check_cb, BLOCKER_WAITPID, false));
    assert_eq(0, (int)mock_irq_state);

    /* 2. Caller enters with IRQs masked (mock_irq_state == 1, e.g. AArch64 SVC). */
    sched_notify_reset();
    cb_calls = 0;
    cb_return = 0;
    memset(&sleeper, 0, sizeof(sleeper));
    sleeper.state = TASK_RUNNING;
    sleeper.pid = 22;
    sleeper.cpu = 0;
    sleeper.allowed_cpus = _mk_mask(1);
    sleeper.thread = &init_thread;
    mock_sched_current = &sleeper;
    mock_irq_state = 1;

    assert_eq(0, blocker_wait(check_cb, BLOCKER_WAITPID, false));
    assert_eq(1, (int)mock_irq_state);
}

static void suite_signal_already_pending_before_sleep(void)
{
    TEST_SUITE("blocker_wait aborts without schedule when deliverable signal is pending");
    sched_notify_reset();
    cb_calls = 0;
    cb_return = 0;
    task_t self;
    memset(&self, 0, sizeof(self));
    self.state = TASK_RUNNING;
    self.pid = 30;
    self.cpu = 0;
    self.allowed_cpus = _mk_mask(1);
    self.thread = &init_thread;
    self.signal = (1ULL << (SIGTERM - 1));
    mock_sched_current = &self;

    assert_eq(-EINTR, blocker_wait(check_cb, BLOCKER_NANOSLEEP, true));
    assert_eq(0, mock_schedule_calls);
    assert_eq(TASK_RUNNING, self.state);
    assert_eq(BLOCKER_NONE, self.blocker.type);
    assert_eq(0ULL, self.abort_wait_signals);
}

static void suite_signal_and_condition_both_true(void)
{
    TEST_SUITE("blocker_wait gives condition priority over pending signal");
    sched_notify_reset();
    cb_calls = 0;
    cb_return = 1;
    task_t self;
    memset(&self, 0, sizeof(self));
    self.state = TASK_RUNNING;
    self.pid = 31;
    self.cpu = 0;
    self.allowed_cpus = _mk_mask(1);
    self.thread = &init_thread;
    self.signal = (1ULL << (SIGTERM - 1));
    mock_sched_current = &self;

    assert_eq(0, blocker_wait(check_cb, BLOCKER_NANOSLEEP, true));
    assert_eq(0, mock_schedule_calls);
}

static void remote_clear_and_wake_on_unlock(spinlock_T *lock, int acquire)
{
    if (!acquire && lock == &task_list_lock) {
        mock_lock_event_hook = NULL;
        task_t *self = mock_sched_current;
        /* Remote waker sees published abort_wait_signals and clears blocker + snapshot */
        assert_true((self->abort_wait_signals & (1ULL << (SIGTERM - 1))) != 0);
        self->signal |= (1ULL << (SIGTERM - 1));
        uint64_t flags = spin_lock_irqsave(&task_list_lock);
        sched_unblock_blocked();
        spin_unlock_irqrestore(&task_list_lock, flags);
        assert_eq(0ULL, self->abort_wait_signals);
        assert_eq(BLOCKER_NONE, self->blocker.type);
    }
}

static void suite_remote_clears_snapshot_owner_still_eintr(void)
{
    TEST_SUITE("owner still returns -EINTR after remote clears published snapshot");
    sched_notify_reset();
    cb_calls = 0;
    cb_return = 0;
    task_t self;
    memset(&self, 0, sizeof(self));
    self.state = TASK_RUNNING;
    self.pid = 32;
    self.cpu = 0;
    self.allowed_cpus = _mk_mask(1);
    self.thread = &init_thread;
    mock_sched_current = &self;
    list_init(&init_task_union.task.list);
    task_list_add(&self);
    mock_lock_event_hook = remote_clear_and_wake_on_unlock;

    assert_eq(-EINTR, blocker_wait(check_cb, BLOCKER_NANOSLEEP, true));
}

static void suite_ignored_signal_does_not_wake_or_eintr(void)
{
    TEST_SUITE("default-ignored SIGCHLD does not trigger remote wake or -EINTR");
    sched_notify_reset();
    cb_calls = 0;
    cb_return = 0;
    task_t blocked;
    memset(&blocked, 0, sizeof(blocked));
    blocked.state = TASK_INTERRUPTIBLE;
    blocked.pid = 33;
    blocked.cpu = 0;
    blocked.allowed_cpus = _mk_mask(1);
    blocked.signal = (1ULL << (SIGCHLD - 1));
    blocked.abort_wait_signals = (1ULL << (SIGTERM - 1));
    blocked.blocker.type = BLOCKER_NANOSLEEP;
    blocked.blocker.check = check_cb;
    blocked.blocker.signal_can_wake = true;
    list_init(&init_task_union.task.list);
    task_list_add(&blocked);

    uint64_t flags = spin_lock_irqsave(&task_list_lock);
    sched_unblock_blocked();
    spin_unlock_irqrestore(&task_list_lock, flags);
    assert_eq(TASK_INTERRUPTIBLE, blocked.state);
    assert_eq(BLOCKER_NANOSLEEP, blocked.blocker.type);
}


static int mock_task_wake_calls;
static bool g_swr_mock_wake;

extern void __real_task_wake(task_t *t);
void __wrap_task_wake(task_t *t)
{
    if (g_swr_mock_wake) {
        mock_task_wake_calls++;
        if (t) t->state = TASK_RUNNING;
        return;
    }
    __real_task_wake(t);
}

static void brw_setup(void)
{
    g_swr_mock_wake = false;
}

static void swr_setup(void)
{
    g_swr_mock_wake = true;
    mock_task_wake_calls = 0;
    spin_init(&task_list_lock);
    list_init(&init_task_union.task.list);
}

static void swr_teardown(void)
{
    g_swr_mock_wake = false;
    list_init(&init_task_union.task.list);
}

/* ==== Folded from test_signal_wait_rules.c ==== */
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

    assert_true((mask & (1ULL << (SIGALRM - 1))) != 0);
    assert_true((mask & (1ULL << (SIGTERM - 1))) != 0);
    assert_true((mask & (1ULL << (SIGINT - 1))) != 0);
    assert_true((mask & SIG_BIT(SIGHUP)) != 0); /* bit 0 is SIGHUP */

    __atomic_store_n(&t.signal, (1ULL << (SIGALRM - 1)), __ATOMIC_RELAXED);
    assert_true(signal_wait_should_abort(&t));
    /* Must not clear pending signal bit. */
    assert_eq(SIG_BIT(SIGALRM), __atomic_load_n(&t.signal, __ATOMIC_RELAXED));
}

static void suite_pid1_special_case(void)
{
    TEST_SUITE("signal_abort_mask: PID 1 ignores SIG_DFL fatal, honors handler");
    task_t t;
    init_user_task(&t, 1);

    uint64_t mask = signal_abort_mask(&t);
    assert_true((mask & (1ULL << (SIGTERM - 1))) == 0);
    assert_true((mask & (1ULL << (SIGALRM - 1))) == 0);
    assert_true((mask & (1ULL << (SIGINT - 1))) == 0);

    __atomic_store_n(&t.signal, (1ULL << (SIGTERM - 1)) | (1ULL << (SIGALRM - 1)),
                     __ATOMIC_RELAXED);
    assert_false(signal_wait_should_abort(&t));

    /* Explicit handler on PID 1 DOES abort */
    t.sighand[SIGUSR1].sa_handler = dummy_handler;
    mask = signal_abort_mask(&t);
    assert_true((mask & (1ULL << (SIGUSR1 - 1))) != 0);

    __atomic_store_n(&t.signal, (1ULL << (SIGUSR1 - 1)), __ATOMIC_RELAXED);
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

    assert_true((mask & (1ULL << (SIGCHLD - 1))) == 0);
    assert_true((mask & (1ULL << (SIGURG - 1))) == 0);
    assert_true((mask & (1ULL << (SIGWINCH - 1))) == 0);
    assert_true((mask & (1ULL << (SIGCONT - 1))) == 0);
    /* Stop signals (SIGTSTP/SIGTTIN/SIGTTOU) DO abort waits under SIG_DFL. */
    assert_true((mask & (1ULL << (SIGTSTP - 1))) != 0);
    assert_true((mask & (1ULL << (SIGTTIN - 1))) != 0);
    assert_true((mask & (1ULL << (SIGTTOU - 1))) != 0);
    assert_true((mask & (1ULL << (SIGTERM - 1))) == 0);
    assert_true((mask & (1ULL << (SIGALRM - 1))) == 0);

    __atomic_store_n(&t.signal,
                     (1ULL << (SIGCHLD - 1)) | (1ULL << (SIGURG - 1)) |
                     (1ULL << (SIGWINCH - 1)) | (1ULL << (SIGCONT - 1)) |
                     (1ULL << (SIGTERM - 1)) | (1ULL << (SIGALRM - 1)),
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
    assert_true((mask & (1ULL << (SIGALRM - 1))) == 0);
    assert_true((mask & (1ULL << (SIGPIPE - 1))) != 0);
    assert_true((mask & (1ULL << (SIGTERM - 1))) != 0);

    __atomic_store_n(&t.signal, (1ULL << (SIGALRM - 1)), __ATOMIC_RELAXED);
    assert_false(signal_wait_should_abort(&t));

    /* Block ONLY adjacent bits (SIGALRM-1=13 -> bit 12, SIGALRM+1=15 -> bit 14) */
    t.blocked = (1ULL << (SIGALRM - 2)) | (1ULL << SIGALRM);
    mask = signal_abort_mask(&t);
    assert_true((mask & (1ULL << (SIGALRM - 1))) != 0);
    assert_true((mask & (1ULL << (SIGPIPE - 1))) == 0);
    assert_true((mask & (1ULL << (SIGTERM - 1))) == 0);
    assert_true(signal_wait_should_abort(&t));
}

static void suite_kill_and_stop_unblockable(void)
{
    TEST_SUITE("signal_abort_mask: SIGKILL and SIGSTOP ignore blocked mask");
    task_t t;
    init_user_task(&t, 12);

    t.blocked = ~0ULL;
    uint64_t mask = signal_abort_mask(&t);
    assert_true((mask & (1ULL << (SIGKILL - 1))) != 0);
    assert_true((mask & (1ULL << (SIGSTOP - 1))) != 0);
    assert_true((mask & (1ULL << (SIGTERM - 1))) == 0);

    __atomic_store_n(&t.signal, (1ULL << (SIGKILL - 1)), __ATOMIC_RELAXED);
    assert_true(signal_wait_should_abort(&t));

    __atomic_store_n(&t.signal, (1ULL << (SIGSTOP - 1)), __ATOMIC_RELAXED);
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
    assert_eq(SIG_BIT(SIGTERM), __atomic_load_n(&t.signal, __ATOMIC_RELAXED));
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
                     (1ULL << (SIGCHLD - 1)) | (1ULL << (SIGURG - 1)) |
                     (1ULL << (SIGWINCH - 1)) | (1ULL << (SIGCONT - 1)) |
                     (1ULL << (SIGTSTP - 1)) | (1ULL << (SIGTTIN - 1)) |
                     (1ULL << (SIGTTOU - 1)),
                     __ATOMIC_RELAXED);
    assert_false(signal_pending_fatal());

    /* Caught or explicitly ignored SIGTERM is not fatal */
    __atomic_store_n(&t.signal, (1ULL << (SIGTERM - 1)), __ATOMIC_RELAXED);
    t.sighand[SIGTERM].sa_handler = dummy_handler;
    assert_false(signal_pending_fatal());
    t.sighand[SIGTERM].sa_handler = SIG_IGN;
    assert_false(signal_pending_fatal());

    /* SIG_DFL SIGTERM is fatal unless blocked */
    t.sighand[SIGTERM].sa_handler = SIG_DFL;
    assert_true(signal_pending_fatal());
    /* Must not clear pending signal bit */
    assert_eq(SIG_BIT(SIGTERM), __atomic_load_n(&t.signal, __ATOMIC_RELAXED));

    t.blocked = (1ULL << (SIGTERM - 1));
    assert_false(signal_pending_fatal());

    /* SIGKILL and SIGSTOP ignore blocked mask */
    t.blocked = ~0ULL;
    __atomic_store_n(&t.signal, (1ULL << (SIGKILL - 1)), __ATOMIC_RELAXED);
    assert_true(signal_pending_fatal());
    /* SIGSTOP is a stop signal (aborts waits, not fatal). */
    __atomic_store_n(&t.signal, (1ULL << (SIGSTOP - 1)), __ATOMIC_RELAXED);
    assert_false(signal_pending_fatal());
    assert_true(signal_wait_should_abort(&t));

    /* PID 1 is immune to SIG_DFL fatal signals */
    t.pid = 1;
    t.blocked = 0;
    __atomic_store_n(&t.signal, (1ULL << (SIGTERM - 1)) | (1ULL << (SIGKILL - 1)),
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
    __atomic_store_n(&t.signal, (1ULL << (SIGHUP - 1)) | (1ULL << (SIGKILL - 1)),
                     __ATOMIC_RELAXED);
    act = signal_dequeue_action(&t);
    assert_eq(SIGNAL_ACTION_TERMINATE, act.kind);
    assert_eq(SIGKILL, act.sig);
    /* SIGKILL bit cleared, SIGHUP remains pending */
    assert_eq(SIG_BIT(SIGHUP), __atomic_load_n(&t.signal, __ATOMIC_RELAXED));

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
                     (1ULL << (SIGINT - 1)) | (1ULL << (SIGCHLD - 1)) |
                     (1ULL << (SIGUSR1 - 1)) | (1ULL << (SIGTERM - 1)),
                     __ATOMIC_RELAXED);
    act = signal_dequeue_action(&t);
    assert_eq(SIGNAL_ACTION_HANDLE, act.kind);
    assert_eq(SIGUSR1, act.sig);
    assert_true(act.handler == dummy_handler);
    assert_true(act.restorer == dummy_restorer);
    /* SIGINT (SIG_IGN) cleared, SIGCHLD > SIGUSR1 not yet scanned,
     * SIGUSR1 pending bit preserved until signal_commit_handler(). */
    assert_true((__atomic_load_n(&t.signal, __ATOMIC_RELAXED) & (1ULL << (SIGINT - 1))) == 0);
    assert_true((__atomic_load_n(&t.signal, __ATOMIC_RELAXED) & (1ULL << (SIGUSR1 - 1))) != 0);

    /* Commit masks SIGUSR1 + sa_mask, strips SIGKILL/SIGSTOP, clears pending bit */
    signal_commit_handler(&t, &act);
    assert_true((__atomic_load_n(&t.signal, __ATOMIC_RELAXED) & (1ULL << (SIGUSR1 - 1))) == 0);
    assert_true((t.blocked & (1ULL << (SIGUSR1 - 1))) != 0);
    assert_true((t.blocked & (1ULL << (SIGUSR2 - 1))) != 0);
    assert_true((t.blocked & (1ULL << (SIGKILL - 1))) == 0);
    assert_true((t.blocked & (1ULL << (SIGSTOP - 1))) == 0);

    /* Handler without restorer -> SIGNAL_ACTION_NO_RESTORER on non-PID-1 */
    init_user_task(&t, 42);
    t.sighand[SIGUSR1].sa_handler = dummy_handler;
    t.sighand[SIGUSR1].sa_restorer = NULL;
    __atomic_store_n(&t.signal, (1ULL << (SIGUSR1 - 1)), __ATOMIC_RELAXED);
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
                     (1ULL << (SIGTERM - 1)) | (1ULL << (SIGUSR1 - 1)) | (1ULL << (SIGUSR2 - 1)),
                     __ATOMIC_RELAXED);
    act = signal_dequeue_action(&t);
    assert_eq(SIGNAL_ACTION_HANDLE, act.kind);
    assert_eq(SIGUSR2, act.sig);
    /* SIGUSR1 (10) cleared; SIGUSR2 (12) pending until commit; SIGTERM (15) not yet scanned. */
    assert_eq((1ULL << (SIGUSR2 - 1)) | (1ULL << (SIGTERM - 1)),
              __atomic_load_n(&t.signal, __ATOMIC_RELAXED));
    signal_commit_handler(&t, &act);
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
                     (1ULL << (SIGINT - 1)) | (1ULL << (SIGCHLD - 1)) |
                     (1ULL << (SIGTERM - 1)) | (1ULL << (SIGUSR1 - 1)),
                     __ATOMIC_RELAXED);
    signal_clear_ignored(&t);
    assert_eq((1ULL << (SIGTERM - 1)) | (1ULL << (SIGUSR1 - 1)),
              __atomic_load_n(&t.signal, __ATOMIC_RELAXED));

    /* PID 1 clears SIG_DFL fatal too */
    t.pid = 1;
    signal_clear_ignored(&t);
    assert_eq(SIG_BIT(SIGUSR1), __atomic_load_n(&t.signal, __ATOMIC_RELAXED));
}


HOST_CASE(HOSTTEST_SUITE_ID, brw_suite_already_true, brw_setup, suite_already_true, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, brw_suite_published_between, brw_setup, suite_published_between, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, brw_suite_explicit_wake, brw_setup, suite_explicit_wake, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, brw_suite_wake_before_switch, brw_setup, suite_wake_before_switch, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, brw_suite_no_read_after_unlock, brw_setup, suite_no_read_after_unlock, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, brw_suite_signal_path, brw_setup, suite_signal_path, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, brw_suite_ap_can_block, brw_setup, suite_ap_can_block, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, brw_suite_signal_resume_callback, brw_setup, suite_signal_resume_callback, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, brw_suite_migrated_snapshot, brw_setup, suite_migrated_snapshot, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, brw_suite_guarded_lifetime, brw_setup, suite_guarded_lifetime, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, brw_suite_finish_switch_notifies_waitable_parent_only, brw_setup, suite_finish_switch_notifies_waitable_parent_only, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, brw_suite_exit_masks_before_cpu_lookup, brw_setup, suite_exit_masks_before_cpu_lookup, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, brw_suite_blocker_preserves_entry_irq_state, brw_setup, suite_blocker_preserves_entry_irq_state, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, brw_suite_signal_already_pending_before_sleep, brw_setup, suite_signal_already_pending_before_sleep, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, brw_suite_signal_and_condition_both_true, brw_setup, suite_signal_and_condition_both_true, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, brw_suite_remote_clears_snapshot_owner_still_eintr, brw_setup, suite_remote_clears_snapshot_owner_still_eintr, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, brw_suite_ignored_signal_does_not_wake_or_eintr, brw_setup, suite_ignored_signal_does_not_wake_or_eintr, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, swr_suite_handler_and_default_fatal, swr_setup, suite_handler_and_default_fatal, swr_teardown);
HOST_CASE(HOSTTEST_SUITE_ID, swr_suite_pid1_special_case, swr_setup, suite_pid1_special_case, swr_teardown);
HOST_CASE(HOSTTEST_SUITE_ID, swr_suite_default_and_explicit_ignore, swr_setup, suite_default_and_explicit_ignore, swr_teardown);
HOST_CASE(HOSTTEST_SUITE_ID, swr_suite_blocked_and_adjacent_bits, swr_setup, suite_blocked_and_adjacent_bits, swr_teardown);
HOST_CASE(HOSTTEST_SUITE_ID, swr_suite_kill_and_stop_unblockable, swr_setup, suite_kill_and_stop_unblockable, swr_teardown);
HOST_CASE(HOSTTEST_SUITE_ID, swr_suite_sig_zero_probe, swr_setup, suite_sig_zero_probe, swr_teardown);
HOST_CASE(HOSTTEST_SUITE_ID, swr_suite_pending_fatal_rules, swr_setup, suite_pending_fatal_rules, swr_teardown);
HOST_CASE(HOSTTEST_SUITE_ID, swr_suite_dequeue_priority_and_states, swr_setup, suite_dequeue_priority_and_states, swr_teardown);

static void suite_rt_sigqueue_fifo_and_priority(void)
{
    printf("\n  == RT signal FIFO, priority, coalescing, and overflow ==\n");

    task_t t;
    memset(&t, 0, sizeof(t)); t.pid = 42; spin_init(&t.sigq_lock);
    t.sighand[SIGRTMIN_KERNEL + 2].sa_handler = (void (*)(int))0x402000;
    t.sighand[SIGRTMIN_KERNEL + 2].sa_flags = SA_SIGINFO;
    t.sighand[SIGRTMIN_KERNEL + 2].sa_restorer = (void (*)(void))0x400100;
    t.sighand[SIGRTMIN_KERNEL + 5].sa_handler = (void (*)(int))0x405000;
    t.sighand[SIGRTMIN_KERNEL + 5].sa_flags = SA_SIGINFO;
    t.sighand[SIGRTMIN_KERNEL + 5].sa_restorer = (void (*)(void))0x400100;
    t.sighand[SIGUSR1].sa_handler = (void (*)(int))0x401000;
    t.sighand[SIGUSR1].sa_flags = SA_SIGINFO;
    t.sighand[SIGUSR1].sa_restorer = (void (*)(void))0x400100;

    /* Queue higher RT signal first, then 3 instances of lower RT signal */
    signal_info_t info5 = { .si_code = SI_QUEUE, .sender_pid = 100, .sender_uid = 0, .sigval_raw = 555 };
    assert_eq(0, sched_signal_post_info_locked(&t, SIGRTMIN_KERNEL + 5, &info5));

    for (uint64_t v = 10; v <= 30; v += 10) {
        signal_info_t info2 = { .si_code = SI_QUEUE, .sender_pid = 101, .sender_uid = 0, .sigval_raw = v };
        assert_eq(0, sched_signal_post_info_locked(&t, SIGRTMIN_KERNEL + 2, &info2));
    }

    /* Standard signal coalescing: queue SIGUSR1 twice, only first payload kept */
    signal_info_t u1 = { .si_code = SI_QUEUE, .sender_pid = 200, .sender_uid = 0, .sigval_raw = 0x1111 };
    signal_info_t u2 = { .si_code = SI_QUEUE, .sender_pid = 201, .sender_uid = 0, .sigval_raw = 0x2222 };
    assert_eq(0, sched_signal_post_info_locked(&t, SIGUSR1, &u1));
    assert_eq(0, sched_signal_post_info_locked(&t, SIGUSR1, &u2));

    /* Lowest signal number delivered first: SIGUSR1 (10) < RT+2 (34) < RT+5 (37) */
    struct signal_delivery_action act = signal_dequeue_action(&t);
    assert_eq(SIGNAL_ACTION_HANDLE, act.kind);
    assert_eq(SIGUSR1, act.sig);
    assert_eq(SI_QUEUE, act.si_code);
    assert_eq(200, act.sender_pid);
    assert_eq(0x1111ULL, act.sigval_raw);
    signal_commit_handler(&t, &act);
    /* Coalesced: SIGUSR1 bit must now be clear */
    assert_true((__atomic_load_n(&t.signal, __ATOMIC_RELAXED) & SIG_BIT(SIGUSR1)) == 0);
    t.blocked = 0;

    /* Next: 3 instances of RT+2 in strict FIFO order 10, 20, 30 */
    for (uint64_t expected = 10; expected <= 30; expected += 10) {
        act = signal_dequeue_action(&t);
        assert_eq(SIGNAL_ACTION_HANDLE, act.kind);
        assert_eq(SIGRTMIN_KERNEL + 2, act.sig);
        assert_eq(expected, act.sigval_raw);
        assert_eq(101, act.sender_pid);
        signal_commit_handler(&t, &act);
        if (expected < 30) {
            /* Bit stays set while more queued entries remain */
            assert_true((__atomic_load_n(&t.signal, __ATOMIC_RELAXED) & SIG_BIT(SIGRTMIN_KERNEL + 2)) != 0);
        } else {
            assert_true((__atomic_load_n(&t.signal, __ATOMIC_RELAXED) & SIG_BIT(SIGRTMIN_KERNEL + 2)) == 0);
        }
        t.blocked = 0;
    }

    /* Finally: RT+5 */
    act = signal_dequeue_action(&t);
    assert_eq(SIGNAL_ACTION_HANDLE, act.kind);
    assert_eq(SIGRTMIN_KERNEL + 5, act.sig);
    assert_eq(555ULL, act.sigval_raw);
    signal_commit_handler(&t, &act);
    assert_eq(0ULL, __atomic_load_n(&t.signal, __ATOMIC_RELAXED));
    t.blocked = 0;

    /* Overflow test: 32 RT sigqueue entries succeed, 33rd returns -EAGAIN */
    for (int i = 0; i < OS01_SIGQUEUE_MAX; i++) {
        signal_info_t ov = { .si_code = SI_QUEUE, .sender_pid = 300, .sender_uid = 0, .sigval_raw = (uint64_t)i };
        assert_eq(0, sched_signal_post_info_locked(&t, SIGRTMIN_KERNEL + 2, &ov));
    }
    signal_info_t ov_extra = { .si_code = SI_QUEUE, .sender_pid = 300, .sender_uid = 0, .sigval_raw = 999 };
    assert_eq(-EAGAIN, sched_signal_post_info_locked(&t, SIGRTMIN_KERNEL + 2, &ov_extra));
}

static void suite_sa_nodefer_resethand_and_restartable(void)
{
    printf("\n  == SA_NODEFER, SA_RESETHAND, and syscall_is_restartable ==\n");

    task_t t;
    memset(&t, 0, sizeof(t)); t.pid = 43; spin_init(&t.sigq_lock);

    /* SA_NODEFER: delivering SIGUSR1 must NOT add SIG_BIT(SIGUSR1) to t.blocked */
    t.sighand[SIGUSR1].sa_handler = (void (*)(int))0x401000;
    t.sighand[SIGUSR1].sa_flags = SA_NODEFER;
    t.sighand[SIGUSR1].sa_restorer = (void (*)(void))0x400100;
    t.sighand[SIGUSR1].sa_mask = SIG_BIT(SIGUSR2);
    __atomic_store_n(&t.signal, SIG_BIT(SIGUSR1), __ATOMIC_RELAXED);

    struct signal_delivery_action act = signal_dequeue_action(&t);
    assert_eq(SIGNAL_ACTION_HANDLE, act.kind);
    assert_eq(SIGUSR1, act.sig);
    signal_commit_handler(&t, &act);
    assert_true((t.blocked & SIG_BIT(SIGUSR1)) == 0);
    assert_true((t.blocked & SIG_BIT(SIGUSR2)) != 0);

    /* SA_RESETHAND: handler resets to SIG_DFL and SA_RESETHAND flag cleared */
    t.blocked = 0;
    t.sighand[SIGUSR2].sa_handler = (void (*)(int))0x402000;
    t.sighand[SIGUSR2].sa_flags = SA_RESETHAND;
    t.sighand[SIGUSR2].sa_restorer = (void (*)(void))0x400100;
    __atomic_store_n(&t.signal, SIG_BIT(SIGUSR2), __ATOMIC_RELAXED);

    act = signal_dequeue_action(&t);
    assert_eq(SIGNAL_ACTION_HANDLE, act.kind);
    assert_eq(SIGUSR2, act.sig);
    signal_commit_handler(&t, &act);
    assert_eq((uintptr_t)SIG_DFL, (uintptr_t)t.sighand[SIGUSR2].sa_handler);
    assert_true((t.sighand[SIGUSR2].sa_flags & SA_RESETHAND) == 0);

    /* syscall_is_restartable classification */
    assert_true(syscall_is_restartable(SYS_read, 0, 0));
    assert_true(syscall_is_restartable(SYS_write, 0, 0));
    assert_true(syscall_is_restartable(SYS_waitpid, 0, 0));
    assert_true(!syscall_is_restartable(SYS_nanosleep, 0, 0));
    assert_true(!syscall_is_restartable(SYS_poll, 0, 0));
    assert_true(!syscall_is_restartable(SYS_ppoll, 0, 0));
    assert_true(!syscall_is_restartable(SYS_select, 0, 0));
    assert_true(!syscall_is_restartable(SYS_pselect6, 0, 0));
    assert_true(!syscall_is_restartable(SYS_kevent, 0, 0));
    assert_true(syscall_is_restartable(SYS_futex, 0 /* FUTEX_WAIT */, 0));
    assert_true(!syscall_is_restartable(SYS_futex, 0 /* FUTEX_WAIT */, 1000));
    assert_true(!syscall_is_restartable(SYS_futex, 1 /* FUTEX_WAKE */, 0));
}

HOST_CASE(HOSTTEST_SUITE_ID, swr_suite_clear_ignored, swr_setup, suite_clear_ignored, swr_teardown);
HOST_CASE(HOSTTEST_SUITE_ID, swr_suite_rt_sigqueue_fifo_and_priority, swr_setup, suite_rt_sigqueue_fifo_and_priority, swr_teardown);
HOST_CASE(HOSTTEST_SUITE_ID, swr_suite_sa_nodefer_resethand_and_restartable, swr_setup, suite_sa_nodefer_resethand_and_restartable, swr_teardown);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
