/* @os01-test
 * id: test_unix_socket
 * layer: host
 * subsystem: fs
 * timing: strict
 * tier: pr
 * link: unix-socket
 */
/*
 * test_unix_socket.c — white-box timing tests for kernel/fs/unix_socket.c
 *
 * The guest systest cases prove the byte-stream behavior end to end; the
 * windows they cannot hit deterministically are pinned here with the
 * fd-installation runtime:
 *   - SHUT_RD lands between the read's reservation and the user copy;
 *   - a faulted user copy consumes nothing;
 *   - poll registers one entry per direction even with events == 0, and
 *     the entry keeps a file reference after the producer detaches it;
 *   - a blocking read/write really enqueues before schedule() re-enters
 *     the peer (the test_poll_waitqueue_handshake hook pattern).
 */
#include "test_framework.h"

#include <errno.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#include <sched/task.h>
#include <sched/resource.h>
#include <fs/file.h>
#include <fs/poll.h>
#include <fs/unix_socket.h>
#include <uapi/sockaddr.h>

/* Mock current task (the production task_t, like test_nofile_limits). */
static task_t g_task;
task_t *host_test_current = &g_task;
mm_t init_mm;
thread_t init_thread;

/* Strong override of the weak hook in hosttests/mock/fd_install_stubs.c. */
void (*host_test_schedule_hook)(void) = NULL;

/* ── Controllable uaccess ─────────────────────────────────── */
static bool g_fault_copy_to_once;
static bool g_fault_copy_to;
static void (*g_copy_to_hook)(void);

ssize_t copy_to_user_ft_res(void *dst, const void *src, size_t n,
                            void (*on_fault)(void *), void *arg)
{
    (void)on_fault; (void)arg;
    if (g_fault_copy_to_once) {
        g_fault_copy_to_once = false;
        return -EFAULT;
    }
    if (!dst || g_fault_copy_to)
        return -EFAULT;
    if (g_copy_to_hook) {
        void (*hook)(void) = g_copy_to_hook;
        g_copy_to_hook = NULL;
        hook();
    }
    memcpy(dst, src, n);
    return (ssize_t)n;
}

ssize_t copy_from_user_ft_res(void *dst, const void *src, size_t n,
                              void (*on_fault)(void *), void *arg)
{
    (void)on_fault; (void)arg;
    if (!src)
        return -EFAULT;
    memcpy(dst, src, n);
    return (ssize_t)n;
}

bool syscall_check_user_range(uint64_t addr, uint64_t size, bool writable)
{
    (void)size; (void)writable;
    return addr != 0;
}

/* ── Fixture helpers ──────────────────────────────────────── */

static files_t *new_table(void)
{
    files_t *fs = files_alloc();
    assert_not_null(fs);
    task_nofile_init(&g_task);
    g_task.files = fs;
    return fs;
}

static void make_pair(files_t *fs, int sv[2])
{
    sv[0] = sv[1] = -1;
    assert_eq(0, do_unix_socketpair(AF_UNIX, 0, 0, sv));
    assert_true(sv[0] >= 0 && sv[1] >= 0);
    assert_eq((int)FD_UNIX_SOCKET, (int)fs->fd[sv[0]]->type);
}

static file_t *pair_file(files_t *fs, int fd)
{
    file_t *f = fs->fd[fd];
    assert_not_null(f);
    assert_eq((int)FD_UNIX_SOCKET, (int)f->type);
    return f;
}

/* ── 1. SHUT_RD between reservation and user copy ─────────── */
static file_t *g_shut_file;

static void shut_rd_in_copy_hook(void)
{
    assert_eq(0, unix_socket_shutdown(g_shut_file, SHUT_RD));
}

TEST_FUNC(test_unix_socket_read_shut_rd_commits)
{
    files_t *fs = new_table();
    int sv[2];
    make_pair(fs, sv);
    file_t *reader = pair_file(fs, sv[0]);
    file_t *writer = pair_file(fs, sv[1]);

    assert_eq(3, fd_write(writer, "abc", 3));

    /* The reserved read must still commit after SHUT_RD; only the NEXT
     * read observes the shutdown. */
    g_shut_file = reader;
    g_copy_to_hook = shut_rd_in_copy_hook;
    char buf[4] = { 0 };
    assert_eq(3, fd_read(reader, buf, 3));
    assert_eq(0, memcmp(buf, "abc", 3));
    assert_eq(0, fd_read(reader, buf, 3));

    fd_close(fs, sv[0]);
    fd_close(fs, sv[1]);
}

/* ── 2. A faulted user copy consumes nothing ──────────────── */
TEST_FUNC(test_unix_socket_read_fault_does_not_consume)
{
    files_t *fs = new_table();
    int sv[2];
    make_pair(fs, sv);
    file_t *reader = pair_file(fs, sv[0]);
    file_t *writer = pair_file(fs, sv[1]);

    assert_eq(3, fd_write(writer, "xyz", 3));

    char buf[4] = { 0 };
    g_fault_copy_to_once = true;
    assert_eq(-EFAULT, fd_read(reader, buf, 3));
    assert_eq(3, fd_read(reader, buf, 3));
    assert_eq(0, memcmp(buf, "xyz", 3));

    fd_close(fs, sv[0]);
    fd_close(fs, sv[1]);
}

