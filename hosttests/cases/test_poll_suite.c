/* @os01-test
 * id: test_poll_suite
 * layer: host
 * subsystem: fs
 * timing: strict
 * tier: nightly
 * link: poll-suite
 * framework: none
 * scenarios: [fs.devfs.input_dispatch, fs.poll.capacity, fs.poll.requested, fs.poll.waitqueue_handshake]
 */
/* @os01-test
 * id: test_poll_nofile64
 * layer: host
 * subsystem: fs
 * timing: strict
 * tier: nightly
 * binaries: [nofile64/test_poll_nofile64]
 * scenarios: []
 */
/*
 * Aggregated fs poll suite combining four same-config sources into one
 * POLL_PRODUCTION_OBJS-linked binary (TEST-2 consolidation):
 *
 *   - test_poll_requested (16 cases): requested-direction policy, fd
 *     registration/cleanup, allocation bounds, fd_read errno contracts
 *     and select reverse mapping.
 *   - test_poll_waitqueue_handshake (11 cases): the do_poll_core
 *     arm-recheck-schedule handshake, including the two race windows
 *     driven from inside wait_queue_arm.
 *   - test_poll_capacity (13 cases): the per-call capacity contract
 *     (soft-limit admission, two wait entries per descriptor, kmalloc
 *     / user-copy failure injection leaves no residue).
 *   - test_devfs_input_dispatch (7 cases): file-aware devfs read/poll
 *     dispatch (read_file/poll_file bridges, legacy fallback).
 *
 * The four sources used to define CONFLICTING non-static mocks for the
 * same production symbols (kmalloc, kfree, wait_queue_*, task_wake,
 * schedule, vfs_read, ...).  The suite keeps ONE implementation of each
 * mock, parameterized through mode globals selected by the per-group
 * setup functions:
 *
 *   g_kmalloc_mode  KM_PASSTHROUGH (devfs group) / KM_TRACK (requested,
 *                   handshake) / KM_FAIL_INJECT (capacity failure
 *                   injection via g_kmalloc_fail_at)
 *   g_wq_mode       WQ_NOOP (devfs) / WQ_PR_COUNT (requested: wake_all
 *                   only counts, never dequeues) / WQ_REAL (handshake +
 *                   capacity: real dequeue semantics)
 *   g_sched_mode    SCHED_OFF (devfs) / SCHED_PR (requested: counts and
 *                   steps jiffies) / SCHED_WH (handshake: captures entry
 *                   state, optional wake hook and jiffies bump) /
 *                   SCHED_PC (capacity: counts and bumps jiffies)
 *   g_task_wake_sets_running   true for handshake/capacity, false for
 *                              requested/devfs
 *   g_vfs_read_mode VFS_READ_SCRIPTED (requested fd_read script) /
 *                   VFS_READ_COUNT_EIO (devfs: the generic node read
 *                   must never be reached)
 *   g_copy_*_fail   capacity user-copy fault injection (reset to 0 by
 *                   every group's setup)
 *
 * Each group's setup re-points poll_test_current at its own task and
 * resets its own counters, so no state leaks across cases under
 * --shuffle.  The capacity group is built TWICE from this single source:
 * test_poll_suite.elf (OS01_NOFILE_CAPACITY=64) and, via the hand-written
 * POLL64 rules in hosttests/mk/fs.mk, nofile64/test_poll_nofile64.elf
 * (OS01_NOFILE_CAPACITY=64).  Every capacity expectation is derived from
 * CAPACITY, so the same source asserts the same contract in both layouts;
 * the nofile64-specific admission case is compiled in only when
 * CAPACITY >= 64.
 */
#define HOSTTEST_SUITE_ID poll_suite
#include "test_framework.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <list.h>
#include <fs/devfs.h>
#include <fs/file.h>
#include <fs/poll.h>
#include <fs/select.h>
#include <fs/vfs.h>
#include <tty/pty.h>
#include <tty/tty.h>
#include <time/clocksource.h>
#include <lwip/api.h>
#include <lwip/err.h>
#include <block/blockdev.h>
#include <arch/x86_64/uaccess.h>

/* The descriptor capacity of THIS build (64 by default).  poll() is bounded
 * by the task's RLIMIT_NOFILE soft limit, which the host stub reports as
 * the build's capacity. */
#define POLL_CAPACITY  OS01_NOFILE_CAPACITY
#define CAPACITY       OS01_NOFILE_CAPACITY

/* jiffies backs the inactive clocksource fallback
 * (clocksource_read_ns() == jiffies * 10ms). */
uint64_t volatile jiffies = 0;

extern spinlock_T            poll_timeout_lock;
extern poll_timeout_node_t  *poll_timeout_head;

/* ── Shared mock layer: mode globals ──────────────────────────── */

enum kmalloc_mode {
    KM_PASSTHROUGH = 0,     /* devfs group: plain malloc/free        */
    KM_TRACK,               /* requested/handshake: record sizes     */
    KM_FAIL_INJECT,         /* capacity: TRACK + fail at an index    */
};
static enum kmalloc_mode g_kmalloc_mode;
static int g_kmalloc_fail_at = -1;   /* index of the failing call */

#define KMALLOC_TRACK_MAX 16
static size_t g_kmalloc_sizes[KMALLOC_TRACK_MAX];
static void  *g_kmalloc_ptrs[KMALLOC_TRACK_MAX];
static int    g_kmalloc_count;
static void  *g_freed_ptrs[KMALLOC_TRACK_MAX];
static int    g_freed_count;

static int g_copy_from_fail;
static int g_copy_to_fail;

enum wq_mode {
    WQ_NOOP = 0,            /* devfs: wait queues never fire         */
    WQ_PR_COUNT,            /* requested: wake_all counts only       */
    WQ_REAL,                /* handshake/capacity: real dequeue      */
};
static enum wq_mode g_wq_mode;

enum sched_mode {
    SCHED_OFF = 0,          /* devfs: schedule is a no-op            */
    SCHED_PR,               /* requested: count + jiffies step       */
    SCHED_WH,               /* handshake: entry state + hooks        */
    SCHED_PC,               /* capacity: count + jiffies bump        */
};
static enum sched_mode g_sched_mode;

static bool g_task_wake_sets_running;

enum vfs_read_mode {
    VFS_READ_SCRIPTED = 0,  /* requested: fd_read script sequence    */
    VFS_READ_COUNT_EIO,     /* devfs: generic node read must not run */
};
static enum vfs_read_mode g_vfs_read_mode;

/* Process-local task + descriptor table: one per case group.  Each
 * group's setup re-points poll_test_current (the production code reads
 * it through the `current` macro of poll_test_runtime.h). */
static task_t  pr_test_task;
static files_t pr_test_files;
static task_t  wh_test_task;
static files_t wh_test_files;
static task_t  pc_test_task;
static files_t pc_test_files;
static task_t  di_test_task;
static files_t di_test_files;
task_t *poll_test_current = &pr_test_task;

/* ══ Section 1: poll_requested (pr_) ═════════════════════════════
 *
 * hosttests/cases/test_poll_requested.c
 *
 * Real production-path requested poll direction tests.  The group's
 * mock semantics: kmalloc tracks sizes; kfree asserts the fd lock was
 * acquired before freeing (the producer cannot free a live poll_wq
 * entry); wait_queue_wake_all only counts; schedule counts and steps
 * jiffies.
 */

static int pr_poll_wake_count;
static spinlock_T *pr_producer_fd_lock;
static int pr_producer_in_wake;
static int pr_schedule_calls;
static uint64_t pr_schedule_jiffies_step;

// ── fd_read test fixtures (Task 2) ─────────────────────────
// file.c fd_read's FD_VFS/FD_DEV branch calls vfs_read() in a
// loop and copy_to_user_ft_res() per chunk.  The shared vfs_read
// mock runs this scripted sequence in VFS_READ_SCRIPTED mode.
//
// pr_vfs_read_seq[i] is the i-th call's scripted response.  Each
// entry specifies both the return value (negative for errors,
// 0 for EOF, positive for bytes) and the byte count to write
// into the kernel bounce buffer (only meaningful when ret>0).
// The sequence terminates when pr_vfs_read_seq_idx reaches
// pr_vfs_read_seq_len — subsequent calls return -EIO so a runaway
// mock fails the test loudly instead of looping forever.
#define FD_READ_MAX_SEQ 8
struct fd_read_step {
    int64_t ret;
    size_t  written;
};
static struct fd_read_step pr_vfs_read_seq[FD_READ_MAX_SEQ];
static int pr_vfs_read_seq_len;
static int pr_vfs_read_seq_idx;

// copy_to_user_ft_res is provided by the shared fault-injecting mock
// (the simple memcpy stub is sufficient: the fd_read tests don't
// need to inject faults); poll_clocksource_stub.c's weak symbol is
// overridden by the suite's strong one.

static void pr_reset_fd_read_mocks(void)
{
    memset(pr_vfs_read_seq, 0, sizeof(pr_vfs_read_seq));
    pr_vfs_read_seq_len = 0;
    pr_vfs_read_seq_idx = 0;
}

static void pr_push_vfs_read(int64_t ret, size_t written)
{
    if (pr_vfs_read_seq_len >= FD_READ_MAX_SEQ) return;
    pr_vfs_read_seq[pr_vfs_read_seq_len].ret = ret;
    pr_vfs_read_seq[pr_vfs_read_seq_len].written = written;
    pr_vfs_read_seq_len++;
}

static void pr_reset_runtime(void)
{
    poll_test_current = &pr_test_task;
    memset(&pr_test_task, 0, sizeof(pr_test_task));
    memset(&pr_test_files, 0, sizeof(pr_test_files));
    memset(g_kmalloc_sizes, 0, sizeof(g_kmalloc_sizes));
    memset(g_kmalloc_ptrs, 0, sizeof(g_kmalloc_ptrs));
    g_kmalloc_count = 0;
    g_kmalloc_fail_at = -1;
    g_kmalloc_mode = KM_TRACK;
    g_wq_mode = WQ_PR_COUNT;
    g_sched_mode = SCHED_PR;
    g_task_wake_sets_running = false;
    g_vfs_read_mode = VFS_READ_SCRIPTED;
    g_copy_from_fail = 0;
    g_copy_to_fail = 0;
    pr_poll_wake_count = 0;
    pr_producer_fd_lock = NULL;
    pr_producer_in_wake = 0;
    pr_schedule_calls = 0;
    pr_schedule_jiffies_step = 0;
    pr_reset_fd_read_mocks();
    pr_test_task.addr_limit = UINT64_MAX;
    pr_test_task.files = &pr_test_files;
    list_init(&pr_test_task.io_wait_node);
    jiffies = 0;
}

static void pr_init_pipe(pipe_t *pipe, bool full)
{
    memset(pipe, 0, sizeof(*pipe));
    pipe->head = full ? PIPE_SIZE - 1 : 0;
    pipe->tail = 0;
    pipe->readers = 1;
    pipe->writers = 1;
    spin_init(&pipe->lock);
    wait_queue_init(&pipe->read_wait);
    wait_queue_init(&pipe->write_wait);
    list_init(&pipe->read_poll);
    list_init(&pipe->write_poll);
}

static file_t pr_make_blocked_pty_file(pty_t *pty,
                                       pipe_t *master_to_slave,
                                       pipe_t *slave_to_master)
{
    pr_init_pipe(master_to_slave, true);
    pr_init_pipe(slave_to_master, false);
    memset(pty, 0, sizeof(*pty));
    pty->allocated = true;
    pty->master_to_slave = master_to_slave;
    pty->slave_to_master = slave_to_master;

    file_t file = {
        .type = FD_PTY_MASTER,
        .refcount = 1,
        .flags = O_RDWR,
        .pty = pty,
    };
    return file;
}

// ── fd_read tests (Task 2: preserve negative errno when no bytes
// committed).  Each test wires the scripted vfs_read and drives the
// real production fd_read with FD_VFS / FD_DEV.
// OS01_HOST_TEST in file.c neuters the kernel-half ops-pointer
// guard so a host-allocated vfs_ops_t passes the check.
// ─────────────────────────────────────────────────────────────
static int pr_fake_dev_read(struct vfs_node *node, uint64_t offset,
                            uint64_t size, void *buffer)
{
    return vfs_read(node, offset, size, buffer);
}

static void pr_make_vfs_file_with_ops(file_t *out, vfs_node_t **out_node,
                                      vfs_file_ops_t **out_ops)
{
    static vfs_file_ops_t ops;
    static vfs_node_t     node;
    static file_t         f;
    memset(&ops, 0, sizeof(ops));
    memset(&node, 0, sizeof(node));
    memset(&f, 0, sizeof(f));
    ops.read = pr_fake_dev_read;
    node.f_ops = &ops;
    node.type = VFS_CHRDEV;
    f.type = FD_DEV;
    f.flags = O_RDONLY;
    f.node = &node;
    f.offset = 0;
    f.refcount = 1;
    *out_node = &node;
    *out_ops  = &ops;
    *out      = f;
}

static void test_direction_policy(void)
{
    assert_true(poll_requested_read(POLLIN));
    assert_true(poll_requested_read(POLLRDNORM | POLLOUT));
    assert_false(poll_requested_read(POLLOUT));
    assert_true(poll_requested_write(POLLOUT));
    assert_false(poll_requested_write(POLLIN));
}

