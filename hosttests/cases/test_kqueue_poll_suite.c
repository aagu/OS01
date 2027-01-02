/* @os01-test
 * id: test_kqueue_poll_suite
 * layer: host
 * subsystem: fs
 * timing: strict
 * tier: pr
 * link: kqueue
 * scenarios: [fs.kqueue.core, fs.poll.signal_classification]
 */
/*
 * Aggregates:
 *   - test_kqueue.c                      (10 cases, 89 static asserts)
 *   - test_poll_signal_classification.c  ( 6 cases, 33 static asserts)
 */
/* test_kqueue.c — unit tests for BSD kqueue/kevent core (kernel/fs/kqueue.c).
 *
 * Drives the REAL production kqueue.c, poll.c, file.c, and signal.c under
 * poll_test_runtime.h with real wait_queue_* semantics and a controllable
 * monotonic clock (jiffies * 10ms).
 */

#include <test_framework.h>
#include <errno.h>
#include <fcntl.h>
#include <fs/file.h>
#include <fs/poll.h>
#include <fs/kqueue.h>
#include <time/clocksource.h>
#include <list.h>
#include <stdint.h>
#include <stddef.h>
#include <limits.h>
#include <string.h>
#include <stdlib.h>

/* ---------- Process-local task + files ---------- */

static task_t   test_task;
static files_t *test_files_ptr;
task_t *poll_test_current = &test_task;

uint64_t volatile jiffies = 0;
int g_log_level = 0;
void _log_write(int level, const char *fmt, ...) { (void)level; (void)fmt; }

/* ---------- kmalloc / kfree ---------- */

void *kmalloc(size_t size)
{
    return malloc(size ? size : 1);
}