/* ── 3. poll entries, owner lifetime and terminal wake ────── */
TEST_FUNC(test_unix_socket_poll_owner_lifetime)
{
    files_t *fs = new_table();
    int sv[2];
    make_pair(fs, sv);
    file_t *reader = pair_file(fs, sv[0]);
    file_t *writer = pair_file(fs, sv[1]);

    poll_table_t pt;
    assert_eq(0, poll_table_setup(&pt, 8));

    uint32_t base = reader->refcount;

    /* events == 0: both directions are registered anyway so HUP/ERR can
     * terminate the wait. */
    uint32_t mask = reader->f_ops->poll(reader, 0, &pt);
    assert_true((mask & POLLOUT) != 0);
    assert_false((mask & POLLIN) != 0);
    assert_eq(2, pt.nent);
    assert_eq(base + 2, reader->refcount);

    /* The producer detaches the read-side node and cascades the wake;
     * the owner reference outlives the list membership. */
    assert_eq(1, fd_write(writer, "z", 1));
    assert_eq(2, pt.nent);
    assert_eq(base + 2, reader->refcount);

    poll_table_cleanup(&pt);
    assert_eq(base, reader->refcount);
    poll_table_destroy(&pt);

    fd_close(fs, sv[0]);
    fd_close(fs, sv[1]);
}

TEST_FUNC(test_unix_socket_poll_wakes_on_peer_close)
{
    files_t *fs = new_table();
    int sv[2];
    make_pair(fs, sv);
    file_t *reader = pair_file(fs, sv[0]);
    file_t *writer = pair_file(fs, sv[1]);

    poll_table_t pt;
    assert_eq(0, poll_table_setup(&pt, 8));
    uint32_t before = reader->f_ops->poll(reader, 0, &pt);
    assert_eq(0, before & (POLLHUP | POLLERR));
    assert_eq(2, pt.nent);

    /* Peer closes both directions: the registered read+write nodes are
     * detached by the wake paths before cleanup ever runs. */
    assert_eq(0, unix_socket_shutdown(writer, SHUT_RDWR));
    assert_true(list_is_empty(&pt.entries[0].node));
    assert_true(list_is_empty(&pt.entries[1].node));

    uint32_t after = reader->f_ops->poll(reader, 0, NULL);
    assert_true((after & POLLIN) != 0);     /* EOF */
    assert_true((after & POLLERR) != 0);    /* peer stopped receiving */
    assert_true((after & POLLHUP) != 0);    /* both directions dead */

    poll_table_destroy(&pt);
    fd_close(fs, sv[0]);
    fd_close(fs, sv[1]);
}

/* ── 4. Blocking waits enqueue before schedule() ──────────── */
static file_t *g_producer;
static bool g_saw_queued;
static int g_schedule_calls;

static void read_producer_hook(void)
{
    g_schedule_calls++;
    g_saw_queued = !list_is_empty(&current->io_wait_node) &&
                   current->state == TASK_INTERRUPTIBLE;
    assert_eq(1, fd_write(g_producer, "R", 1));
}

TEST_FUNC(test_unix_socket_blocking_read_enqueues)
{
    files_t *fs = new_table();
    int sv[2];
    make_pair(fs, sv);
    file_t *reader = pair_file(fs, sv[0]);
    g_producer = pair_file(fs, sv[1]);

    g_saw_queued = false;
    g_schedule_calls = 0;
    host_test_schedule_hook = read_producer_hook;

    char c = 0;
    assert_eq(1, fd_read(reader, &c, 1));
    assert_eq('R', c);
    assert_true(g_saw_queued);
    assert_eq(1, g_schedule_calls);

    host_test_schedule_hook = NULL;
    fd_close(fs, sv[0]);
    fd_close(fs, sv[1]);
}

static file_t *g_drain_file;
static int (*g_drain_fn)(void);

static int drain_one_byte(void)
{
    char tmp;
    return (int)fd_read(g_drain_file, &tmp, 1);
}

static void write_drain_hook(void)
{
    g_schedule_calls++;
    g_saw_queued = !list_is_empty(&current->io_wait_node) &&
                   current->state == TASK_INTERRUPTIBLE;
    assert_eq(1, g_drain_fn());
}

TEST_FUNC(test_unix_socket_blocking_write_enqueues)
{
    files_t *fs = new_table();
    int sv[2];
    make_pair(fs, sv);
    file_t *writer = pair_file(fs, sv[1]);
    g_drain_file = pair_file(fs, sv[0]);

    /* Fill the send direction, then switch to blocking. */
    writer->flags |= O_NONBLOCK;
    char chunk[512];
    memset(chunk, 'F', sizeof(chunk));
    int filled = 0;
    while (filled < UNIX_RING_SIZE) {
        int64_t n = fd_write(writer, chunk, sizeof(chunk));
        if (n == -EAGAIN)
            break;
        assert_true(n > 0);
        filled += (int)n;
    }
    assert_eq((int)UNIX_RING_SIZE, filled);
    writer->flags &= ~O_NONBLOCK;

    g_saw_queued = false;
    g_schedule_calls = 0;
    g_drain_fn = drain_one_byte;
    host_test_schedule_hook = write_drain_hook;

    char b = 'B';
    assert_eq(1, fd_write(writer, &b, 1));
    assert_true(g_saw_queued);
    assert_eq(1, g_schedule_calls);

    host_test_schedule_hook = NULL;
    fd_close(fs, sv[0]);
    fd_close(fs, sv[1]);
}

/* ── Registration ─────────────────────────────────────────── */

TEST_LIST_BEGIN
    TEST_ENTRY(test_unix_socket_read_shut_rd_commits),
    TEST_ENTRY(test_unix_socket_read_fault_does_not_consume),
    TEST_ENTRY(test_unix_socket_poll_owner_lifetime),
    TEST_ENTRY(test_unix_socket_poll_wakes_on_peer_close),
    TEST_ENTRY(test_unix_socket_blocking_read_enqueues),
    TEST_ENTRY(test_unix_socket_blocking_write_enqueues),
TEST_LIST_END

int main(void)
{
    RUN_ALL_TESTS();
    TEST_RESULTS();
    return __test_stats.failed ? 1 : 0;
}