static void test_requested_registration_policy(void)
{
    pr_reset_runtime();

    file_t regular = {
        .type = FD_VFS,
        .flags = O_RDWR | O_CREAT | O_APPEND,
    };
    assert_eq(POLLIN | POLLRDNORM | POLLOUT | POLLWRNORM,
              fd_poll(&regular, POLLIN | POLLOUT, NULL));

    pipe_t pipe;
    pr_init_pipe(&pipe, false);
    file_t reader = {
        .type = FD_PIPE,
        .flags = O_RDONLY | O_NONBLOCK,
        .pipe = &pipe,
    };
    poll_table_t pt = {0};
    int rc = poll_table_setup(&pt, 2);
    assert_eq(0, rc);
    poll_table_init(&pt);
    uint32_t mask = fd_poll(&reader, POLLIN, &pt);
    assert_eq(0, mask);
    assert_eq(1, pt.nent);
    assert_false(list_is_empty(&pipe.read_poll));
    poll_table_cleanup(&pt);
    assert_eq(0, pt.nent);
    assert_true(list_is_empty(&pipe.read_poll));

    mask = fd_poll(&reader, POLLIN, NULL);
    assert_eq(0, mask);
    assert_true(list_is_empty(&pipe.read_poll));
    poll_table_destroy(&pt);
}

static void test_real_pty_two_direction_registration_wake_and_cleanup(void)
{
    pr_reset_runtime();
    pty_t pty;
    pipe_t master_to_slave;
    pipe_t slave_to_master;
    file_t master = pr_make_blocked_pty_file(&pty, &master_to_slave,
                                             &slave_to_master);
    master.flags |= O_NONBLOCK;

    poll_table_t pt = {0};
    int rc = poll_table_setup(&pt, 2);
    assert_eq(0, rc);
    poll_table_init(&pt);
    uint32_t mask = fd_poll(&master, POLLIN | POLLOUT, &pt);
    assert_eq(0, mask);
    assert_eq(2, pt.nent);
    assert_false(list_is_empty(&slave_to_master.read_poll));
    assert_false(list_is_empty(&master_to_slave.write_poll));

    uint64_t flags = spin_lock_irqsave(&master_to_slave.lock);
    pipe_wake_writers(&master_to_slave);
    spin_unlock_irqrestore(&master_to_slave.lock, flags);
    assert_eq(1, pr_poll_wake_count);
    assert_true(list_is_empty(&master_to_slave.write_poll));
    assert_false(list_is_empty(&slave_to_master.read_poll));

    flags = spin_lock_irqsave(&slave_to_master.lock);
    pipe_wake_readers(&slave_to_master);
    spin_unlock_irqrestore(&slave_to_master.lock, flags);
    assert_eq(2, pr_poll_wake_count);
    assert_true(list_is_empty(&slave_to_master.read_poll));

    poll_table_cleanup(&pt);
    assert_eq(0, pt.nent);
    poll_table_destroy(&pt);

    rc = poll_table_setup(&pt, 2);
    assert_eq(0, rc);
    poll_table_init(&pt);
    master.flags = O_RDWR;
    mask = fd_poll(&master, POLLIN | POLLOUT, &pt);
    assert_eq(0, mask);
    assert_eq(2, pt.nent);
    poll_table_cleanup(&pt);
    assert_true(list_is_empty(&slave_to_master.read_poll));
    assert_true(list_is_empty(&master_to_slave.write_poll));
    poll_table_destroy(&pt);
}

static void test_cleanup_waits_for_detached_entry_wake(void)
{
    pr_reset_runtime();
    poll_table_t pt = {0};
    list_t fd_poll;
    spinlock_T fd_lock;
    list_init(&fd_poll);
    spin_init(&fd_lock);
    assert_eq(0, poll_table_setup(&pt, 1));
    poll_table_init(&pt);
    poll_wait(&pt, &fd_poll, &fd_lock);
    assert_eq(1, pt.nent);
    /* Model the producer after list_del_init, before it finishes using
     * entry->poll_wq. Cleanup must still synchronize on fd_lock. */
    list_del_init(&pt.entries[0].node);
    pr_producer_fd_lock = &fd_lock;
    pr_producer_in_wake = 1;
    poll_table_destroy(&pt);
    assert_false(pr_producer_in_wake);
    pr_producer_fd_lock = NULL;
}

static void test_real_tty_and_default_devfs_paths(void)
{
    pr_reset_runtime();
    tty_t tty;
    memset(&tty, 0, sizeof(tty));
    spin_init(&tty.ring_lock);
    list_init(&tty.read_poll);

    poll_table_t pt = {0};
    int rc = poll_table_setup(&pt, 1);
    assert_eq(0, rc);
    poll_table_init(&pt);
    uint32_t mask = tty_poll(&tty, POLLOUT, &pt);
    assert_eq(POLLOUT | POLLWRNORM, mask);
    assert_eq(0, pt.nent);
    mask = tty_poll(&tty, POLLIN, &pt);
    assert_eq(POLLOUT | POLLWRNORM, mask);
    assert_eq(1, pt.nent);
    assert_false(list_is_empty(&tty.read_poll));
    poll_table_cleanup(&pt);
    assert_true(list_is_empty(&tty.read_poll));
    poll_table_destroy(&pt);

    rc = devfs_register_chrdev("poll-default", NULL, NULL);
    assert_eq(0, rc);
    vfs_node_t *node = NULL;
    assert_eq(0, devfs_lookup_node("poll-default", &node));
    assert_not_null(node);
    file_t device = {
        .type = FD_DEV,
        .flags = O_RDWR | O_NONBLOCK,
        .node = node,
    };
    mask = fd_poll(&device, POLLIN, NULL);
    assert_eq(POLLIN | POLLRDNORM | POLLOUT | POLLWRNORM, mask);
    vfs_node_put(node);
}

static void test_poll_table_allocation_bounds(void)
{
    pr_reset_runtime();
    poll_table_t pt = {0};
    int rc = poll_table_setup(&pt, 0);
    assert_eq(-EINVAL, rc);
    assert_eq(0, g_kmalloc_count);
    if (rc == 0)
        poll_table_destroy(&pt);

    g_kmalloc_count = 0;
    memset(g_kmalloc_sizes, 0, sizeof(g_kmalloc_sizes));
    memset(&pt, 0, sizeof(pt));
    rc = poll_table_setup(&pt, -1);
    assert_eq(-EINVAL, rc);
    assert_eq(0, g_kmalloc_count);
    if (rc == 0)
        poll_table_destroy(&pt);

    /* The wait capacity is NOT capped by a compile-time constant any
     * more: the caller sizes it per call from the soft limit, so the
     * table must accept whatever capacity it is asked for. */
    g_kmalloc_count = 0;
    memset(g_kmalloc_sizes, 0, sizeof(g_kmalloc_sizes));
    memset(&pt, 0, sizeof(pt));
    rc = poll_table_setup(&pt, POLL_WAIT_SLOTS_PER_FD * 64);
    assert_eq(0, rc);
    assert_eq(1, g_kmalloc_count);
    assert_eq((size_t)(POLL_WAIT_SLOTS_PER_FD * 64) * sizeof(poll_wait_entry_t),
              g_kmalloc_sizes[0]);
    poll_table_destroy(&pt);
}

static void test_real_poll_and_select_allocate_two_slots_per_fd(void)
{
    pr_reset_runtime();
    pty_t pty;
    pipe_t master_to_slave;
    pipe_t slave_to_master;
    file_t master = pr_make_blocked_pty_file(&pty, &master_to_slave,
                                             &slave_to_master);

    struct pollfd pfds[POLL_CAPACITY];
    for (int i = 0; i < POLL_CAPACITY; i++) {
        pr_test_files.fd[i] = &master;
        pfds[i].fd = i;
        pfds[i].events = POLLIN | POLLOUT;
        pfds[i].revents = 0;
    }
    int64_t rc = do_poll(pfds, POLL_CAPACITY, 0);
    assert_eq(0, rc);
    /* Two heap buffers per call: the pollfd copy and the wait entries. */
    assert_eq(2, g_kmalloc_count);
    assert_eq((size_t)POLL_CAPACITY * sizeof(struct pollfd),
              g_kmalloc_sizes[0]);
    assert_eq((size_t)(POLL_CAPACITY * POLL_WAIT_SLOTS_PER_FD) *
              sizeof(poll_wait_entry_t),
              g_kmalloc_sizes[1]);
    assert_true(list_is_empty(&slave_to_master.read_poll));
    assert_true(list_is_empty(&master_to_slave.write_poll));

    kernel_fd_set readfds = {0};
    kernel_fd_set writefds = {0};
    kern_fd_set(0, &readfds);
    kern_fd_set(0, &writefds);
    struct timeval tv = {0, 0};
    g_kmalloc_count = 0;
    rc = do_select(1, &readfds, &writefds, NULL, &tv);
    assert_eq(0, rc);
    assert_eq(2, g_kmalloc_count);
    assert_eq(sizeof(struct pollfd), g_kmalloc_sizes[0]);
    assert_eq(2 * sizeof(poll_wait_entry_t), g_kmalloc_sizes[1]);
    assert_true(list_is_empty(&slave_to_master.read_poll));
    assert_true(list_is_empty(&master_to_slave.write_poll));

    kern_fd_set(0, &readfds);
    kern_fd_set(0, &writefds);
    struct timespec ts = {0, 0};
    g_kmalloc_count = 0;
    rc = do_pselect6(1, &readfds, &writefds, NULL, &ts, NULL);
    assert_eq(0, rc);
    assert_eq(2, g_kmalloc_count);
    assert_eq(sizeof(struct pollfd), g_kmalloc_sizes[0]);
    assert_eq(2 * sizeof(poll_wait_entry_t), g_kmalloc_sizes[1]);
    assert_true(list_is_empty(&slave_to_master.read_poll));
    assert_true(list_is_empty(&master_to_slave.write_poll));
}

static void test_fd_read_eagain_propagates_errno(void)
{
    pr_reset_runtime();
    pr_reset_fd_read_mocks();
    file_t f; vfs_node_t *node; vfs_file_ops_t *ops;
    pr_make_vfs_file_with_ops(&f, &node, &ops);
    pr_push_vfs_read(-EAGAIN, 0);

    uint8_t buf[64];
    int64_t rc = fd_read(&f, buf, sizeof(buf));

    // Task 2 contract: when vfs_read returns -EAGAIN with no bytes
    // committed, fd_read must return -EAGAIN, NOT -1.
    assert_eq(-EAGAIN, rc);
    assert_eq(0, f.offset);
    assert_eq(1, pr_vfs_read_seq_idx);
}

static void test_fd_read_einval_propagates_errno(void)
{
    pr_reset_runtime();
    pr_reset_fd_read_mocks();
    file_t f; vfs_node_t *node; vfs_file_ops_t *ops;
    pr_make_vfs_file_with_ops(&f, &node, &ops);
    pr_push_vfs_read(-EINVAL, 0);

    uint8_t buf[64];
    int64_t rc = fd_read(&f, buf, sizeof(buf));

    assert_eq(-EINVAL, rc);
    assert_eq(0, f.offset);
    assert_eq(1, pr_vfs_read_seq_idx);
}

static void test_fd_read_eof_returns_zero(void)
{
    pr_reset_runtime();
    pr_reset_fd_read_mocks();
    file_t f; vfs_node_t *node; vfs_file_ops_t *ops;
    pr_make_vfs_file_with_ops(&f, &node, &ops);
    pr_push_vfs_read(0, 0);  // EOF

    uint8_t buf[64];
    int64_t rc = fd_read(&f, buf, sizeof(buf));

    // EOF must still return 0 (do NOT regress to -1 — busybox tail
    // depends on this distinction).
    assert_eq(0, rc);
    assert_eq(0, f.offset);
    assert_eq(1, pr_vfs_read_seq_idx);
}

static void test_fd_read_success_then_errno_returns_short(void)
{
    // To force fd_read to actually call vfs_read a second time we
    // must satisfy TWO constraints in the production loop:
    //   1. user size > UACCESS_BOUNCE_SIZE (64 KiB) so chunk=64 KiB
    //      and remaining stays > 0 after the first read;
    //   2. first vfs_read returns exactly UACCESS_BOUNCE_SIZE bytes
    //      so the `(uint64_t)n < chunk` short-read break is NOT
    //      taken (the production code treats `n==chunk` as "more
    //      data may follow" — see file.c:697).
    pr_reset_runtime();
    pr_reset_fd_read_mocks();
    file_t f; vfs_node_t *node; vfs_file_ops_t *ops;
    pr_make_vfs_file_with_ops(&f, &node, &ops);
    pr_push_vfs_read(64 * 1024, 64 * 1024);   // first: fill the 64 KiB chunk
    pr_push_vfs_read(-EAGAIN, 0);             // then EAGAIN

    uint8_t *buf = malloc(128 * 1024);
    int64_t rc = fd_read(&f, buf, 128 * 1024);

    // Once any bytes are committed, fd_read returns the short count
    // (existing behaviour) and offset advances accordingly.  This
    // regression-tests that we did NOT change the post-commit path.
    assert_eq(64 * 1024, rc);
    assert_eq(64 * 1024, f.offset);
    assert_eq(2, pr_vfs_read_seq_idx);
    free(buf);
}

static void test_fd_read_success_then_eof_returns_short(void)
{
    pr_reset_runtime();
    pr_reset_fd_read_mocks();
    file_t f; vfs_node_t *node; vfs_file_ops_t *ops;
    pr_make_vfs_file_with_ops(&f, &node, &ops);
    pr_push_vfs_read(64 * 1024, 64 * 1024);   // first: fill the 64 KiB chunk
    pr_push_vfs_read(0, 0);                   // then EOF

    uint8_t *buf = malloc(128 * 1024);
    int64_t rc = fd_read(&f, buf, 128 * 1024);

    assert_eq(64 * 1024, rc);
    assert_eq(64 * 1024, f.offset);
    assert_eq(2, pr_vfs_read_seq_idx);
    free(buf);
}