size_t kfree(void *ptr)
{
    if (ptr)
        free(ptr);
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

typedef void (*sched_hook_fn)(void);
static bool g_poll_sig_mode = false;
static int  schedule_call_count = 0;
static bool schedule_jiffies_bump_enabled = false;
static files_t test_files;

static sched_hook_fn schedule_hook = NULL;
static int schedule_calls = 0;
static uint64_t observed_kq_sig_interest = 0;

void schedule(void)
{
    if (g_poll_sig_mode) {
        schedule_call_count++;
        if (schedule_jiffies_bump_enabled)
            jiffies += 1;
        return;
    }
    schedule_calls++;
    observed_kq_sig_interest = __atomic_load_n(&current->kq_sig_interest, __ATOMIC_ACQUIRE);
    if (schedule_hook)
        schedule_hook();
    else
        jiffies += 1;
}

/* ---------- Test fixture helpers ---------- */

static void reset_env(void)
{
    g_poll_sig_mode = false;
    if (test_files_ptr) {
        files_free(test_files_ptr);
        test_files_ptr = NULL;
    }
    memset(&test_task, 0, sizeof(test_task));
    test_task.pid = 42;
    test_task.tgid = 42;
    test_task.state = TASK_RUNNING;
    list_init(&test_task.io_wait_node);
    test_files_ptr = files_alloc();
    test_task.files = test_files_ptr;
    jiffies = 100; /* 1.00s */
    schedule_hook = NULL;
    schedule_calls = 0;
    observed_kq_sig_interest = 0;
}

static int make_pipe_pair(int *rfd_out, int *wfd_out, pipe_t **pipe_out)
{
    pipe_t *p = pipe_alloc();
    if (!p)
        return -1;
    file_t *rf = file_alloc();
    file_t *wf = file_alloc();
    rf->type = FD_PIPE;
    rf->flags = O_RDONLY;
    rf->pipe = p;
    wf->type = FD_PIPE;
    wf->flags = O_WRONLY;
    wf->pipe = p;

    int rfd = fd_alloc(test_files_ptr, rf);
    int wfd = fd_alloc(test_files_ptr, wf);
    if (rfd < 0 || wfd < 0)
        return -1;
    *rfd_out = rfd;
    *wfd_out = wfd;
    if (pipe_out)
        *pipe_out = p;
    return 0;
}

static void pipe_push_byte(pipe_t *p, char b)
{
    uint64_t fl = spin_lock_irqsave(&p->lock);
    p->buf[p->head] = b;
    p->head = (p->head + 1) % PIPE_SIZE;
    spin_unlock_irqrestore(&p->lock, fl);
}

static void pipe_drain_all(pipe_t *p)
{
    uint64_t fl = spin_lock_irqsave(&p->lock);
    p->tail = p->head;
    spin_unlock_irqrestore(&p->lock, fl);
}

static const struct timespec ZERO_TMO = { .tv_sec = 0, .tv_nsec = 0 };

/* ---------- Test cases ---------- */

static void test_create_and_cloexec(void)
{
    reset_env();
    int kq = (int)do_kqueue();
    assert_true(kq >= 0);
    assert_eq(fd_get_flags(test_files_ptr, kq), FD_CLOEXEC);

    file_t *f = files_get_file(test_files_ptr, kq);
    assert_true(f != NULL);
    assert_eq(f->type, FD_KQUEUE);
    assert_true(f->f_ops != NULL);
    assert_eq(f->f_ops->read(f, NULL, 0), -EINVAL);
    assert_eq(f->f_ops->write(f, NULL, 0), -EINVAL);
    assert_eq(f->f_ops->ioctl(f, 0, NULL), -ENOTTY);
    assert_eq(f->f_ops->poll(f, POLLIN, NULL), POLLNVAL);
    files_put_file(f);

    fd_close(test_files_ptr, kq);
    assert_eq(__atomic_load_n(&test_files_ptr->kqueue_count, __ATOMIC_ACQUIRE), 0u);
}

static void test_fd_read_write_eof_and_delete(void)
{
    reset_env();
    int kq = (int)do_kqueue();
    assert_true(kq >= 0);

    int rfd = -1, wfd = -1;
    pipe_t *p = NULL;
    assert_eq(make_pipe_pair(&rfd, &wfd, &p), 0);

    struct kevent ch[2], out[4];
    EV_SET(&ch[0], (uintptr_t)rfd, EVFILT_READ, EV_ADD, 0, 0, (void *)0x1111);
    EV_SET(&ch[1], (uintptr_t)wfd, EVFILT_WRITE, EV_ADD, 0, 0, (void *)0x2222);

    /* Pipe empty: only wfd is ready. */
    int64_t n = do_kevent_core(kq, ch, 2, out, 4, &ZERO_TMO);
    assert_eq(n, 1);
    assert_eq(out[0].ident, (uintptr_t)wfd);
    assert_eq(out[0].filter, EVFILT_WRITE);
    assert_eq(out[0].udata, (void *)0x2222);

    /* Push byte: both rfd and wfd ready. */
    pipe_push_byte(p, 'x');
    n = do_kevent_core(kq, NULL, 0, out, 4, &ZERO_TMO);
    assert_eq(n, 2);

    /* Delete wfd subscription, drain pipe, close writer -> rfd gets EV_EOF. */
    EV_SET(&ch[0], (uintptr_t)wfd, EVFILT_WRITE, EV_DELETE, 0, 0, NULL);
    assert_eq(do_kevent_core(kq, ch, 1, NULL, 0, &ZERO_TMO), 0);

    pipe_drain_all(p);
    fd_close(test_files_ptr, wfd);

    n = do_kevent_core(kq, NULL, 0, out, 4, &ZERO_TMO);
    assert_eq(n, 1);
    assert_eq(out[0].ident, (uintptr_t)rfd);
    assert_eq(out[0].filter, EVFILT_READ);
    assert_true((out[0].flags & EV_EOF) != 0);

    fd_close(test_files_ptr, rfd);
    fd_close(test_files_ptr, kq);
}

static void test_ev_clear_edge_reset(void)
{
    reset_env();
    int kq = (int)do_kqueue();
    int rfd = -1, wfd = -1;
    pipe_t *p = NULL;
    assert_eq(make_pipe_pair(&rfd, &wfd, &p), 0);

    struct kevent ch, out;
    EV_SET(&ch, (uintptr_t)rfd, EVFILT_READ, EV_ADD | EV_CLEAR, 0, 0, NULL);
    assert_eq(do_kevent_core(kq, &ch, 1, NULL, 0, &ZERO_TMO), 0);

    /* Rising edge #1 */
    pipe_push_byte(p, 'a');
    assert_eq(do_kevent_core(kq, NULL, 0, &out, 1, &ZERO_TMO), 1);

    /* Still ready -> EV_CLEAR suppresses repeat delivery */
    assert_eq(do_kevent_core(kq, NULL, 0, &out, 1, &ZERO_TMO), 0);

    /* Drain -> non-blocking scan observes !ready and writes back last_ready=false */
    pipe_drain_all(p);
    assert_eq(do_kevent_core(kq, NULL, 0, &out, 1, &ZERO_TMO), 0);

    /* Rising edge #2 -> must fire again */
    pipe_push_byte(p, 'b');
    assert_eq(do_kevent_core(kq, NULL, 0, &out, 1, &ZERO_TMO), 1);

    fd_close(test_files_ptr, rfd);
    fd_close(test_files_ptr, wfd);
    fd_close(test_files_ptr, kq);
}

static void test_fd_close_reuse_no_pollution(void)
{
    reset_env();
    int kq = (int)do_kqueue();
    int rfd1 = -1, wfd1 = -1;
    pipe_t *p1 = NULL;
    assert_eq(make_pipe_pair(&rfd1, &wfd1, &p1), 0);

    struct kevent ch, out;
    EV_SET(&ch, (uintptr_t)rfd1, EVFILT_READ, EV_ADD, 0, 0, NULL);
    assert_eq(do_kevent_core(kq, &ch, 1, NULL, 0, &ZERO_TMO), 0);

    /* Close rfd1 -> kqueue_notify_fd_close must purge the knote. */
    fd_close(test_files_ptr, rfd1);

    /* Allocate new pipe whose read end reuses the exact same fd number. */
    int rfd2 = -1, wfd2 = -1;
    pipe_t *p2 = NULL;
    assert_eq(make_pipe_pair(&rfd2, &wfd2, &p2), 0);
    assert_eq(rfd2, rfd1);

    /* Make new pipe ready -> kqueue must NOT report stale subscription! */
    pipe_push_byte(p2, 'z');
    assert_eq(do_kevent_core(kq, NULL, 0, &out, 1, &ZERO_TMO), 0);

    fd_close(test_files_ptr, wfd1);
    fd_close(test_files_ptr, rfd2);
    fd_close(test_files_ptr, wfd2);
    fd_close(test_files_ptr, kq);
}

static void test_fd_dup2_overwrite_purges_old_knote(void)
{
    reset_env();
    int kq = (int)do_kqueue();
    int rfd1 = -1, wfd1 = -1, rfd2 = -1, wfd2 = -1;
    pipe_t *p1 = NULL, *p2 = NULL;
    assert_eq(make_pipe_pair(&rfd1, &wfd1, &p1), 0);
    assert_eq(make_pipe_pair(&rfd2, &wfd2, &p2), 0);

    struct kevent ch, out;
    EV_SET(&ch, (uintptr_t)rfd1, EVFILT_READ, EV_ADD, 0, 0, NULL);
    assert_eq(do_kevent_core(kq, &ch, 1, NULL, 0, &ZERO_TMO), 0);

    /* Overwrite rfd1 with rfd2 via fd_dup2. */
    assert_eq(fd_dup2(test_files_ptr, rfd2, rfd1), rfd1);

    /* Push data to p2 -> overwritten slot rfd1 must not fire old knote. */
    pipe_push_byte(p2, 'q');
    assert_eq(do_kevent_core(kq, NULL, 0, &out, 1, &ZERO_TMO), 0);

    fd_close(test_files_ptr, rfd1);
    fd_close(test_files_ptr, wfd1);
    fd_close(test_files_ptr, rfd2);
    fd_close(test_files_ptr, wfd2);
    fd_close(test_files_ptr, kq);
}

static void test_files_dup_does_not_inherit_kqueue(void)
{
    reset_env();
    int kq = (int)do_kqueue();
    assert_true(kq >= 0);

    files_t *child_fs = files_dup(test_files_ptr);
    assert_true(child_fs != NULL);
    assert_true(child_fs->fd[kq] == NULL);
    assert_eq(child_fs->kqueue_count, 0u);
    files_free(child_fs);

    fd_close(test_files_ptr, kq);
}

static void test_evfilt_timer(void)
{
    reset_env();
    int kq = (int)do_kqueue();
    struct kevent ch, out;

    /* Invalid negative data -> EINVAL */
    EV_SET(&ch, 1, EVFILT_TIMER, EV_ADD, 0, -5, NULL);
    assert_eq(do_kevent_core(kq, &ch, 1, NULL, 0, &ZERO_TMO), -EINVAL);

    /* Multiple unit bits -> EINVAL */
    EV_SET(&ch, 1, EVFILT_TIMER, EV_ADD, NOTE_SECONDS | NOTE_USECONDS, 1, NULL);
    assert_eq(do_kevent_core(kq, &ch, 1, NULL, 0, &ZERO_TMO), -EINVAL);

    /* Overflow data * scale -> EINVAL */
    EV_SET(&ch, 1, EVFILT_TIMER, EV_ADD, NOTE_SECONDS, INT64_MAX, NULL);
    assert_eq(do_kevent_core(kq, &ch, 1, NULL, 0, &ZERO_TMO), -EINVAL);

    /* Saturation near UINT64_MAX (NOTE_NSECONDS with INT64_MAX) must not fire immediately */
    EV_SET(&ch, 99, EVFILT_TIMER, EV_ADD | EV_ONESHOT, NOTE_NSECONDS, INT64_MAX, NULL);
    assert_eq(do_kevent_core(kq, &ch, 1, &out, 1, &ZERO_TMO), 0);
    EV_SET(&ch, 99, EVFILT_TIMER, EV_DELETE, 0, 0, NULL);
    assert_eq(do_kevent_core(kq, &ch, 1, NULL, 0, &ZERO_TMO), 0);

    /* 30ms EV_ONESHOT timer (jiffies step = 10ms) */
    EV_SET(&ch, 10, EVFILT_TIMER, EV_ADD | EV_ONESHOT, 0, 30, (void *)0xdead);
    assert_eq(do_kevent_core(kq, &ch, 1, &out, 1, &ZERO_TMO), 0);

    jiffies += 2; /* +20ms: not yet */
    assert_eq(do_kevent_core(kq, NULL, 0, &out, 1, &ZERO_TMO), 0);

    jiffies += 1; /* +30ms: fires */
    assert_eq(do_kevent_core(kq, NULL, 0, &out, 1, &ZERO_TMO), 1);
    assert_eq(out.ident, 10u);
    assert_eq(out.filter, EVFILT_TIMER);
    assert_eq(out.data, 1);
    assert_eq(out.udata, (void *)0xdead);

    /* Oneshot auto-deleted -> EV_DELETE reports ENOENT */
    EV_SET(&ch, 10, EVFILT_TIMER, EV_DELETE, 0, 0, NULL);
    assert_eq(do_kevent_core(kq, &ch, 1, NULL, 0, &ZERO_TMO), -ENOENT);

    /* Periodic 20ms timer: advance by 50ms -> expirations >= 2 */
    EV_SET(&ch, 20, EVFILT_TIMER, EV_ADD, 0, 20, NULL);
    assert_eq(do_kevent_core(kq, &ch, 1, NULL, 0, &ZERO_TMO), 0);
    jiffies += 5; /* +50ms */
    assert_eq(do_kevent_core(kq, NULL, 0, &out, 1, &ZERO_TMO), 1);
    assert_eq(out.ident, 20u);
    assert_true(out.data >= 2);

    fd_close(test_files_ptr, kq);
}

static void hook_deliver_sigchld(void)
{
    __atomic_fetch_or(&current->signal, (1ULL << (SIGCHLD - 1)), __ATOMIC_RELEASE);
}

static void test_evfilt_signal_and_eintr(void)
{
    reset_env();
    int kq = (int)do_kqueue();
    struct kevent ch, out;

    /* Reject SIGKILL, SIGSTOP, 0, NSIG */
    EV_SET(&ch, SIGKILL, EVFILT_SIGNAL, EV_ADD, 0, 0, NULL);
    assert_eq(do_kevent_core(kq, &ch, 1, NULL, 0, &ZERO_TMO), -EINVAL);
    EV_SET(&ch, SIGSTOP, EVFILT_SIGNAL, EV_ADD, 0, 0, NULL);
    assert_eq(do_kevent_core(kq, &ch, 1, NULL, 0, &ZERO_TMO), -EINVAL);
    EV_SET(&ch, 0, EVFILT_SIGNAL, EV_ADD, 0, 0, NULL);
    assert_eq(do_kevent_core(kq, &ch, 1, NULL, 0, &ZERO_TMO), -EINVAL);

    /* Block SIGCHLD and subscribe */
    test_task.blocked |= (1ULL << (SIGCHLD - 1));
    EV_SET(&ch, SIGCHLD, EVFILT_SIGNAL, EV_ADD, 0, 0, (void *)0x516);
    assert_eq(do_kevent_core(kq, &ch, 1, NULL, 0, &ZERO_TMO), 0);

    /* Sleep with NULL timeout; schedule hook delivers SIGCHLD and checks kq_sig_interest */
    schedule_hook = hook_deliver_sigchld;
    int64_t n = do_kevent_core(kq, NULL, 0, &out, 1, NULL);
    assert_eq(n, 1);
    assert_eq(out.ident, (uintptr_t)SIGCHLD);
    assert_eq(out.filter, EVFILT_SIGNAL);
    assert_eq(out.data, 1);
    assert_eq(out.udata, (void *)0x516);
    assert_true((observed_kq_sig_interest & (1ULL << (SIGCHLD - 1))) != 0);
    assert_eq(test_task.kq_sig_interest, 0ULL);
    assert_eq((test_task.signal & (1ULL << (SIGCHLD - 1))), 0ULL);

    /* Unmanaged aborting signal (SIGTERM unblocked, default fatal) -> -EINTR */
    schedule_hook = NULL;
    test_task.signal |= (1ULL << (SIGTERM - 1));
    struct timespec tmo = { .tv_sec = 1, .tv_nsec = 0 };
    assert_eq(do_kevent_core(kq, NULL, 0, &out, 1, &tmo), -EINTR);
    test_task.signal = 0;

    fd_close(test_files_ptr, kq);
}

static void test_evfilt_user(void)
{
    reset_env();
    int kq = (int)do_kqueue();
    struct kevent ch, out;

    EV_SET(&ch, 0xCAFE, EVFILT_USER, EV_ADD | EV_CLEAR, 0, 77, (void *)0x7777);
    assert_eq(do_kevent_core(kq, &ch, 1, &out, 1, &ZERO_TMO), 0);

    /* Trigger via flags == 0, NOTE_TRIGGER */
    EV_SET(&ch, 0xCAFE, EVFILT_USER, 0, NOTE_TRIGGER, 0, NULL);
    assert_eq(do_kevent_core(kq, &ch, 1, &out, 1, &ZERO_TMO), 1);
    assert_eq(out.ident, 0xCAFEu);
    assert_eq(out.filter, EVFILT_USER);
    assert_eq(out.data, 77);
    assert_eq(out.udata, (void *)0x7777);

    /* EV_CLEAR consumed trigger -> next poll returns 0 */
    assert_eq(do_kevent_core(kq, NULL, 0, &out, 1, &ZERO_TMO), 0);

    fd_close(test_files_ptr, kq);
}

static void test_errors_receipt_nested_and_capacity(void)
{
    reset_env();
    int kq = (int)do_kqueue();
    int kq2 = (int)do_kqueue();
    struct kevent ch[3], out[3];

    /* Nested FD_KQUEUE -> EOPNOTSUPP */
    EV_SET(&ch[0], (uintptr_t)kq2, EVFILT_READ, EV_ADD, 0, 0, NULL);
    assert_eq(do_kevent_core(kq, &ch[0], 1, NULL, 0, &ZERO_TMO), -EOPNOTSUPP);

    /* EV_ADD | EV_DELETE -> EINVAL via EV_ERROR in eventlist */
    EV_SET(&ch[0], 1, EVFILT_USER, EV_ADD | EV_DELETE, 0, 0, NULL);
    EV_SET(&ch[1], 2, EVFILT_USER, EV_DELETE, 0, 0, NULL);
    EV_SET(&ch[2], 3, EVFILT_USER, EV_ADD | EV_RECEIPT, 0, 0, NULL);
    int64_t n = do_kevent_core(kq, ch, 3, out, 3, &ZERO_TMO);
    assert_eq(n, 3);
    assert_eq(out[0].flags, EV_ERROR);
    assert_eq(out[0].data, EINVAL);
    assert_eq(out[1].flags, EV_ERROR);
    assert_eq(out[1].data, ENOENT);
    assert_eq(out[2].flags, EV_ERROR);
    assert_eq(out[2].data, 0);

    /* Fill up to KQUEUE_MAX_KNOTES (ident 3 already used -> 255 more) */
    for (int i = 0; i < KQUEUE_MAX_KNOTES - 1; i++) {
        EV_SET(&ch[0], (uintptr_t)(1000 + i), EVFILT_USER, EV_ADD, 0, 0, NULL);
        assert_eq(do_kevent_core(kq, &ch[0], 1, NULL, 0, &ZERO_TMO), 0);
    }
    /* 257th -> ENOMEM */
    EV_SET(&ch[0], 99999, EVFILT_USER, EV_ADD, 0, 0, NULL);
    assert_eq(do_kevent_core(kq, &ch[0], 1, NULL, 0, &ZERO_TMO), -ENOMEM);

    fd_close(test_files_ptr, kq2);
    fd_close(test_files_ptr, kq);
}

/* ══ Section 2: poll/select signal classification (6 cases) ══════ */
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
    g_poll_sig_mode = true;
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

    current->signal = (int64_t)(1ULL << (SIGCHLD - 1));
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
    current->signal = (int64_t)(1ULL << (SIGTERM - 1));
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

    current->signal = (int64_t)(1ULL << (SIGALRM - 1));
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
    current->signal = (int64_t)(1ULL << (SIGTERM - 1));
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
    current->signal = (int64_t)(1ULL << (SIGALRM - 1));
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

    current->signal = (int64_t)(1ULL << (SIGTERM - 1));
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


/* ── Section 1 cases: BSD kqueue/kevent (10 cases) ──────────────── */
HOST_CASE(HOSTTEST_SUITE_ID, kqueue_create_and_cloexec, NULL, test_create_and_cloexec, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, kqueue_fd_read_write_eof_and_delete, NULL, test_fd_read_write_eof_and_delete, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, kqueue_ev_clear_edge_reset, NULL, test_ev_clear_edge_reset, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, kqueue_fd_close_reuse_no_pollution, NULL, test_fd_close_reuse_no_pollution, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, kqueue_fd_dup2_overwrite_purges_old_knote, NULL, test_fd_dup2_overwrite_purges_old_knote, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, kqueue_files_dup_does_not_inherit_kqueue, NULL, test_files_dup_does_not_inherit_kqueue, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, kqueue_evfilt_timer, NULL, test_evfilt_timer, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, kqueue_evfilt_signal_and_eintr, NULL, test_evfilt_signal_and_eintr, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, kqueue_evfilt_user, NULL, test_evfilt_user, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, kqueue_errors_receipt_nested_and_capacity, NULL, test_errors_receipt_nested_and_capacity, NULL);

/* ── Section 2 cases: poll signal classification (6 cases) ──────── */
HOST_CASE(HOSTTEST_SUITE_ID, poll_sig_default_ignored_does_not_abort, NULL, test_default_ignored_signal_does_not_abort_the_wait, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, poll_sig_ignored_does_not_abort, NULL, test_ignored_signal_does_not_abort_the_wait, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, poll_sig_blocked_does_not_abort, NULL, test_blocked_signal_does_not_abort_the_wait, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, poll_sig_pid1_default_does_not_abort, NULL, test_pid1_default_signal_does_not_abort_the_wait, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, poll_sig_handler_aborts_with_eintr, NULL, test_handler_signal_aborts_the_wait_with_eintr, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, poll_sig_default_terminating_aborts_with_eintr, NULL, test_default_terminating_signal_aborts_the_wait_with_eintr, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
