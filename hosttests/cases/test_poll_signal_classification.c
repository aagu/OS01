/* @os01-test
 * id: test_poll_signal_classification
 * layer: host
 * subsystem: fs
 * timing: strict
 * tier: pr
 * link: poll
 */
/* test_poll_signal_classification.c — the wait-interruption
 * classification used by poll(2)/select(2).
 *
 * The kernel has ONE classification for "may this pending signal abort an
 * interruptible wait": signal_abort_mask() / signal_wait_should_abort()
 * (kernel/sched/signal.c).  The rule:
 *
 *   - a signal blocked by the task never aborts;
 *   - SIG_IGN never aborts;
 *   - a SIG_DFL signal whose default action is ignored (SIGCHLD, SIGURG,
 *     SIGWINCH, ...) never aborts;
 *   - PID 1 never aborts on a SIG_DFL signal;
 *   - everything else (handler installed, or default-terminating) aborts.
 *
 * poll(2) used to classify on its own — "any pending bit outside the
 * blocked mask" — so a pending SIGCHLD (a child exited) turned a healthy
 * poll into -EINTR.  This case drives the REAL production poll code
 * (kernel/fs/poll.c) and the REAL classification code (kernel/sched/
 * signal.c), both linked as production objects by hosttests/mk/fs.mk.
 *
 * RED discriminators (all fail against the old raw-mask poll):
 *   - a pending default-ignored SIGCHLD must NOT abort the wait;
 *   - a pending SIG_IGN signal must NOT abort the wait;
 *   - a blocked pending signal must NOT abort the wait;
 *   - PID 1 must not abort on a default-terminating signal.
 */

#include <test_framework.h>
#include <errno.h>
#include <fcntl.h>
#include <fs/file.h>
#include <fs/poll.h>
#include <time/clocksource.h>
#include <time/clocksource.h>
#include <list.h>
#include <stdint.h>
#include <stddef.h>
#include <limits.h>
#include <string.h>

/* ---------- Process-local task + files ---------- */

static task_t  test_task;
static files_t test_files;
task_t *poll_test_current = &test_task;

/* jiffies referenced by inline clocksource_read_ns() in
 * <arch/x86_64/clocksource.h> (host default: clocksource_active=false
 * => returns jiffies * 10ms). */
uint64_t volatile jiffies = 0;

/* ---------- kmalloc / kfree ---------- */

void *kmalloc(size_t size)
{
    void *p = malloc(size ? size : 1);
    return p;
}

size_t kfree(void *ptr)
{
    if (ptr) free(ptr);
    return 0;
}

/* ---------- Real-semantics wait_queue_* ---------- */

void wait_queue_init(wait_queue_t *wq)
{
    list_init(&wq->head);
    spin_init(&wq->lock);
}

void task_wake(task_t *t)
{
    t->state = TASK_RUNNING;
}

void wait_queue_wake_one(wait_queue_t *wq)
{
    uint64_t flags = spin_lock_irqsave(&wq->lock);
    if (!list_is_empty(&wq->head)) {
        list_t *node = wq->head.next;
        list_del_init(node);
        task_t *t = container_of(node, task_t, io_wait_node);
        task_wake(t);
    }
    spin_unlock_irqrestore(&wq->lock, flags);
}

void wait_queue_wake_all(wait_queue_t *wq)
{
    uint64_t flags = spin_lock_irqsave(&wq->lock);
    while (!list_is_empty(&wq->head)) {
        list_t *node = wq->head.next;
        list_del_init(node);
        task_t *t = container_of(node, task_t, io_wait_node);
        task_wake(t);
    }
    spin_unlock_irqrestore(&wq->lock, flags);
}

void wait_queue_arm(wait_queue_t *wq)
{
    uint64_t flags = spin_lock_irqsave(&wq->lock);
    list_add_to_before(&wq->head, &current->io_wait_node);
    current->state = TASK_INTERRUPTIBLE;
    spin_unlock_irqrestore(&wq->lock, flags);
}

void wait_queue_disarm(void)
{
    if (!list_is_empty(&current->io_wait_node))
        list_del_init(&current->io_wait_node);
    current->state = TASK_RUNNING;
}

void wait_queue_disarm_wq(wait_queue_t *wq)
{
    if (!wq) {
        wait_queue_disarm();
        return;
    }
    uint64_t flags = spin_lock_irqsave(&wq->lock);
    if (!list_is_empty(&current->io_wait_node))
        list_del_init(&current->io_wait_node);
    current->state = TASK_RUNNING;
    spin_unlock_irqrestore(&wq->lock, flags);
}

void wait_queue_sleep(wait_queue_t *wq)
{
    wait_queue_arm(wq);
    schedule();
    wait_queue_disarm();
}

/* ---------- schedule mock ---------- */

static int  schedule_call_count;
static bool schedule_jiffies_bump_enabled;