static void test_fd_read_vfs_path_same_contract(void)
{
    // Same errno-preservation contract for FD_VFS (no DEV-specific
    // difference, but the switch case is shared — guard against
    // accidental divergence).
    pr_reset_runtime();
    pr_reset_fd_read_mocks();
    vfs_file_ops_t ops; vfs_node_t node; file_t f;
    memset(&ops, 0, sizeof(ops));
    memset(&node, 0, sizeof(node));
    memset(&f, 0, sizeof(f));
    ops.read = pr_fake_dev_read;
    node.f_ops = &ops;
    node.type = VFS_FILE;
    f.type = FD_VFS;
    f.flags = O_RDONLY;
    f.node = &node;
    pr_push_vfs_read(-EIO, 0);

    uint8_t buf[64];
    int64_t rc = fd_read(&f, buf, sizeof(buf));
    assert_eq(-EIO, rc);
    assert_eq(0, f.offset);
}


static void test_select_ignores_unmonitored_closed_and_hup_fds(void)
{
    pr_reset_runtime();
    pr_schedule_calls = 0;
    pr_schedule_jiffies_step = 5; /* advance 50ms per schedule() */
    jiffies = 100;

    /* fds 0..2 are closed (NULL); fd 3 is a monitored idle PTY master.
     * Mirrors Dropbear after closing temporary/listening/slave fds. */
    pty_t pty;
    pipe_t master_to_slave, slave_to_master;
    file_t master = pr_make_blocked_pty_file(&pty, &master_to_slave,
                                             &slave_to_master);
    pr_test_files.fd[3] = &master;

    /* fd 1 is an unmonitored open pipe in POLLHUP state (writers == 0). */
    pipe_t hup_pipe;
    memset(&hup_pipe, 0, sizeof(hup_pipe));
    spin_init(&hup_pipe.lock);
    list_init(&hup_pipe.read_poll);
    list_init(&hup_pipe.write_poll);
    hup_pipe.readers = 1;
    hup_pipe.writers = 0;
    file_t hup_file;
    memset(&hup_file, 0, sizeof(hup_file));
    hup_file.refcount = 1;   /* the fd table slot holds a reference */
    hup_file.type = FD_PIPE;
    hup_file.flags = O_RDONLY;
    hup_file.pipe = &hup_pipe;
    pr_test_files.fd[1] = &hup_file;

    kernel_fd_set readfds = {0};
    kern_fd_set(3, &readfds);
    struct timeval tv = {0, 20000}; /* 20ms timeout */

    int64_t rc = do_select(4, &readfds, NULL, NULL, &tv);
    assert_eq(0, rc);
    /* Must actually sleep (not busy-spin on closed fd 0/2 or unmonitored HUP fd 1). */
    assert_eq(1, pr_schedule_calls);
    assert_false(kern_fd_isset(0, &readfds));
    assert_false(kern_fd_isset(1, &readfds));
    assert_false(kern_fd_isset(2, &readfds));
    assert_false(kern_fd_isset(3, &readfds));
    assert_true(list_is_empty(&slave_to_master.read_poll));
    pr_schedule_jiffies_step = 0;
}

static void test_select_monitored_closed_fd_returns_ebadf(void)
{
    pr_reset_runtime();
    pr_schedule_calls = 0;
    pr_schedule_jiffies_step = 0;

    kernel_fd_set readfds = {0};
    kern_fd_set(2, &readfds); /* fd 2 is NULL (closed) */
    struct timeval tv = {0, 10000};

    int64_t rc = do_select(3, &readfds, NULL, NULL, &tv);
    assert_eq(-EBADF, rc);
    assert_eq(0, pr_schedule_calls);
    /* On error, user fd_set must remain unmodified. */
    assert_true(kern_fd_isset(2, &readfds));
}

static void test_select_reverse_mapping_respects_requested_sets(void)
{
    pr_reset_runtime();
    pr_schedule_calls = 0;
    pr_schedule_jiffies_step = 0;

    /* Pipe with readers == 0 and full buffer reports POLLOUT | POLLERR. */
    pipe_t p;
    memset(&p, 0, sizeof(p));
    spin_init(&p.lock);
    list_init(&p.read_poll);
    list_init(&p.write_poll);
    p.readers = 0;
    p.writers = 1;
    p.head = PIPE_SIZE - 1;
    p.tail = 0;
    file_t f;
    memset(&f, 0, sizeof(f));
    f.refcount = 1;   /* the fd table slot holds a reference */
    f.type = FD_PIPE;
    f.flags = O_WRONLY;
    f.pipe = &p;
    pr_test_files.fd[0] = &f;

    /* Request only writefds (not readfds/exceptfds). */
    kernel_fd_set readfds = {0};
    kernel_fd_set writefds = {0};
    kernel_fd_set exceptfds = {0};
    kern_fd_set(0, &writefds);
    struct timeval tv = {0, 0};

    int64_t rc = do_select(1, &readfds, &writefds, &exceptfds, &tv);
    assert_eq(1, rc);
    assert_false(kern_fd_isset(0, &readfds));
    assert_true(kern_fd_isset(0, &writefds));
    assert_false(kern_fd_isset(0, &exceptfds));
}

/* ══ Section 2: poll_waitqueue_handshake (wh_) ══════════════════
 *
 * hosttests/cases/test_poll_waitqueue_handshake.c -- tests for the
 * do_poll_core arm-recheck-schedule handshake (Task 3 of the PS/2
 * mouse driver plan).
 *
 * The group's mock semantics: kmalloc/kfree track (no failure
 * injection); wait_queue_arm enqueues and sets state=INTERRUPTIBLE
 * under the wq lock; wait_queue_wake_one/all dequeue and set
 * state=RUNNING; schedule does NOT sleep, but records entry state and
 * may fire an optional wake-during-schedule hook plus advance jiffies
 * to let the loop terminate.
 *
 * Key contract verified:
 *   - do_poll_core never calls schedule unless the loop must
 *     sleep (i.e., scan1 not ready, scan2 not ready, no signal,
 *     deadline not yet reached).
 *   - On any return path: state equals TASK_RUNNING, current
 *     is not on pt.wq (io_wait_node empty), fd poll chains are
 *     cleaned, finite-timeout tmo node is unregistered.
 *   - Signal returns -EINTR without sleeping.
 *
 * Interleaving coverage (the two race windows) is driven by a
 * producer hook fired from inside wait_queue_arm — the only
 * single-threaded vantage point from which we can observe that
 * do_poll_core has finished its first scan but not yet enqueued us:
 *
 *   wake-between-scan1-and-ARM   (the OLD code's lost-wakeup bug):
 *     hook fires BEFORE enqueue: push a byte into the pipe AND
 *     wait_queue_wake_all(pt.wq) — the wake lands on an EMPTY queue
 *     and is silently dropped, exactly like a real producer racing
 *     the poller.  NEW code must catch this via the post-ARM re-scan
 *     (pt=NULL) and return ready WITHOUT ever calling schedule().
 *     OLD code called wait_queue_sleep and slept — its schedule entry
 *     state was TASK_INTERRUPTIBLE with the wake already lost, so the
 *     "schedule_call_count == 0" assertion is the RED discriminator.
 *
 *   wake-between-ARM-and-schedule:
 *     hook fires AFTER enqueue: wait_queue_wake_all(pt.wq) dequeues
 *     us and sets TASK_RUNNING, but the data byte is NOT pushed yet
 *     (the schedule mock pushes it) so the re-scan still reports
 *     not-ready and do_poll_core proceeds to schedule().  The task
 *     must enter schedule as TASK_RUNNING — never re-entering
 *     uninterruptible sleep after a wake.
 *
 * On every return path we assert: state == TASK_RUNNING, current is
 * off pt.wq (io_wait_node empty), fd poll chains cleaned, and for
 * finite timeouts the tmo node is unregistered.
 */

enum wh_arm_hook {
    WH_ARM_HOOK_OFF = 0,
    WH_ARM_HOOK_BEFORE_ENQUEUE,   /* wake lands on EMPTY queue: lost    */
    WH_ARM_HOOK_AFTER_ENQUEUE,    /* wake dequeues us: caught           */
};

static enum wh_arm_hook wh_arm_hook_mode;
static bool               wh_arm_hook_fired;
static bool               wh_schedule_push_byte;   /* schedule-time producer write */

static int wh_disarm_wq_call_count;
static wait_queue_t *wh_last_disarm_wq;

static int     wh_schedule_call_count;
static int64_t wh_schedule_entry_state;
static bool    wh_schedule_wake_hook_enabled;
static bool    wh_schedule_jiffies_bump_enabled;
static poll_table_t *wh_current_pt_for_wake_hook;

/* ---------- Mock pipe for FD_PIPE fd ---------- */

static pipe_t wh_mock_pipe;
static bool   wh_mock_pipe_inited;

static void wh_mock_pipe_init(void)
{
    if (wh_mock_pipe_inited) return;
    memset(&wh_mock_pipe, 0, sizeof(wh_mock_pipe));
    /* kernel pipe_t has char *buf (heap-allocated, PIPE_SIZE bytes).
     * Allocate it so production fd_poll's pipe_full / pipe reads work. */
    wh_mock_pipe.buf = malloc(PIPE_SIZE);
    spin_init(&wh_mock_pipe.lock);
    list_init(&wh_mock_pipe.read_poll);
    list_init(&wh_mock_pipe.write_poll);
    wh_mock_pipe.readers = 1;
    wh_mock_pipe.writers = 1;
    wh_mock_pipe_inited = true;
}

/* Push a byte into the mock pipe ring buffer.  Used to flip
 * readiness between test setup and do_poll_core call. */
static void wh_mock_pipe_push_byte(uint8_t b)
{
    uint64_t flags = spin_lock_irqsave(&wh_mock_pipe.lock);
    int next = (wh_mock_pipe.head + 1) % PIPE_SIZE;
    wh_mock_pipe.buf[wh_mock_pipe.head] = b;
    wh_mock_pipe.head = next;
    spin_unlock_irqrestore(&wh_mock_pipe.lock, flags);
}

/* Drain the pipe (empty). */
static void wh_mock_pipe_clear(void)
{
    uint64_t flags = spin_lock_irqsave(&wh_mock_pipe.lock);
    wh_mock_pipe.head = 0;
    wh_mock_pipe.tail = 0;
    spin_unlock_irqrestore(&wh_mock_pipe.lock, flags);
}

static file_t wh_make_pipe_reader_file(void)
{
    file_t f = {
        .type = FD_PIPE,
        .refcount = 1,
        .flags = O_RDONLY | O_NONBLOCK,
        .pipe = &wh_mock_pipe,
    };
    return f;
}

/* ---------- poll_timeout registry introspection ---------- */

static bool wh_poll_tmo_head_contains(poll_table_t *pt)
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

static void wh_reset_runtime(void)
{
    poll_test_current = &wh_test_task;
    memset(&wh_test_task, 0, sizeof(wh_test_task));
    memset(&wh_test_files, 0, sizeof(wh_test_files));
    memset(g_kmalloc_sizes, 0, sizeof(g_kmalloc_sizes));
    memset(g_kmalloc_ptrs, 0, sizeof(g_kmalloc_ptrs));
    g_kmalloc_count = 0;
    g_kmalloc_fail_at = -1;
    g_kmalloc_mode = KM_TRACK;
    g_wq_mode = WQ_REAL;
    g_sched_mode = SCHED_WH;
    g_task_wake_sets_running = true;
    g_copy_from_fail = 0;
    g_copy_to_fail = 0;
    wh_schedule_call_count = 0;
    wh_schedule_entry_state = 0;
    wh_schedule_wake_hook_enabled    = false;
    wh_schedule_jiffies_bump_enabled = false;
    wh_current_pt_for_wake_hook = NULL;
    wh_arm_hook_mode          = WH_ARM_HOOK_OFF;
    wh_arm_hook_fired         = false;
    wh_schedule_push_byte     = false;
    wh_disarm_wq_call_count = 0;
    wh_last_disarm_wq = NULL;
    wh_test_task.addr_limit = UINT64_MAX;
    wh_test_task.files = &wh_test_files;
    wh_test_task.state = TASK_RUNNING;
    list_init(&wh_test_task.io_wait_node);
    jiffies = 0;
    wh_mock_pipe_init();
    wh_mock_pipe_clear();
}

static int64_t wh_run_poll_core(struct pollfd *pfds, int nfds,
                                int64_t timeout_val, poll_table_t *pt)
{
    wh_schedule_call_count = 0;
    wh_schedule_entry_state = 0;
    return do_poll_core(pfds, (uint32_t)nfds, timeout_val, pt);
}

/* ============================================================
 * Unit tests for the wait_queue_handshake helpers themselves.
 * ============================================================ */

static void test_arm_then_wake_one_makes_running_and_unlinks_node(void)
{
    wh_reset_runtime();
    wait_queue_t wq;
    wait_queue_init(&wq);

    assert_eq(TASK_RUNNING, current->state);
    assert_true(list_is_empty(&wq.head));
    assert_true(list_is_empty(&current->io_wait_node));

    wait_queue_arm(&wq);
    assert_eq(TASK_INTERRUPTIBLE, current->state);
    assert_false(list_is_empty(&wq.head));
    assert_false(list_is_empty(&current->io_wait_node));

    wait_queue_wake_one(&wq);
    assert_eq(TASK_RUNNING, current->state);
    assert_true(list_is_empty(&wq.head));
    assert_true(list_is_empty(&current->io_wait_node));

    wait_queue_wake_one(&wq);
    assert_eq(TASK_RUNNING, current->state);
}

static void test_disarm_when_already_removed_is_noop(void)
{
    wh_reset_runtime();
    wait_queue_t wq;
    wait_queue_init(&wq);
    current->state = TASK_RUNNING;
    list_init(&current->io_wait_node);

    wait_queue_disarm();
    assert_eq(TASK_RUNNING, current->state);
    assert_true(list_is_empty(&current->io_wait_node));

    wait_queue_arm(&wq);
    assert_eq(TASK_INTERRUPTIBLE, current->state);
    wait_queue_wake_one(&wq);
    assert_true(list_is_empty(&current->io_wait_node));
    wait_queue_disarm();
    assert_eq(TASK_RUNNING, current->state);
    assert_true(list_is_empty(&wq.head));
}

static void test_arm_under_lock_does_not_lose_wake_within_window(void)
{
    /* Single-threaded simulation of the race we expect
     * do_poll_core to handle: arm under the wq->lock catches a
     * wake that fires immediately after arm completes. */
    wh_reset_runtime();
    wait_queue_t wq;
    wait_queue_init(&wq);

    wait_queue_arm(&wq);
    wait_queue_wake_one(&wq);

    assert_eq(TASK_RUNNING, current->state);
    assert_true(list_is_empty(&wq.head));
    assert_true(list_is_empty(&current->io_wait_node));
}

/* ============================================================
 * Integration tests on do_poll_core.
 *
 * We use production fd_poll's FD_PIPE branch with a mock pipe
 * whose head/tail we control directly.  Production fd_poll
 * reads wh_mock_pipe->head/tail and returns POLLIN when not empty.
 *
 * Test expectations encoded as "schedule_call_count == 0"
 * distinguish fast-exit paths (ready, timeout-bypass, signal)
 * from the schedule path.  The two race windows (wake between
 * scan1 and ARM; wake between ARM and schedule) are driven by
 * the producer hook inside wait_queue_arm — see the section
 * header.
 * ============================================================ */

static void test_poll_immediate_ready_no_schedule_no_residue(void)
{
    wh_reset_runtime();
    /* Pre-load the pipe so fd_poll sees POLLIN on the very
     * first scan. */
    wh_mock_pipe_push_byte('A');

    file_t f = wh_make_pipe_reader_file();
    wh_test_files.fd[0] = &f;
    struct pollfd pfds[1] = {
        { .fd = 0, .events = POLLIN, .revents = 0 },
    };

    poll_table_t pt = {0};
    int rc = poll_table_setup(&pt, 2);
    assert_eq(0, rc);

    int64_t got = wh_run_poll_core(pfds, 1, 1000, &pt);
    assert_true(got >= 1);
    assert_eq(0, wh_schedule_call_count);
    assert_eq(TASK_RUNNING, current->state);
    assert_true(list_is_empty(&pt.wq.head));
    assert_false(wh_poll_tmo_head_contains(&pt));

    poll_table_destroy(&pt);
}

static void test_poll_nonblocking_timeout_zero_returns_zero_no_schedule(void)
{
    wh_reset_runtime();
    wh_mock_pipe_clear();

    file_t f = wh_make_pipe_reader_file();
    wh_test_files.fd[0] = &f;
    struct pollfd pfds[1] = {
        { .fd = 0, .events = POLLIN, .revents = 0 },
    };

    poll_table_t pt = {0};
    int rc = poll_table_setup(&pt, 2);
    assert_eq(0, rc);

    int64_t got = wh_run_poll_core(pfds, 1, 0, &pt);
    assert_eq(0, got);
    assert_eq(0, wh_schedule_call_count);
    assert_eq(TASK_RUNNING, current->state);
    assert_true(list_is_empty(&pt.wq.head));
    assert_false(wh_poll_tmo_head_contains(&pt));

    poll_table_destroy(&pt);
}

static void test_poll_signal_returns_eintr_no_schedule_no_residue(void)
{
    wh_reset_runtime();
    wh_mock_pipe_clear();

    file_t f = wh_make_pipe_reader_file();
    wh_test_files.fd[0] = &f;
    struct pollfd pfds[1] = {
        { .fd = 0, .events = POLLIN, .revents = 0 },
    };

    /* A pending signal that can act on the wait (SIGALRM, default
     * action) aborts the poll with -EINTR.  The pending mask is indexed
     * by signal NUMBER (bit N == signal N). */
    current->signal = (int64_t)(1ULL << (SIGALRM - 1));
    current->blocked = 0;

    poll_table_t pt = {0};
    int rc = poll_table_setup(&pt, 2);
    assert_eq(0, rc);

    int64_t got = wh_run_poll_core(pfds, 1, -1 /* infinite */, &pt);
    assert_eq(-(int64_t)EINTR, got);
    assert_eq(0, wh_schedule_call_count);
    assert_eq(TASK_RUNNING, current->state);
    assert_true(list_is_empty(&pt.wq.head));
    assert_false(wh_poll_tmo_head_contains(&pt));

    poll_table_destroy(&pt);
}

static void test_poll_finite_timeout_no_ready_returns_zero_no_residue(void)
{
    /* Finite timeout (1ms): the deadline check fires in the
     * post-sleep path after the schedule hook bumps jiffies past
     * the deadline.  jiffies=0 at entry -> deadline = 0 + 1ms.
     * First iteration's pre-sleep deadline check is false
     * (ns=0 < deadline=1ms).  schedule hook bumps jiffies to 1
     * -> ns=10ms.  Post-sleep deadline check 10ms >= 1ms is
     * true -> return 0. */
    wh_reset_runtime();
    wh_mock_pipe_clear();

    file_t f = wh_make_pipe_reader_file();
    wh_test_files.fd[0] = &f;
    struct pollfd pfds[1] = {
        { .fd = 0, .events = POLLIN, .revents = 0 },
    };

    poll_table_t pt = {0};
    int rc = poll_table_setup(&pt, 2);
    assert_eq(0, rc);

    wh_schedule_jiffies_bump_enabled = true;

    int64_t got = wh_run_poll_core(pfds, 1, 1, &pt);
    assert_eq(0, got);
    assert_true(wh_schedule_call_count >= 1);
    assert_eq(TASK_RUNNING, current->state);
    assert_true(list_is_empty(&pt.wq.head));
    assert_false(wh_poll_tmo_head_contains(&pt));

    wh_schedule_jiffies_bump_enabled = false;
    poll_table_destroy(&pt);
}

static void test_poll_wake_during_schedule_resolves_cleanly(void)
{
    /* Finite-timeout + never-ready pipe: the schedule hook both
     * fires a wake and bumps jiffies so the loop eventually
     * trips the deadline check.  We assert no crash, final
     * state=RUNNING, pt.wq empty, tmo unregistered. */
    wh_reset_runtime();
    wh_mock_pipe_clear();

    file_t f = wh_make_pipe_reader_file();
    wh_test_files.fd[0] = &f;
    struct pollfd pfds[1] = {
        { .fd = 0, .events = POLLIN, .revents = 0 },
    };

    poll_table_t pt = {0};
    int rc = poll_table_setup(&pt, 2);
    assert_eq(0, rc);

    wh_schedule_wake_hook_enabled    = true;
    wh_schedule_jiffies_bump_enabled = true;
    wh_current_pt_for_wake_hook      = &pt;

    int64_t got = wh_run_poll_core(pfds, 1, 1, &pt);

    /* Loop terminates via the deadline check (jiffies=1 -> ns=10ms
     * > 1ms deadline; the post-sleep check also fires). */
    assert_eq(0, got);
    assert_true(wh_schedule_call_count >= 1);
    assert_eq(TASK_RUNNING, current->state);
    assert_true(list_is_empty(&pt.wq.head));
    assert_true(list_is_empty(&current->io_wait_node));
    assert_true(list_is_empty(&wh_mock_pipe.read_poll));
    assert_false(wh_poll_tmo_head_contains(&pt));

    wh_schedule_wake_hook_enabled    = false;
    wh_schedule_jiffies_bump_enabled = false;
    wh_current_pt_for_wake_hook      = NULL;
    poll_table_destroy(&pt);
}

static void test_poll_wake_between_scan1_and_arm_is_not_lost(void)
{
    /* THE lost-wakeup window (brief: wake 位于初扫与任务入队之间):
     * the producer pushes data and wakes pt.wq AFTER scan1
     * registered the fd chains but BEFORE our task is enqueued.
     * The wake hits an empty queue and is silently dropped — the
     * old code then slept despite ready data.  The
     * arm-重查-schedule handshake must catch it: the post-ARM
     * re-scan (pt=NULL) sees the data and do_poll_core returns
     * ready WITHOUT ever calling schedule().  The
     * schedule_call_count == 0 assertion is the RED discriminator
     * against the old scan→wait_queue_sleep order. */
    wh_reset_runtime();

    file_t f = wh_make_pipe_reader_file();
    wh_test_files.fd[0] = &f;
    struct pollfd pfds[1] = {
        { .fd = 0, .events = POLLIN, .revents = 0 },
    };

    poll_table_t pt = {0};
    int rc = poll_table_setup(&pt, 2);
    assert_eq(0, rc);

    wh_arm_hook_mode = WH_ARM_HOOK_BEFORE_ENQUEUE;

    int64_t got = wh_run_poll_core(pfds, 1, -1 /* infinite */, &pt);

    assert_true(wh_arm_hook_fired);     /* we did reach the arm path  */
    assert_true(got >= 1);              /* the data was not lost      */
    assert_eq(0, wh_schedule_call_count);  /* never slept            */
    assert_eq(TASK_RUNNING, current->state);
    assert_true(list_is_empty(&pt.wq.head));
    assert_true(list_is_empty(&current->io_wait_node));
    assert_true(list_is_empty(&wh_mock_pipe.read_poll));
    assert_eq(POLLIN, pfds[0].revents);

    poll_table_destroy(&pt);
}

static void test_poll_wake_between_arm_and_schedule_no_resleep(void)
{
    /* Wake 位于任务入队与 schedule 之间: the producer wakes pt.wq
     * AFTER we are enqueued but BEFORE schedule — the wake dequeues
     * us and sets TASK_RUNNING.  The data byte only becomes visible
     * inside schedule (the mock pushes it there), so the post-ARM
     * re-scan correctly reports not-ready and do_poll_core proceeds
     * to schedule().  The task must ENTER schedule already
     * TASK_RUNNING (never re-enter uninterruptible sleep after a
     * wake), and the post-schedule rescan returns the ready count
     * with no residue. */
    wh_reset_runtime();

    file_t f = wh_make_pipe_reader_file();
    wh_test_files.fd[0] = &f;
    struct pollfd pfds[1] = {
        { .fd = 0, .events = POLLIN, .revents = 0 },
    };

    poll_table_t pt = {0};
    int rc = poll_table_setup(&pt, 2);
    assert_eq(0, rc);

    wh_arm_hook_mode      = WH_ARM_HOOK_AFTER_ENQUEUE;
    wh_schedule_push_byte = true;

    int64_t got = wh_run_poll_core(pfds, 1, -1 /* infinite */, &pt);

    assert_true(wh_arm_hook_fired);
    assert_eq(1, wh_schedule_call_count);
    assert_eq(TASK_RUNNING, wh_schedule_entry_state); /* woken pre-schedule */
    assert_true(got >= 1);
    assert_eq(TASK_RUNNING, current->state);
    assert_true(list_is_empty(&pt.wq.head));
    assert_true(list_is_empty(&current->io_wait_node));
    assert_true(list_is_empty(&wh_mock_pipe.read_poll));
    assert_false(wh_poll_tmo_head_contains(&pt));

    poll_table_destroy(&pt);
}

static void test_poll_nfds_zero_eventually_unregisters_tmo(void)
{
    wh_reset_runtime();
    wh_mock_pipe_clear();

    poll_table_t pt = {0};
    int rc = poll_table_setup(&pt, 1);
    assert_eq(0, rc);

    /* jiffies=0 set deadline = 0 + 1ms = 1ms; pre-sleep deadline
     * check (ns=0 < 1ms) false; schedule hook bumps to 1; post-
     * sleep check 10ms >= 1ms true -> return 0. */
    wh_schedule_jiffies_bump_enabled = true;

    int64_t got = wh_run_poll_core(NULL, 0, 1, &pt);
    assert_eq(0, got);
    assert_true(wh_schedule_call_count >= 1);
    assert_true(wh_disarm_wq_call_count >= 1);
    assert_true(wh_last_disarm_wq == &pt.wq);
    assert_eq(TASK_RUNNING, current->state);
    assert_false(wh_poll_tmo_head_contains(&pt));

    wh_schedule_jiffies_bump_enabled = false;
    poll_table_destroy(&pt);
}

/* ══ Section 3: poll_capacity (pc_) ═════════════════════════════
 *
 * hosttests/cases/test_poll_capacity.c — the poll capacity contract
 * (ARCH-10 Task 7).
 *
 * poll() sizes BOTH of its per-call buffers (the pollfd copy and the
 * wait-entry array) from the task's RLIMIT_NOFILE soft limit.  These
 * cases drive the REAL production code (kernel/fs/poll.c compiled by
 * the hosttests/mk/fs.mk rules) and assert the contract:
 *
 *   - a poll() call admits exactly the soft limit and refuses one more
 *     (Linux semantics for nfds beyond RLIMIT_NOFILE);
 *   - every descriptor registers two wait entries (read + write), and
 *     a descriptor repeated in the array is charged once PER ENTRY;
 *   - a wait chain that cannot be fully registered fails explicitly
 *     with -ENOMEM instead of sleeping forever (no schedule call);
 *   - data delivered to the LAST descriptor wins over a signal raised
 *     in the same window (the data-before-EINTR rule);
 *   - every allocation failure and every user-copy failure leaves no
 *     active timeout node and no entry node behind.
 *
 * The group's mock semantics: kmalloc tracks sizes and pointers with
 * failure injection (g_kmalloc_fail_at); kfree records freed
 * pointers; wait queues and task_wake use real semantics; schedule
 * counts and bumps jiffies; the user-copy hooks inject EFAULT.
 */