void schedule(void)
{
    schedule_call_count++;
    if (schedule_jiffies_bump_enabled)
        jiffies += 1;
}

/* ---------- Mock pipe for FD_PIPE fd ---------- */

static pipe_t mock_pipe;
static bool   mock_pipe_inited;

static void mock_pipe_init(void)
{
    if (mock_pipe_inited) return;
    memset(&mock_pipe, 0, sizeof(mock_pipe));
    mock_pipe.buf = malloc(PIPE_SIZE);
    spin_init(&mock_pipe.lock);
    list_init(&mock_pipe.read_poll);
    list_init(&mock_pipe.write_poll);
    mock_pipe.readers = 1;
    mock_pipe.writers = 1;
    mock_pipe_inited = true;
}

static file_t make_pipe_reader_file(void)
{
    file_t f = {
        .type = FD_PIPE,
        .refcount = 1,
        .flags = O_RDONLY | O_NONBLOCK,
        .pipe = &mock_pipe,
    };
    return f;
}

/* ---------- poll_timeout registry introspection ---------- */

extern spinlock_T            poll_timeout_lock;
extern poll_timeout_node_t  *poll_timeout_head;

static bool poll_tmo_head_contains(poll_table_t *pt)
{
    uint64_t flags = spin_lock_irqsave(&poll_timeout_lock);
    bool found = false;
    for (poll_timeout_node_t *n = poll_timeout_head; n; n = n->next) {
        if (n == &pt->tmo) { found = true; break; }
    }
    spin_unlock_irqrestore(&poll_timeout_lock, flags);
    return found;
}

/* ---------- Test runtime fixtures ---------- */

static void dummy_handler(int sig) { (void)sig; }

static void reset_runtime(void)
{
    memset(&test_task, 0, sizeof(test_task));
    memset(&test_files, 0, sizeof(test_files));
    schedule_call_count = 0;
    schedule_jiffies_bump_enabled = false;
    test_task.addr_limit = UINT64_MAX;
    test_task.files = &test_files;
    test_task.state = TASK_RUNNING;
    list_init(&test_task.io_wait_node);
    jiffies = 0;
    mock_pipe_init();
}

static int64_t run_poll_core(struct pollfd *pfds, int nfds,
                             int64_t timeout_val, poll_table_t *pt)
{
    schedule_call_count = 0;
    return do_poll_core(pfds, (uint32_t)nfds, timeout_val, pt);
}

/* Run one poll with a 1 ms timeout.  The schedule mock bumps jiffies, so
 * the deadline expires on the first sleep and the poll returns 0 — i.e.
 * "waited, nothing ready" instead of "-EINTR". */
static int64_t run_poll_with_timeout(struct pollfd *pfds, int nfds,
                                     poll_table_t *pt)
{
    schedule_jiffies_bump_enabled = true;
    int64_t got = run_poll_core(pfds, nfds, 1, pt);
    schedule_jiffies_bump_enabled = false;
    return got;
}

/* ============================================================
 * Classification cases
 * ============================================================ */

TEST_FUNC(test_default_ignored_signal_does_not_abort_the_wait)
{
    /* SIGCHLD's default action is "ignore" — a child exiting must not
     * turn a healthy poll into -EINTR. */
    reset_runtime();

    file_t f = make_pipe_reader_file();
    test_files.fd[0] = &f;
    struct pollfd pfds[1] = {
        { .fd = 0, .events = POLLIN, .revents = 0 },
    };

    current->signal = (int64_t)(1ULL << SIGCHLD);
    current->blocked = 0;

    poll_table_t pt = {0};
    assert_eq(0, poll_table_setup(&pt, 2));

    int64_t got = run_poll_with_timeout(pfds, 1, &pt);
    assert_eq(0, got);
    assert_true(schedule_call_count >= 1);   /* it really waited */
    assert_eq(TASK_RUNNING, current->state);
    assert_true(list_is_empty(&pt.wq.head));
    assert_false(poll_tmo_head_contains(&pt));

    poll_table_destroy(&pt);
}

TEST_FUNC(test_ignored_signal_does_not_abort_the_wait)
{
    /* SIG_IGN is never a wait aborter. */
    reset_runtime();

    file_t f = make_pipe_reader_file();
    test_files.fd[0] = &f;
    struct pollfd pfds[1] = {
        { .fd = 0, .events = POLLIN, .revents = 0 },
    };

    current->sighand[SIGTERM].sa_handler = SIG_IGN;
    current->signal = (int64_t)(1ULL << SIGTERM);
    current->blocked = 0;

    poll_table_t pt = {0};
    assert_eq(0, poll_table_setup(&pt, 2));

    int64_t got = run_poll_with_timeout(pfds, 1, &pt);
    assert_eq(0, got);
    assert_true(schedule_call_count >= 1);
    assert_eq(TASK_RUNNING, current->state);
    assert_false(poll_tmo_head_contains(&pt));

    poll_table_destroy(&pt);
}