static bool pc_was_freed(void *p);

/* Every buffer that WAS allocated must have been released again.  A
 * failed allocation returns NULL — there is nothing to release. */
static void pc_assert_all_allocations_released(void)
{
    for (int i = 0; i < g_kmalloc_count; i++)
        if (g_kmalloc_ptrs[i])
            assert_true(pc_was_freed(g_kmalloc_ptrs[i]));
}

/* One PTY master per descriptor index.  Its slave→master pipe is
 * empty (the read side waits) and its master→slave pipe is full (the
 * write side waits), so every descriptor registers TWO wait entries. */
static pty_t  pc_pty_pool[CAPACITY];
static pipe_t pc_pty_master_to_slave[CAPACITY];
static pipe_t pc_pty_slave_to_master[CAPACITY];
static file_t pc_fd_pool[CAPACITY];

/* Producer hook: fired inside wait_queue_arm(), i.e. after the first
 * scan registered the fd wait chains but before the task is enqueued
 * on pt.wq.  The hook makes the selected descriptor readable and
 * raises a signal in that same window — the exact interleaving the
 * data-before-EINTR rule has to survive. */
static int pc_arm_hook_fd = -1;

static int pc_schedule_calls;

static bool pc_was_freed(void *p)
{
    if (!p)
        return false;
    for (int i = 0; i < g_freed_count; i++)
        if (g_freed_ptrs[i] == p)
            return true;
    return false;
}

static void pc_init_pipe(pipe_t *p, bool full)
{
    memset(p, 0, sizeof(*p));
    p->buf = malloc(PIPE_SIZE);
    p->head = full ? PIPE_SIZE - 1 : 0;
    p->tail = 0;
    p->readers = 1;
    p->writers = 1;
    spin_init(&p->lock);
    wait_queue_init(&p->read_wait);
    wait_queue_init(&p->write_wait);
    list_init(&p->read_poll);
    list_init(&p->write_poll);
}

static void pc_setup_fds(void)
{
    for (int i = 0; i < CAPACITY; i++) {
        pc_init_pipe(&pc_pty_master_to_slave[i], true);
        pc_init_pipe(&pc_pty_slave_to_master[i], false);

        pty_t *pty = &pc_pty_pool[i];
        memset(pty, 0, sizeof(*pty));
        pty->allocated = true;
        pty->master_to_slave = &pc_pty_master_to_slave[i];
        pty->slave_to_master = &pc_pty_slave_to_master[i];
        spin_init(&pty->state_lock);

        file_t *f = &pc_fd_pool[i];
        memset(f, 0, sizeof(*f));
        f->type = FD_PTY_MASTER;
        f->refcount = 1;
        f->flags = O_RDWR;
        f->pty = pty;

        pc_test_files.fd[i] = f;
    }
}

/* ---------- runtime fixtures ---------- */

static void pc_reset_runtime(void)
{
    poll_test_current = &pc_test_task;
    memset(&pc_test_task, 0, sizeof(pc_test_task));
    memset(&pc_test_files, 0, sizeof(pc_test_files));
    memset(g_kmalloc_sizes, 0, sizeof(g_kmalloc_sizes));
    memset(g_kmalloc_ptrs, 0, sizeof(g_kmalloc_ptrs));
    memset(g_freed_ptrs, 0, sizeof(g_freed_ptrs));
    g_kmalloc_count = 0;
    g_freed_count = 0;
    g_kmalloc_fail_at = -1;
    g_kmalloc_mode = KM_FAIL_INJECT;
    g_wq_mode = WQ_REAL;
    g_sched_mode = SCHED_PC;
    g_task_wake_sets_running = true;
    g_copy_from_fail = 0;
    g_copy_to_fail = 0;
    pc_schedule_calls = 0;
    pc_arm_hook_fd = -1;
    pc_test_task.addr_limit = UINT64_MAX;
    pc_test_task.files = &pc_test_files;
    pc_test_task.state = TASK_RUNNING;
    list_init(&pc_test_task.io_wait_node);
    jiffies = 0;
}

/* The timeout registry is global production state: after every return
 * path it must be empty again (no leaked timeout node). */

static bool pc_fd_chains_empty(void)
{
    for (int i = 0; i < CAPACITY; i++) {
        if (!list_is_empty(&pc_pty_slave_to_master[i].read_poll))
            return false;
        if (!list_is_empty(&pc_pty_master_to_slave[i].write_poll))
            return false;
    }
    return true;
}

/* ============================================================
 * Capacity admission
 * ============================================================ */

static void test_poll_admits_the_soft_limit_and_refuses_one_more(void)
{
    pc_reset_runtime();
    pc_setup_fds();

    struct pollfd pfds[CAPACITY + 1];
    for (int i = 0; i < CAPACITY + 1; i++) {
        pfds[i].fd = i;
        pfds[i].events = POLLIN | POLLOUT;
        pfds[i].revents = 0;
    }

    /* Exactly the soft limit is admitted.  Nothing is ready and the
     * timeout is 0, so the call returns 0 — and NOT -EINVAL. */
    int64_t rc = do_poll(pfds, CAPACITY, 0);
    assert_eq(0, rc);

    /* One descriptor beyond the soft limit is refused. */
    rc = do_poll(pfds, CAPACITY + 1, 0);
    assert_eq(-(int64_t)EINVAL, rc);

    assert_true(pc_fd_chains_empty());
    assert_null(poll_timeout_head);
}

#if CAPACITY >= 64
static void test_nofile64_admits_17_and_32_descriptors(void)
{
    pc_reset_runtime();
    pc_setup_fds();

    struct pollfd pfds[CAPACITY];
    for (int i = 0; i < CAPACITY; i++) {
        pfds[i].fd = i;
        pfds[i].events = POLLIN | POLLOUT;
        pfds[i].revents = 0;
    }

    int64_t rc = do_poll(pfds, 17, 0);
    assert_eq(0, rc);
    rc = do_poll(pfds, 32, 0);
    assert_eq(0, rc);
    rc = do_poll(pfds, CAPACITY, 0);
    assert_eq(0, rc);

    assert_true(pc_fd_chains_empty());
    assert_null(poll_timeout_head);
}
#endif

/* ============================================================
 * Zero-descriptor semantics
 * ============================================================ */

static void test_poll_zero_descriptors_allocates_no_pollfd_copy(void)
{
    pc_reset_runtime();
    pc_setup_fds();

    /* nfds == 0: the user array is not touched and the pollfd copy is
     * NOT allocated; a non-positive timeout returns immediately. */
    int64_t rc = do_poll(NULL, 0, 0);
    assert_eq(0, rc);
    assert_eq(0, g_kmalloc_count);
    assert_eq(0, pc_schedule_calls);

    /* A positive timeout still goes through the wait protocol — but
     * still without a pollfd copy: only the wait entries (one internal
     * slot) are allocated. */
    rc = do_poll(NULL, 0, 100);
    assert_eq(0, rc);
    assert_eq(1, g_kmalloc_count);
    assert_eq((size_t)1 * sizeof(poll_wait_entry_t), g_kmalloc_sizes[0]);
    assert_true(pc_schedule_calls >= 1);
    assert_true(pc_fd_chains_empty());
    assert_null(poll_timeout_head);
}

/* ============================================================
 * Wait-entry accounting
 * ============================================================ */

static void test_every_descriptor_registers_two_wait_entries(void)
{
    pc_reset_runtime();
    pc_setup_fds();

    poll_table_t pt = {0};
    int rc = poll_table_setup(&pt, POLL_WAIT_SLOTS_PER_FD * CAPACITY);
    assert_eq(0, rc);
    if (rc != 0)
        return;                 /* a failed setup leaves no usable table */
    poll_table_init(&pt);

    for (int i = 0; i < CAPACITY; i++)
        (void)fd_poll(&pc_fd_pool[i], POLLIN | POLLOUT, &pt);

    assert_eq(POLL_WAIT_SLOTS_PER_FD * CAPACITY, pt.nent);

    poll_table_cleanup(&pt);
    poll_table_destroy(&pt);
    assert_true(pc_fd_chains_empty());
}

static void test_duplicate_descriptors_are_charged_per_entry(void)
{
    pc_reset_runtime();
    pc_setup_fds();

    /* The SAME descriptor repeated CAPACITY times: the wait charge
     * follows the array entry, not the descriptor number. */
    poll_table_t pt = {0};
    int rc = poll_table_setup(&pt, POLL_WAIT_SLOTS_PER_FD * CAPACITY);
    assert_eq(0, rc);
    if (rc != 0)
        return;                 /* a failed setup leaves no usable table */
    poll_table_init(&pt);

    for (int i = 0; i < CAPACITY; i++)
        (void)fd_poll(&pc_fd_pool[0], POLLIN | POLLOUT, &pt);

    assert_eq(POLL_WAIT_SLOTS_PER_FD * CAPACITY, pt.nent);

    poll_table_cleanup(&pt);
    poll_table_destroy(&pt);
    assert_true(pc_fd_chains_empty());
}

static void test_poll_heap_allocates_both_buffers(void)
{
    pc_reset_runtime();
    pc_setup_fds();

    struct pollfd pfds[2];
    for (int i = 0; i < 2; i++) {
        pfds[i].fd = i;
        pfds[i].events = POLLIN | POLLOUT;
        pfds[i].revents = 0;
    }

    int64_t rc = do_poll(pfds, 2, 0);
    assert_eq(0, rc);

    /* Two heap buffers per call: the pollfd copy and the wait-entry
     * array.  Neither lives on the kernel stack any more. */
    assert_eq(2, g_kmalloc_count);
    assert_eq((size_t)2 * sizeof(struct pollfd), g_kmalloc_sizes[0]);
    assert_eq((size_t)(POLL_WAIT_SLOTS_PER_FD * 2) * sizeof(poll_wait_entry_t),
              g_kmalloc_sizes[1]);

    assert_true(pc_fd_chains_empty());
    assert_null(poll_timeout_head);
}

/* ============================================================
 * Capacity shortfall
 * ============================================================ */

static void test_wait_entry_shortfall_returns_enomem_without_sleeping(void)
{
    pc_reset_runtime();
    pc_setup_fds();

    /* A deliberately undersized wait table: ONE slot for a descriptor
     * that needs two (read + write).  The second registration cannot
     * fit — poll_wait() must report it instead of silently dropping
     * the wait (which would sleep forever). */
    poll_table_t pt = {0};
    int rc = poll_table_setup(&pt, 1);
    assert_eq(0, rc);
    if (rc != 0)
        return;                 /* a failed setup leaves no usable table */
    poll_table_init(&pt);

    struct pollfd pfds[1] = {
        { .fd = 0, .events = POLLIN | POLLOUT, .revents = 0 },
    };

    int64_t got = do_poll_core(pfds, 1, 1000, &pt);

    assert_eq(-(int64_t)ENOMEM, got);
    assert_eq(0, pc_schedule_calls);
    assert_eq(TASK_RUNNING, current->state);
    assert_true(list_is_empty(&pt.wq.head));
    assert_true(list_is_empty(&current->io_wait_node));
    assert_true(pc_fd_chains_empty());
    assert_null(poll_timeout_head);

    poll_table_destroy(&pt);
}

/* ============================================================
 * Data wins over EINTR
 * ============================================================ */

static void test_data_at_the_last_descriptor_wins_over_a_signal(void)
{
    pc_reset_runtime();
    pc_setup_fds();

    struct pollfd pfds[CAPACITY];
    for (int i = 0; i < CAPACITY; i++) {
        pfds[i].fd = i;
        pfds[i].events = POLLIN;
        pfds[i].revents = 0;
    }

    /* The producer makes the LAST descriptor readable and raises a
     * signal in the same window (between the first scan and the
     * re-check).  The ready data must win over the signal. */
    pc_arm_hook_fd = CAPACITY - 1;

    poll_table_t pt = {0};
    int rc = poll_table_setup(&pt, POLL_WAIT_SLOTS_PER_FD * CAPACITY);
    assert_eq(0, rc);
    if (rc != 0)
        return;                 /* a failed setup leaves no usable table */
    poll_table_init(&pt);

    int64_t got = do_poll_core(pfds, CAPACITY, -1 /* infinite */, &pt);

    assert_true(got >= 1);            /* ready — NOT -EINTR */
    assert_eq(0, pc_schedule_calls);
    assert_eq(TASK_RUNNING, current->state);
    assert_true(list_is_empty(&pt.wq.head));
    assert_true(list_is_empty(&current->io_wait_node));
    assert_true(pc_fd_chains_empty());
    assert_null(poll_timeout_head);

    poll_table_destroy(&pt);
}

/* ============================================================
 * Failure paths leave no residue
 * ============================================================ */

static void test_every_kmalloc_failure_leaves_no_residue(void)
{
    for (int fail_at = 0; fail_at < 2; fail_at++) {
        pc_reset_runtime();
        pc_setup_fds();

        struct pollfd pfds[1] = {
            { .fd = 0, .events = POLLIN | POLLOUT, .revents = 0 },
        };

        g_kmalloc_fail_at = fail_at;
        int64_t got = do_poll(pfds, 1, 1000);
        g_kmalloc_fail_at = -1;

        assert_eq(-(int64_t)ENOMEM, got);
        /* The call stops AT the failing allocation, so exactly
         * fail_at + 1 allocations were attempted. */
        assert_eq(fail_at + 1, g_kmalloc_count);
        /* Every buffer that WAS allocated has been released again. */
        pc_assert_all_allocations_released();
        assert_eq(0, pc_schedule_calls);
        assert_true(pc_fd_chains_empty());
        assert_null(poll_timeout_head);
    }

    /* The do_poll path allocates exactly TWO buffers: the pollfd copy
     * and the wait entries.  A third allocation would need a matching
     * failure-injection point above — this assertion fails loudly if
     * one appears. */
    pc_reset_runtime();
    pc_setup_fds();
    struct pollfd pfds[1] = {
        { .fd = 0, .events = POLLIN | POLLOUT, .revents = 0 },
    };
    int64_t got = do_poll(pfds, 1, 0);   /* non-blocking: nothing is ready */
    assert_eq(0, got);
    assert_eq(2, g_kmalloc_count);
    pc_assert_all_allocations_released();
    assert_true(pc_fd_chains_empty());
    assert_null(poll_timeout_head);
}

static void test_input_copy_failure_leaves_no_residue(void)
{
    pc_reset_runtime();
    pc_setup_fds();

    struct pollfd pfds[1] = {
        { .fd = 0, .events = POLLIN | POLLOUT, .revents = 0 },
    };

    g_copy_from_fail = 1;
    int64_t got = do_poll(pfds, 1, 1000);
    g_copy_from_fail = 0;

    assert_eq(-(int64_t)EFAULT, got);
    /* The partially filled pollfd copy must be released. */
    assert_true(g_kmalloc_count > 0);
    pc_assert_all_allocations_released();
    assert_eq(0, pc_schedule_calls);
    assert_true(pc_fd_chains_empty());
    assert_null(poll_timeout_head);
}

static void test_output_copy_failure_leaves_no_residue(void)
{
    pc_reset_runtime();
    pc_setup_fds();

    struct pollfd pfds[1] = {
        { .fd = 0, .events = POLLIN | POLLOUT, .revents = 0 },
    };

    g_copy_to_fail = 1;
    int64_t got = do_poll(pfds, 1, 1000);
    g_copy_to_fail = 0;

    /* The return value still reports the copy failure, even though
     * some revents may already have been written back. */
    assert_eq(-(int64_t)EFAULT, got);
    pc_assert_all_allocations_released();
    assert_true(pc_fd_chains_empty());
    /* The finite timeout node must have been unregistered. */
    assert_null(poll_timeout_head);
}

/* ============================================================
 * The capacity helper
 * ============================================================ */

static void test_poll_wait_capacity_helper(void)
{
    int entries = -1;

    /* A zero-descriptor call still needs one internal wait slot. */
    assert_eq(0, poll_wait_capacity(0, &entries));
    assert_eq(1, entries);

    /* Two slots per descriptor. */
    entries = -1;
    assert_eq(0, poll_wait_capacity(3, &entries));
    assert_eq(POLL_WAIT_SLOTS_PER_FD * 3, entries);

    /* A capacity that cannot be represented as an int is refused. */
    assert_eq(-EOVERFLOW, poll_wait_capacity((uint64_t)INT_MAX, &entries));
    assert_eq(-EOVERFLOW, poll_wait_capacity(UINT64_MAX, &entries));

    /* A malformed request. */
    assert_eq(-EINVAL, poll_wait_capacity(1, NULL));
}

static void test_poll_rejects_a_null_array_before_the_count_check(void)
{
    pc_reset_runtime();
    pc_setup_fds();

    /* A NULL array with descriptors to report is a bad POINTER, not a
     * bad count: the pointer check wins over the count check (Linux
     * do_poll order; the locked hostile-pointer regression expects
     * -EFAULT for poll(NULL, huge_nfds)). */
    int64_t rc = do_poll(NULL, 1, 0);
    assert_eq(-(int64_t)EFAULT, rc);

    rc = do_poll(NULL, (uint64_t)-1, 0);
    assert_eq(-(int64_t)EFAULT, rc);

    /* A valid array with more descriptors than the soft limit is the
     * count error. */
    struct pollfd pfds[1] = {
        { .fd = 0, .events = POLLIN, .revents = 0 },
    };
    rc = do_poll(pfds, CAPACITY + 1, 0);
    assert_eq(-(int64_t)EINVAL, rc);
}

/* ══ Section 4: devfs_input_dispatch (di_) ══════════════════════
 *
 * hosttests/cases/test_devfs_input_dispatch.c — file-aware devfs
 * read/poll dispatch (GUI-2 plan Task 1 / Task 3 input lease).
 *
 * devfs dispatches read/poll per DEVICE NODE, so two open file
 * descriptions on the same node are indistinguishable.  The input
 * lease needs the FILE identity to reach the device, so struct
 * devfs_ops grows two optional hooks (read_file / poll_file) and
 * devfs_poll_file() is the new file-aware poll entry point that
 * fd_poll(FD_DEV) uses.  Devices that register neither hook keep the
 * legacy node read / node poll behaviour.
 *
 * The group drives the REAL kernel/fs/devfs.c + kernel/fs/file.c +
 * kernel/fs/poll.c (poll_test_runtime.h shadows the heavyweight
 * kernel headers) against the narrow mocks of the layers below:
 * the assertions therefore observe the PRODUCTION dispatch
 * (devfs_register_chrdev → devfs read/poll bridge → fd_read /
 * fd_poll), never a stub's return value.
 *
 * Tested production symbols: devfs_register_chrdev, devfs_get_private,
 * devfs_poll_file, fd_read, fd_poll.
 */

/* The generic VFS node read.  The devfs bridge must NOT reach it: the
 * legacy fallback goes through devfs's own node read, so this counter
 * stays 0 in every case below. */
static int di_vfs_read_calls;

/* devfs_init() mounts /dev through this stub.  The ops pointer it
 * receives IS the devfs mount's vfs_file_ops — the table that carries the
 * read_file bridge the production fd_read path dispatches through. */
static const vfs_file_ops_t *di_devfs_mount_fops;
static vfs_fs_type_t *di_registered_devfs_type;
static bool di_devfs_inited;

int vfs_register_filesystem(vfs_fs_type_t *fs_type)
{
    di_registered_devfs_type = fs_type;
    return 0;
}
int vfs_mount_fs(const char *type_name, const char *path,
                 block_device_t *dev, void *data)
{
    (void)type_name;
    vfs_node_t dummy_root;
    vfs_mount_t dummy_mp;
    memset(&dummy_root, 0, sizeof(dummy_root));
    memset(&dummy_mp, 0, sizeof(dummy_mp));
    dummy_mp.path = path;
    dummy_mp.root = &dummy_root;
    if (di_registered_devfs_type && di_registered_devfs_type->mount) {
        int rc = di_registered_devfs_type->mount(&dummy_mp, dev, data);
        if (rc < 0) return rc;
        di_devfs_mount_fops = dummy_mp.f_ops;
    }
    return 0;
}
int vfs_mount(const char *path, block_device_t *dev,
              const vfs_inode_ops_t *i_ops, const vfs_file_ops_t *f_ops,
              void *fs_data)
{
    (void)path; (void)dev; (void)i_ops; (void)fs_data;
    di_devfs_mount_fops = f_ops;
    return 0;
}

/* devfs_init() registers the built-in null/zero/random/serial devices.
 * Their handlers must link even though this suite never touches them. */
void get_random_bytes(void *b, size_t n) { (void)b; (void)n; }
void random_add_entropy(const void *d, size_t n) { (void)d; (void)n; }
bool uaccess_addr_is_user(uint64_t a) { return false; }
int  uaccess_user_write_begin(uint64_t a, size_t l) { (void)a; (void)l; return 0; }
void uaccess_user_write_end(void) {}
int  user_write_range_begin(uint64_t a, size_t l) { (void)a; (void)l; return 0; }
void user_write_range_end(void) {}
char read_serial(void) { return 0; }
void write_serial(char c) { (void)c; }

/* Logging stubs (devfs_init()/devfs_register_chrdev log through
 * log_debug). */
int g_log_level = 0;
void _log_write(int level, const char *fmt, ...) { (void)level; (void)fmt; }

/* ── Mock device A: file-aware hooks ────────────────────────── */

#define DI_MOCK_MAX_CALLS 8

static struct {
    int         read_calls;
    struct file *read_file_seen[DI_MOCK_MAX_CALLS];
    void       *read_buffer_seen[DI_MOCK_MAX_CALLS];
    uint64_t    read_offset_seen[DI_MOCK_MAX_CALLS];
    uint32_t    read_size_seen[DI_MOCK_MAX_CALLS];
    int         poll_calls;
    struct file *poll_file_seen[DI_MOCK_MAX_CALLS];
    uint32_t    poll_requested_seen[DI_MOCK_MAX_CALLS];
} di_mock_aware;

static int di_mock_aware_read_file(struct file *f, uint64_t offset,
                                   uint64_t size, void *buffer)
{
    int n = di_mock_aware.read_calls++;
    if (n < DI_MOCK_MAX_CALLS) {
        di_mock_aware.read_file_seen[n]    = f;
        di_mock_aware.read_buffer_seen[n]  = buffer;
        di_mock_aware.read_offset_seen[n]  = offset;
        di_mock_aware.read_size_seen[n]    = (uint32_t)size;
    }
    if (buffer && size) memset(buffer, 0xA5, size);
    return (int)size;
}

static uint32_t di_mock_aware_poll_file(struct file *f, uint32_t requested,
                                        struct poll_table *pt)
{
    (void)pt;
    int n = di_mock_aware.poll_calls++;
    if (n < DI_MOCK_MAX_CALLS) {
        di_mock_aware.poll_file_seen[n]        = f;
        di_mock_aware.poll_requested_seen[n]   = requested;
    }
    return POLLIN | POLLRDNORM;
}

/* ── Mock device B: legacy node-only callbacks ─────────────── */

static struct {
    int      read_calls;
    int      poll_calls;
    uint32_t poll_requested_seen;
} di_mock_legacy;

static int di_mock_legacy_read(struct vfs_node *node, uint64_t offset,
                               uint64_t size, void *buffer)
{
    (void)node; (void)offset;
    di_mock_legacy.read_calls++;
    if (buffer && size) memset(buffer, 0x5A, size);
    return (int)size;
}

static uint32_t di_mock_legacy_poll(void *priv, uint32_t requested,
                                    struct poll_table *pt)
{
    (void)priv; (void)pt;
    di_mock_legacy.poll_calls++;
    di_mock_legacy.poll_requested_seen = requested;
    return POLLOUT | POLLWRNORM;
}

/* ── Mock device C: file-aware read that fails ─────────────── */

static struct {
    int file_read_calls;
    int legacy_read_calls;
} di_mock_error;

static int di_mock_error_read_file(struct file *f, uint64_t offset,
                                   uint64_t size, void *buffer)
{
    (void)f; (void)offset; (void)size; (void)buffer;
    di_mock_error.file_read_calls++;
    return -EACCES;
}

static int di_mock_error_legacy_read(struct vfs_node *node, uint64_t offset,
                                     uint64_t size, void *buffer)
{
    (void)node; (void)offset; (void)size; (void)buffer;
    di_mock_error.legacy_read_calls++;
    return 0;
}

/* ── Mock device D: file-aware poll that reports "not ready" ── */

static struct {
    int file_poll_calls;
    int legacy_poll_calls;
} di_mock_zero;

static uint32_t di_mock_zero_poll_file(struct file *f, uint32_t requested,
                                       struct poll_table *pt)
{
    (void)f; (void)requested; (void)pt;
    di_mock_zero.file_poll_calls++;
    return 0;
}

static uint32_t di_mock_zero_legacy_poll(void *priv, uint32_t requested,
                                         struct poll_table *pt)
{
    (void)priv; (void)requested; (void)pt;
    di_mock_zero.legacy_poll_calls++;
    return POLLIN | POLLRDNORM | POLLOUT | POLLWRNORM;
}

/* ── Fixture helpers ────────────────────────────────────────── */

static void di_reset_mocks(void)
{
    poll_test_current = &di_test_task;
    memset(&di_test_task, 0, sizeof(di_test_task));
    memset(&di_test_files, 0, sizeof(di_test_files));
    di_test_task.addr_limit = UINT64_MAX;
    di_test_task.files = &di_test_files;
    list_init(&di_test_task.io_wait_node);
    memset(&di_mock_aware, 0, sizeof(di_mock_aware));
    memset(&di_mock_legacy, 0, sizeof(di_mock_legacy));
    memset(&di_mock_error, 0, sizeof(di_mock_error));
    memset(&di_mock_zero, 0, sizeof(di_mock_zero));
    di_vfs_read_calls = 0;
    g_kmalloc_mode = KM_PASSTHROUGH;
    g_kmalloc_fail_at = -1;
    g_wq_mode = WQ_NOOP;
    g_sched_mode = SCHED_OFF;
    g_task_wake_sets_running = false;
    g_vfs_read_mode = VFS_READ_COUNT_EIO;
    g_copy_from_fail = 0;
    g_copy_to_fail = 0;
}

static void di_setup(void)
{
    di_reset_mocks();
    /* Mount the real devfs once so the group drives the production
     * vfs_ops table (the one that carries the read_file bridge). */
    if (!di_devfs_inited) {
        devfs_init();
        di_devfs_inited = true;
    }
    assert_not_null(di_devfs_mount_fops);
}

/* Register a mock device and return its devfs table index.  The index
 * is discovered through devfs_get_private() so the group never has to
 * mirror the production device_count (devfs_init() registers five
 * built-in devices before the group's own). */
static vfs_node_t *di_register_mock_device(const char *name, void *priv,
                                           const struct devfs_ops *ops)
{
    if (devfs_register_chrdev(name, priv, ops) < 0) return NULL;
    vfs_node_t *node = NULL;
    if (devfs_lookup_node(name, &node) != 0) return NULL;
    return node;
}