TEST_FUNC(test_blocked_signal_does_not_abort_the_wait)
{
    /* A blocked signal is not delivered, so it cannot abort the wait.
     * The blocked mask is indexed by signal NUMBER - 1 (bit N == signal
     * N+1), the pending mask by signal NUMBER. */
    reset_runtime();

    file_t f = make_pipe_reader_file();
    test_files.fd[0] = &f;
    struct pollfd pfds[1] = {
        { .fd = 0, .events = POLLIN, .revents = 0 },
    };

    current->signal = (int64_t)(1ULL << SIGALRM);
    current->blocked = (int64_t)(1ULL << (SIGALRM - 1));

    poll_table_t pt = {0};
    assert_eq(0, poll_table_setup(&pt, 2));

    int64_t got = run_poll_with_timeout(pfds, 1, &pt);
    assert_eq(0, got);
    assert_true(schedule_call_count >= 1);
    assert_eq(TASK_RUNNING, current->state);
    assert_false(poll_tmo_head_contains(&pt));

    poll_table_destroy(&pt);
}

TEST_FUNC(test_pid1_default_signal_does_not_abort_the_wait)
{
    /* PID 1 ignores default-terminating signals. */
    reset_runtime();

    file_t f = make_pipe_reader_file();
    test_files.fd[0] = &f;
    struct pollfd pfds[1] = {
        { .fd = 0, .events = POLLIN, .revents = 0 },
    };

    current->pid = 1;
    current->signal = (int64_t)(1ULL << SIGTERM);
    current->blocked = 0;

    poll_table_t pt = {0};
    assert_eq(0, poll_table_setup(&pt, 2));

    int64_t got = run_poll_with_timeout(pfds, 1, &pt);
    assert_eq(0, got);
    assert_true(schedule_call_count >= 1);
    assert_eq(TASK_RUNNING, current->state);
    assert_false(poll_tmo_head_contains(&pt));

    poll_table_destroy(&pt);
}

TEST_FUNC(test_handler_signal_aborts_the_wait_with_eintr)
{
    /* A signal with a handler installed aborts the wait with -EINTR and
     * without ever sleeping. */
    reset_runtime();

    file_t f = make_pipe_reader_file();
    test_files.fd[0] = &f;
    struct pollfd pfds[1] = {
        { .fd = 0, .events = POLLIN, .revents = 0 },
    };

    current->sighand[SIGALRM].sa_handler = dummy_handler;
    current->signal = (int64_t)(1ULL << SIGALRM);
    current->blocked = 0;

    poll_table_t pt = {0};
    assert_eq(0, poll_table_setup(&pt, 2));

    int64_t got = run_poll_core(pfds, 1, -1 /* infinite */, &pt);
    assert_eq(-(int64_t)EINTR, got);
    assert_eq(0, schedule_call_count);
    assert_eq(TASK_RUNNING, current->state);
    assert_true(list_is_empty(&pt.wq.head));
    assert_false(poll_tmo_head_contains(&pt));

    poll_table_destroy(&pt);
}

TEST_FUNC(test_default_terminating_signal_aborts_the_wait_with_eintr)
{
    /* SIGTERM's default action terminates the process — the wait must be
     * interrupted so the signal can be delivered on the way out. */
    reset_runtime();

    file_t f = make_pipe_reader_file();
    test_files.fd[0] = &f;
    struct pollfd pfds[1] = {
        { .fd = 0, .events = POLLIN, .revents = 0 },
    };

    current->signal = (int64_t)(1ULL << SIGTERM);
    current->blocked = 0;

    poll_table_t pt = {0};
    assert_eq(0, poll_table_setup(&pt, 2));

    int64_t got = run_poll_core(pfds, 1, -1 /* infinite */, &pt);
    assert_eq(-(int64_t)EINTR, got);
    assert_eq(0, schedule_call_count);
    assert_eq(TASK_RUNNING, current->state);
    assert_true(list_is_empty(&pt.wq.head));
    assert_false(poll_tmo_head_contains(&pt));

    poll_table_destroy(&pt);
}

/* ============================================================ */

TEST_LIST_BEGIN
    TEST_ENTRY(test_default_ignored_signal_does_not_abort_the_wait),
    TEST_ENTRY(test_ignored_signal_does_not_abort_the_wait),
    TEST_ENTRY(test_blocked_signal_does_not_abort_the_wait),
    TEST_ENTRY(test_pid1_default_signal_does_not_abort_the_wait),
    TEST_ENTRY(test_handler_signal_aborts_the_wait_with_eintr),
    TEST_ENTRY(test_default_terminating_signal_aborts_the_wait_with_eintr),
TEST_LIST_END

int main(void)
{
    RUN_ALL_TESTS();
    return __test_stats.failed > 0 ? 1 : 0;
}