static file_t di_mock_dev_file(vfs_node_t *node)
{
    file_t f;
    memset(&f, 0, sizeof(f));
    f.type = FD_DEV;
    f.flags = O_RDONLY;
    f.node = node;
    f.refcount = 1;
    return f;
}

/* ── Tests ──────────────────────────────────────────────────── */

static void test_file_identity_reaches_device(void) {
    di_reset_mocks();
    static int marker;
    static const struct devfs_ops ops = {
        .read_file = di_mock_aware_read_file,
        .poll_file = di_mock_aware_poll_file,
    };
    vfs_node_t *node = di_register_mock_device("devfs_input_aware", &marker, &ops);
    assert_not_null(node);

    file_t f1 = di_mock_dev_file(node);
    file_t f2 = di_mock_dev_file(node);

    /* Two open file descriptions on the SAME node must reach the device
     * as two distinct identities. */
    uint8_t b1[4], b2[4];
    int64_t rc1 = fd_read(&f1, b1, sizeof(b1));
    int64_t rc2 = fd_read(&f2, b2, sizeof(b2));
    assert_eq(4, rc1);
    assert_eq(4, rc2);
    assert_eq(2, di_mock_aware.read_calls);
    assert_true(di_mock_aware.read_file_seen[0] == &f1);
    assert_true(di_mock_aware.read_file_seen[1] == &f2);
    assert_true(di_mock_aware.read_file_seen[0] != di_mock_aware.read_file_seen[1]);
    assert_eq(0, di_mock_aware.read_offset_seen[0]);
    assert_eq(4, di_mock_aware.read_size_seen[0]);

    uint32_t m1 = fd_poll(&f1, POLLIN, NULL);
    uint32_t m2 = fd_poll(&f2, POLLIN, NULL);
    assert_eq(POLLIN | POLLRDNORM, m1);
    assert_eq(POLLIN | POLLRDNORM, m2);
    assert_eq(2, di_mock_aware.poll_calls);
    assert_true(di_mock_aware.poll_file_seen[0] == &f1);
    assert_true(di_mock_aware.poll_file_seen[1] == &f2);
    assert_true(di_mock_aware.poll_file_seen[0] != di_mock_aware.poll_file_seen[1]);
    assert_eq(POLLIN, di_mock_aware.poll_requested_seen[0]);

    /* The generic VFS node read is never used by the devfs path. */
    assert_eq(0, di_vfs_read_calls);
    vfs_node_put(node);
}

static void test_legacy_fallback(void) {
    di_reset_mocks();
    static int marker;
    static const struct devfs_ops ops = {
        .read = di_mock_legacy_read,
        .poll = di_mock_legacy_poll,
    };
    vfs_node_t *node = di_register_mock_device("devfs_input_legacy", &marker, &ops);
    assert_not_null(node);

    file_t f = di_mock_dev_file(node);

    uint8_t buf[4];
    int64_t rc = fd_read(&f, buf, sizeof(buf));
    assert_eq(4, rc);
    assert_eq(1, di_mock_legacy.read_calls);
    assert_eq(0x5A, buf[0]);
    assert_eq(0, di_vfs_read_calls);

    uint32_t mask = fd_poll(&f, POLLOUT, NULL);
    assert_eq(POLLOUT | POLLWRNORM, mask);
    assert_eq(1, di_mock_legacy.poll_calls);
    assert_eq(POLLOUT, di_mock_legacy.poll_requested_seen);
    vfs_node_put(node);
}

static void test_invalid_node(void) {
    di_reset_mocks();

    /* An unregistered device pointer in fs_data is not a valid devfs node. */
    vfs_node_t bad;
    memset(&bad, 0, sizeof(bad));
    bad.type = VFS_CHRDEV;
    bad.fs_data = (void *)(uintptr_t)0xdeadbeef;
    bad.f_ops = di_devfs_mount_fops;
    bad.refcount = 1;
    file_t f_bad = di_mock_dev_file(&bad);
    assert_eq(POLLNVAL, fd_poll(&f_bad, POLLIN, NULL));

    /* A device file without a node. */
    file_t f_none = di_mock_dev_file(NULL);
    assert_eq(POLLNVAL, fd_poll(&f_none, POLLIN, NULL));

    /* A node that is not a devfs device. */
    vfs_node_t regular;
    memset(&regular, 0, sizeof(regular));
    regular.type = VFS_FILE;
    regular.fs_data = (void *)(uintptr_t)0xdeadbeef;
    regular.f_ops = di_devfs_mount_fops;
    regular.refcount = 1;
    file_t f_regular = di_mock_dev_file(&regular);
    assert_eq(POLLNVAL, fd_poll(&f_regular, POLLIN, NULL));

    /* devfs_poll_file() rejects a non-device file and a NULL file. */
    file_t f_vfs = di_mock_dev_file(&regular);
    f_vfs.type = FD_VFS;
    assert_eq(POLLNVAL, devfs_poll_file(&f_vfs, POLLIN, NULL));
    assert_eq(POLLNVAL, devfs_poll_file(NULL, POLLIN, NULL));
}

static void test_file_read_uses_bounce(void) {
    di_reset_mocks();
    static int marker;
    static const struct devfs_ops ops = {
        .read_file = di_mock_aware_read_file,
    };
    vfs_node_t *node = di_register_mock_device("devfs_input_bounce", &marker, &ops);
    assert_not_null(node);

    file_t f = di_mock_dev_file(node);

    uint8_t user_buf[8];
    memset(user_buf, 0, sizeof(user_buf));
    int64_t rc = fd_read(&f, user_buf, 4);
    assert_eq(4, rc);
    assert_eq(1, di_mock_aware.read_calls);

    /* The hook received the KERNEL bounce buffer, never the user
     * pointer — the device must not write into user memory. */
    assert_true(di_mock_aware.read_buffer_seen[0] != user_buf);

    /* fd_read still owns the user-space copy. */
    assert_eq(0xA5, user_buf[0]);
    assert_eq(0xA5, user_buf[3]);
    assert_eq(0x00, user_buf[4]);
    vfs_node_put(node);
}

static void test_read_file_error_propagates(void) {
    di_reset_mocks();
    static int marker;
    static const struct devfs_ops ops = {
        .read_file = di_mock_error_read_file,
        .read      = di_mock_error_legacy_read,
    };
    vfs_node_t *node = di_register_mock_device("devfs_input_error", &marker, &ops);
    assert_not_null(node);

    file_t f = di_mock_dev_file(node);

    uint8_t buf[4];
    int64_t rc = fd_read(&f, buf, sizeof(buf));
    assert_eq(-EACCES, rc);
    assert_eq(1, di_mock_error.file_read_calls);
    /* The device decided to refuse the read: the node read must NOT be
     * used as an unconditional fallback (that would bypass EACCES). */
    assert_eq(0, di_mock_error.legacy_read_calls);
    vfs_node_put(node);
}

static void test_poll_file_zero_is_not_always_ready(void) {
    di_reset_mocks();
    static int marker;
    static const struct devfs_ops ops = {
        .poll_file = di_mock_zero_poll_file,
        .poll      = di_mock_zero_legacy_poll,
    };
    vfs_node_t *node = di_register_mock_device("devfs_input_zero", &marker, &ops);
    assert_not_null(node);

    file_t f = di_mock_dev_file(node);

    uint32_t mask = fd_poll(&f, POLLIN, NULL);
    /* 0 is a legitimate answer ("not ready"), not "hook absent". */
    assert_eq(0, mask);
    assert_eq(1, di_mock_zero.file_poll_calls);
    assert_eq(0, di_mock_zero.legacy_poll_calls);
    vfs_node_put(node);
}

static void test_invalid_path_never_touches_the_device(void) {
    di_reset_mocks();
    static int marker;
    static const struct devfs_ops ops = {
        .read_file = di_mock_aware_read_file,
        .poll_file = di_mock_aware_poll_file,
    };
    vfs_node_t *node = di_register_mock_device("devfs_input_invalid", &marker, &ops);
    assert_not_null(node);

    /* 1. A file that is not a device file: the bridge itself rejects it.
     *    (fd_poll(FD_VFS) is the plain-file path and never reaches the
     *    bridge, so the bridge entry point is called directly here.) */
    file_t f_vfs = di_mock_dev_file(node);
    f_vfs.type = FD_VFS;
    assert_eq(POLLNVAL, devfs_poll_file(&f_vfs, POLLIN, NULL));
    assert_eq(0, di_mock_aware.poll_calls);

    /* 2. A node that is not a devfs device. */
    vfs_node_t regular;
    memset(&regular, 0, sizeof(regular));
    regular.type = VFS_FILE;
    regular.fs_data = node->fs_data;
    regular.f_ops = di_devfs_mount_fops;
    regular.refcount = 1;
    file_t f_regular = di_mock_dev_file(&regular);
    assert_eq(POLLNVAL, fd_poll(&f_regular, POLLIN, NULL));
    assert_eq(0, di_mock_aware.poll_calls);

    /* 3. The read bridge rejects the same node BEFORE the device runs. */
    file_t f_read = di_mock_dev_file(&regular);
    uint8_t buf[4];
    memset(buf, 0, sizeof(buf));
    assert_eq(-1, fd_read(&f_read, buf, sizeof(buf)));
    assert_eq(0, di_mock_aware.read_calls);

    /* 4. A device file without a node. */
    file_t f_none = di_mock_dev_file(NULL);
    assert_eq(POLLNVAL, fd_poll(&f_none, POLLIN, NULL));
    assert_eq(0, di_mock_aware.poll_calls);

    /* 5. An unregistered device pointer in fs_data. */
    vfs_node_t bad;
    memset(&bad, 0, sizeof(bad));
    bad.type = VFS_CHRDEV;
    bad.fs_data = (void *)(uintptr_t)0xdeadbeef;
    bad.f_ops = di_devfs_mount_fops;
    bad.refcount = 1;
    file_t f_bad = di_mock_dev_file(&bad);
    assert_eq(POLLNVAL, fd_poll(&f_bad, POLLIN, NULL));
    assert_eq(0, di_mock_aware.poll_calls);

    /* The generic VFS node read is never used either. */
    assert_eq(0, di_vfs_read_calls);
    vfs_node_put(node);
}

/* ══ Shared mock layer: definitions ═════════════════════════════
 *
 * One implementation per production symbol, parameterized through the
 * mode globals at the top of the file.  Each case group's setup
 * selects its semantics; every setup resets every mode so no state
 * leaks across cases under --shuffle. */

/* test_framework.h wires this hook into the mock spin_lock_irqsave:
 * the requested-direction group models "cleanup serialized behind the
 * producer's wake" by clearing the in-wake flag when the fd lock is
 * acquired.  No-op for every other group. */
void poll_test_spinlock_acquire(spinlock_T *lock)
{
    if (pr_producer_in_wake && lock == pr_producer_fd_lock)
        pr_producer_in_wake = 0; /* the fd lock serialized cleanup after wake */
}

void *kmalloc(size_t size)
{
    int idx = g_kmalloc_count++;
    if (g_kmalloc_mode != KM_PASSTHROUGH && idx < KMALLOC_TRACK_MAX) {
        g_kmalloc_sizes[idx] = size;
        g_kmalloc_ptrs[idx] = NULL;
    }
    if (g_kmalloc_mode == KM_FAIL_INJECT && idx == g_kmalloc_fail_at)
        return NULL;
    void *p = malloc(size ? size : 1);
    if (g_kmalloc_mode != KM_PASSTHROUGH && idx < KMALLOC_TRACK_MAX)
        g_kmalloc_ptrs[idx] = p;
    return p;
}

size_t kfree(void *ptr)
{
    if (pr_producer_fd_lock)
        assert_false(pr_producer_in_wake); /* cannot free a live poll_wq/entry */
    if (ptr) {
        if (g_freed_count < KMALLOC_TRACK_MAX)
            g_freed_ptrs[g_freed_count++] = ptr;
        free(ptr);
    }
    return 0;
}

void wait_queue_init(wait_queue_t *wq)
{
    list_init(&wq->head);
    spin_init(&wq->lock);
}

static void do_wake_one_locked(wait_queue_t *wq)
{
    if (!list_is_empty(&wq->head)) {
        list_t *node = wq->head.next;
        list_del_init(node);
        task_t *t = container_of(node, task_t, io_wait_node);
        task_wake(t);
    }
}

static void do_wake_all_locked(wait_queue_t *wq)
{
    while (!list_is_empty(&wq->head)) {
        list_t *node = wq->head.next;
        list_del_init(node);
        task_t *t = container_of(node, task_t, io_wait_node);
        task_wake(t);
    }
}

void wait_queue_wake_one(wait_queue_t *wq)
{
    if (g_wq_mode != WQ_REAL)
        return;
    uint64_t flags = spin_lock_irqsave(&wq->lock);
    do_wake_one_locked(wq);
    spin_unlock_irqrestore(&wq->lock, flags);
}

void wait_queue_wake_all(wait_queue_t *wq)
{
    if (g_wq_mode == WQ_PR_COUNT) {
        pr_poll_wake_count++;
        return;
    }
    if (g_wq_mode != WQ_REAL)
        return;
    uint64_t flags = spin_lock_irqsave(&wq->lock);
    do_wake_all_locked(wq);
    spin_unlock_irqrestore(&wq->lock, flags);
}

void task_wake(task_t *task)
{
    if (g_task_wake_sets_running)
        task->state = TASK_RUNNING;
}

/* wait_queue_arm: real-enqueue semantics for every group (this is the
 * weak default from poll_clocksource_stub.c, now strong), plus the
 * producer hooks the handshake and capacity groups fire from this
 * vantage point — the point where do_poll_core has finished scan1
 * (fd chains registered) and is about to (or has just) enqueued us on
 * pt.wq. */
void wait_queue_arm(wait_queue_t *wq)
{
    if (g_wq_mode == WQ_REAL &&
        wh_arm_hook_mode == WH_ARM_HOOK_BEFORE_ENQUEUE && !wh_arm_hook_fired) {
        wh_arm_hook_fired = true;
        /* Producer: make data visible, then wake.  pt.wq is still
         * EMPTY here — the wake is silently dropped (the old code's
         * lost-wakeup window). */
        wh_mock_pipe_push_byte('R');
        wait_queue_wake_all(wq);
    }

    if (pc_arm_hook_fd >= 0) {
        int idx = pc_arm_hook_fd;
        pc_arm_hook_fd = -1;
        pipe_t *p = &pc_pty_slave_to_master[idx];
        uint64_t pflags = spin_lock_irqsave(&p->lock);
        if (p->buf)
            p->buf[p->head] = 'R';
        p->head = (p->head + 1) % PIPE_SIZE;
        spin_unlock_irqrestore(&p->lock, pflags);
        /* Pending mask is indexed by signal NUMBER (bit N == signal N).
         * SIGALRM carries a default action, so it can abort the wait. */
        current->signal = (int64_t)(1ULL << (SIGALRM - 1));
        current->blocked = 0;
    }

    uint64_t flags = spin_lock_irqsave(&wq->lock);
    list_add_to_before(&wq->head, &current->io_wait_node);
    current->state = TASK_INTERRUPTIBLE;
    spin_unlock_irqrestore(&wq->lock, flags);

    if (g_wq_mode == WQ_REAL &&
        wh_arm_hook_mode == WH_ARM_HOOK_AFTER_ENQUEUE && !wh_arm_hook_fired) {
        wh_arm_hook_fired = true;
        /* Producer wakes between ARM and schedule: dequeues us and
         * sets TASK_RUNNING.  Data is NOT pushed yet — the schedule
         * mock pushes it — so the post-ARM re-scan still reports
         * not-ready and we proceed to schedule() as RUNNING. */
        wait_queue_wake_all(wq);
    }
}

void wait_queue_disarm(void)
{
    if (!list_is_empty(&current->io_wait_node))
        list_del_init(&current->io_wait_node);
    current->state = TASK_RUNNING;
}

void wait_queue_disarm_wq(wait_queue_t *wq)
{
    wh_disarm_wq_call_count++;
    wh_last_disarm_wq = wq;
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
    if (g_wq_mode != WQ_REAL)
        return;
    wait_queue_arm(wq);
    schedule();
    wait_queue_disarm_wq(wq);
}

void schedule(void)
{
    switch (g_sched_mode) {
    case SCHED_PR:
        pr_schedule_calls++;
        jiffies += pr_schedule_jiffies_step;
        break;
    case SCHED_WH:
        wh_schedule_call_count++;
        wh_schedule_entry_state = current->state;
        if (wh_schedule_push_byte) {
            /* Producer's data lands while we are inside schedule (i.e.
             * the wake fired before schedule was entered and the write
             * became visible only now). */
            wh_mock_pipe_push_byte('W');
        }
        if (wh_schedule_wake_hook_enabled && wh_current_pt_for_wake_hook)
            wait_queue_wake_one(&wh_current_pt_for_wake_hook->wq);
        if (wh_schedule_jiffies_bump_enabled)
            jiffies += 1;
        break;
    case SCHED_PC:
        pc_schedule_calls++;
        jiffies += 1;      /* let a finite timeout expire */
        break;
    case SCHED_OFF:
    default:
        break;
    }
}

/* User copy with fault injection (capacity group).  Flags default to
 * 0 — a plain memcpy — so this strong definition also covers the
 * groups that relied on poll_clocksource_stub.c's weak memcpy stub. */
ssize_t copy_from_user_ft_res(void *dst, const void *src, size_t n,
                              void (*on_fault)(void *), void *arg)
{
    (void)on_fault; (void)arg;
    if (g_copy_from_fail)
        return -EFAULT;
    memcpy(dst, src, n);
    return (ssize_t)n;
}

ssize_t copy_to_user_ft_res(void *dst, const void *src, size_t n,
                            void (*on_fault)(void *), void *arg)
{
    (void)on_fault; (void)arg;
    if (g_copy_to_fail)
        return -EFAULT;
    memcpy(dst, src, n);
    return (ssize_t)n;
}

/* Generic VFS node read: the requested group scripts it for the
 * fd_read errno contracts; the devfs group counts it and always
 * returns -EIO (the bridge must never reach it). */
int vfs_read(struct vfs_node *node, uint64_t offset,
             uint64_t size, void *buffer)
{
    if (g_vfs_read_mode == VFS_READ_COUNT_EIO) {
        (void)node; (void)offset; (void)size; (void)buffer;
        di_vfs_read_calls++;
        return -EIO;
    }
    (void)node; (void)offset;
    if (pr_vfs_read_seq_idx >= pr_vfs_read_seq_len) {
        // Runaway mock: never expect more steps than scripted.
        return -EIO;
    }
    struct fd_read_step s = pr_vfs_read_seq[pr_vfs_read_seq_idx++];
    if (s.ret > 0 && buffer && s.written > 0) {
        size_t copy = s.written < size ? s.written : size;
        memset(buffer, 0x42, copy);
    }
    return (int)s.ret;
}

struct vfs_node *vfs_node_get(struct vfs_node *node)
{
    if (node) __sync_add_and_fetch(&node->refcount, 1);
    return node;
}

void vfs_node_put(struct vfs_node *node)
{
    if (!node) return;
    if (__sync_sub_and_fetch(&node->refcount, 1) == 0) {
        if (node->name) free(node->name);
        free(node);
    }
}

int block_device_read(struct block_device *dev, uint64_t lba, uint32_t count, void *buf)
{
    (void)dev; (void)lba; (void)count; (void)buf;
    return -EIO;
}

int block_device_write(struct block_device *dev, uint64_t lba, uint32_t count, const void *buf)
{
    (void)dev; (void)lba; (void)count; (void)buf;
    return -EIO;
}

// ── lwIP stubs (required because fd_read's FD_SOCKET branch
// is reachable via the linker once fd_read is called from the
// test).  These are no-ops because none of the fd_read tests
// exercise the socket path; they exist purely to satisfy the
// linker (and override the weak pair in poll_vfs_stubs.c).
// ─────────────────────────────────────────────────────────────
err_t netconn_delete(struct netconn *conn)         { (void)conn; return ERR_OK; }
err_t netconn_recv(struct netconn *conn, struct netbuf **buf)
                                                   { (void)conn; (void)buf; return ERR_CLSD; }
err_t netconn_write(struct netconn *conn, const void *data, size_t size, u8_t flags)
                                                   { (void)conn; (void)data; (void)size; (void)flags; return ERR_OK; }
err_t netconn_write_partly(struct netconn *conn, const void *data, size_t size,
                           u8_t flags, size_t *bytes_written)
                                                   { (void)conn; (void)data; (void)size; (void)flags; if (bytes_written) *bytes_written = size; return ERR_OK; }
void netbuf_data(struct netbuf *buf, void **data, uint16_t *len)
                                                   { (void)buf; if (data) *data = NULL; if (len) *len = 0; }
int netbuf_next(struct netbuf *buf)                { (void)buf; return -1; }
void netbuf_delete(struct netbuf *buf)             { (void)buf; }

// syscall_check_user_range is already provided by poll_clocksource_stub.c
// (linked into the elf via POLL_PRODUCTION_OBJS).  Do NOT redefine it here.

/* ── Case registration ────────────────────────────────────────
 * Section order matches the four merged sources:
 *   pr_ = test_poll_requested, wh_ = test_poll_waitqueue_handshake,
 *   pc_ = test_poll_capacity, di_ = test_devfs_input_dispatch. */

HOST_CASE(HOSTTEST_SUITE_ID, test_direction_policy, pr_reset_runtime, test_direction_policy, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_requested_registration_policy, pr_reset_runtime, test_requested_registration_policy, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_real_pty_two_direction_registration_wake_and_cleanup, pr_reset_runtime, test_real_pty_two_direction_registration_wake_and_cleanup, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_cleanup_waits_for_detached_entry_wake, pr_reset_runtime, test_cleanup_waits_for_detached_entry_wake, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_real_tty_and_default_devfs_paths, pr_reset_runtime, test_real_tty_and_default_devfs_paths, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_poll_table_allocation_bounds, pr_reset_runtime, test_poll_table_allocation_bounds, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_real_poll_and_select_allocate_two_slots_per_fd, pr_reset_runtime, test_real_poll_and_select_allocate_two_slots_per_fd, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_fd_read_eagain_propagates_errno, pr_reset_runtime, test_fd_read_eagain_propagates_errno, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_fd_read_einval_propagates_errno, pr_reset_runtime, test_fd_read_einval_propagates_errno, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_fd_read_eof_returns_zero, pr_reset_runtime, test_fd_read_eof_returns_zero, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_fd_read_success_then_errno_returns_short, pr_reset_runtime, test_fd_read_success_then_errno_returns_short, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_fd_read_success_then_eof_returns_short, pr_reset_runtime, test_fd_read_success_then_eof_returns_short, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_fd_read_vfs_path_same_contract, pr_reset_runtime, test_fd_read_vfs_path_same_contract, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_select_ignores_unmonitored_closed_and_hup_fds, pr_reset_runtime, test_select_ignores_unmonitored_closed_and_hup_fds, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_select_monitored_closed_fd_returns_ebadf, pr_reset_runtime, test_select_monitored_closed_fd_returns_ebadf, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_select_reverse_mapping_respects_requested_sets, pr_reset_runtime, test_select_reverse_mapping_respects_requested_sets, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_arm_then_wake_one_makes_running_and_unlinks_node, wh_reset_runtime, test_arm_then_wake_one_makes_running_and_unlinks_node, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_disarm_when_already_removed_is_noop, wh_reset_runtime, test_disarm_when_already_removed_is_noop, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_arm_under_lock_does_not_lose_wake_within_window, wh_reset_runtime, test_arm_under_lock_does_not_lose_wake_within_window, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_poll_immediate_ready_no_schedule_no_residue, wh_reset_runtime, test_poll_immediate_ready_no_schedule_no_residue, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_poll_nonblocking_timeout_zero_returns_zero_no_schedule, wh_reset_runtime, test_poll_nonblocking_timeout_zero_returns_zero_no_schedule, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_poll_signal_returns_eintr_no_schedule_no_residue, wh_reset_runtime, test_poll_signal_returns_eintr_no_schedule_no_residue, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_poll_finite_timeout_no_ready_returns_zero_no_residue, wh_reset_runtime, test_poll_finite_timeout_no_ready_returns_zero_no_residue, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_poll_wake_during_schedule_resolves_cleanly, wh_reset_runtime, test_poll_wake_during_schedule_resolves_cleanly, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_poll_wake_between_scan1_and_arm_is_not_lost, wh_reset_runtime, test_poll_wake_between_scan1_and_arm_is_not_lost, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_poll_wake_between_arm_and_schedule_no_resleep, wh_reset_runtime, test_poll_wake_between_arm_and_schedule_no_resleep, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_poll_nfds_zero_eventually_unregisters_tmo, wh_reset_runtime, test_poll_nfds_zero_eventually_unregisters_tmo, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_poll_admits_the_soft_limit_and_refuses_one_more, pc_reset_runtime, test_poll_admits_the_soft_limit_and_refuses_one_more, NULL);
#if CAPACITY >= 64
HOST_CASE(HOSTTEST_SUITE_ID, test_nofile64_admits_17_and_32_descriptors, pc_reset_runtime, test_nofile64_admits_17_and_32_descriptors, NULL);
#endif
HOST_CASE(HOSTTEST_SUITE_ID, test_poll_rejects_a_null_array_before_the_count_check, pc_reset_runtime, test_poll_rejects_a_null_array_before_the_count_check, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_poll_zero_descriptors_allocates_no_pollfd_copy, pc_reset_runtime, test_poll_zero_descriptors_allocates_no_pollfd_copy, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_every_descriptor_registers_two_wait_entries, pc_reset_runtime, test_every_descriptor_registers_two_wait_entries, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_duplicate_descriptors_are_charged_per_entry, pc_reset_runtime, test_duplicate_descriptors_are_charged_per_entry, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_poll_heap_allocates_both_buffers, pc_reset_runtime, test_poll_heap_allocates_both_buffers, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_wait_entry_shortfall_returns_enomem_without_sleeping, pc_reset_runtime, test_wait_entry_shortfall_returns_enomem_without_sleeping, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_data_at_the_last_descriptor_wins_over_a_signal, pc_reset_runtime, test_data_at_the_last_descriptor_wins_over_a_signal, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_every_kmalloc_failure_leaves_no_residue, pc_reset_runtime, test_every_kmalloc_failure_leaves_no_residue, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_input_copy_failure_leaves_no_residue, pc_reset_runtime, test_input_copy_failure_leaves_no_residue, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_output_copy_failure_leaves_no_residue, pc_reset_runtime, test_output_copy_failure_leaves_no_residue, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_poll_wait_capacity_helper, pc_reset_runtime, test_poll_wait_capacity_helper, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_file_identity_reaches_device, di_setup, test_file_identity_reaches_device, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_legacy_fallback, di_setup, test_legacy_fallback, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_invalid_node, di_setup, test_invalid_node, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_file_read_uses_bounce, di_setup, test_file_read_uses_bounce, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_read_file_error_propagates, di_setup, test_read_file_error_propagates, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_poll_file_zero_is_not_always_ready, di_setup, test_poll_file_zero_is_not_always_ready, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_invalid_path_never_touches_the_device, di_setup, test_invalid_path_never_touches_the_device, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
