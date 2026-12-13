/* @os01-test
 * id: test_unix_socket
 * layer: host
 * subsystem: fs
 * timing: strict
 * tier: pr
 * link: unix-socket
 */
/*
 * test_unix_socket.c — white-box unit & timing tests for kernel/fs/unix_socket.c
 *
 * Covers:
 *   - socketpair byte-stream timing windows (SHUT_RD during copy, EFAULT
 *     non-consumption, poll owner refcount, peer-close HUP/ERR, blocking
 *     waitqueue enqueue);
 *   - named AF_UNIX SOCK_STREAM lifecycle (socket/bind/listen/connect/accept/
 *     getsockname/getpeername/unlink/rebind/zero-leak close);
 *   - SO_PEERCRED for socketpair and named connect/accept (distinct PIDs)
 *     plus error cases;
 *   - MSG_DONTWAIT, MSG_NOSIGNAL, and SIGPIPE delivery;
 *   - path normalization, VFS parent validation (ENOENT/ENOTDIR/orphaned/
 *     existing target) with vfs_node_put refcount verification;
 *   - backlog exhaustion, nonblocking accept, listening close draining
 *     queued clients with POLLHUP, self-connect, and zero unix_sock leaks.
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
#include <fs/vfs.h>
#include <fs/unix_socket.h>
#include <uapi/sockaddr.h>
#include <uapi/time.h>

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
    fake_fd_install_runtime_reset();
    unix_bind_table_reset_for_test();
    memset(&g_task, 0, sizeof(g_task));
    g_task.pid = 42;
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

static void make_sun(struct sockaddr_un *sun, const char *path, uint32_t *len_out)
{
    memset(sun, 0, sizeof(*sun));
    sun->sun_family = AF_UNIX;
    size_t n = strlen(path);
    assert_true(n < sizeof(sun->sun_path));
    memcpy(sun->sun_path, path, n + 1);
    if (len_out)
        *len_out = (uint32_t)(offsetof(struct sockaddr_un, sun_path) + n + 1);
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
    assert_eq(0, unix_sock_live_count_for_test());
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
    assert_eq(0, unix_sock_live_count_for_test());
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
    assert_eq(0, unix_sock_live_count_for_test());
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
    assert_eq(0, unix_sock_live_count_for_test());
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
    assert_eq(0, unix_sock_live_count_for_test());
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
    uint32_t filled = 0;
    while (filled < UNIX_RING_SIZE) {
        int64_t n = fd_write(writer, chunk, sizeof(chunk));
        if (n == -EAGAIN)
            break;
        assert_true(n > 0);
        filled += (uint32_t)n;
    }
    assert_eq(UNIX_RING_SIZE, filled);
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
    assert_eq(0, unix_sock_live_count_for_test());
}

/* ── 5. Named AF_UNIX lifecycle, getsockname/getpeername, SO_PEERCRED ── */
TEST_FUNC(test_unix_named_lifecycle_and_peercred)
{
    files_t *fs = new_table();
    g_task.pid = 202;

    int lfd = (int)do_unix_socket(1 /* SOCK_STREAM */, 0);
    assert_true(lfd >= 0);
    file_t *lf = pair_file(fs, lfd);

    /* Unconnected socket SO_PEERCRED -> -ENOTCONN */
    struct os01_ucred cred;
    uint32_t clen = sizeof(cred);
    assert_eq(-ENOTCONN, unix_socket_getsockopt(lf, SOL_SOCKET, SO_PEERCRED,
                                                &cred, &clen));

    struct sockaddr_un addr;
    uint32_t alen = 0;
    make_sun(&addr, "/tmp//./sub/../gui.sock", &alen);
    assert_eq(0, unix_socket_bind(lf, &addr, alen));
    assert_eq(0, fake_vfs_node_live_refs);

    /* Duplicate bind -> -EADDRINUSE */
    int lfd2 = (int)do_unix_socket(1, 0);
    assert_true(lfd2 >= 0);
    assert_eq(-EADDRINUSE, unix_socket_bind(pair_file(fs, lfd2), &addr, alen));
    fd_close(fs, lfd2);

    /* Connect before listen -> -ECONNREFUSED */
    int cfd0 = (int)do_unix_socket(1, 0);
    assert_true(cfd0 >= 0);
    struct sockaddr_un canonical;
    uint32_t can_len = 0;
    make_sun(&canonical, "/tmp/gui.sock", &can_len);
    assert_eq(-ECONNREFUSED, unix_socket_connect(pair_file(fs, cfd0),
                                                 &canonical, can_len));
    fd_close(fs, cfd0);

    assert_eq(0, unix_socket_listen(lf, 4));

    /* Self-connect on listener -> -EINVAL */
    assert_eq(-EINVAL, unix_socket_connect(lf, &canonical, can_len));

    /* Client connects under distinct PID */
    g_task.pid = 101;
    int cfd = (int)do_unix_socket(1, 0);
    assert_true(cfd >= 0);
    file_t *cf = pair_file(fs, cfd);
    assert_eq(0, unix_socket_connect(cf, &canonical, can_len));

    /* Listener poll reports POLLIN when accept_q non-empty */
    assert_true((lf->f_ops->poll(lf, POLLIN, NULL) & POLLIN) != 0);

    /* Server accepts under PID 202 */
    g_task.pid = 202;
    struct sockaddr_un peer_sun;
    uint32_t peer_len = 0;
    int afd = (int)unix_socket_accept(lf, &peer_sun, &peer_len);
    assert_true(afd >= 0);
    file_t *af = pair_file(fs, afd);

    /* Unnamed client -> peer_len == sizeof(uint16_t) */
    assert_eq((uint32_t)sizeof(uint16_t), peer_len);
    assert_eq((uint16_t)AF_UNIX, peer_sun.sun_family);

    /* Server accepted fd getsockname == "/tmp/gui.sock" */
    struct sockaddr_un sn;
    uint32_t sn_len = 0;
    assert_eq(0, unix_socket_getsockname(af, &sn, &sn_len));
    assert_eq((uint16_t)AF_UNIX, sn.sun_family);
    assert_eq(0, strcmp(sn.sun_path, "/tmp/gui.sock"));

    /* Client getpeername == "/tmp/gui.sock" */
    memset(&sn, 0, sizeof(sn));
    assert_eq(0, unix_socket_getpeername(cf, &sn, &sn_len));
    assert_eq(0, strcmp(sn.sun_path, "/tmp/gui.sock"));

    /* SO_PEERCRED: accepted fd sees client PID 101; client fd sees server PID 202 */
    clen = sizeof(cred);
    assert_eq(0, unix_socket_getsockopt(af, SOL_SOCKET, SO_PEERCRED, &cred, &clen));
    assert_eq((uint32_t)sizeof(cred), clen);
    assert_eq(101, cred.pid);
    assert_eq(0u, cred.uid);
    assert_eq(0u, cred.gid);

    clen = sizeof(cred);
    assert_eq(0, unix_socket_getsockopt(cf, SOL_SOCKET, SO_PEERCRED, &cred, &clen));
    assert_eq(202, cred.pid);

    /* Short optlen -> -EINVAL; setsockopt -> -ENOPROTOOPT */
    clen = 4;
    assert_eq(-EINVAL, unix_socket_getsockopt(cf, SOL_SOCKET, SO_PEERCRED, &cred, &clen));
    assert_eq(-ENOPROTOOPT, unix_socket_setsockopt(cf, SOL_SOCKET, SO_PEERCRED, &cred, sizeof(cred)));

    /* Bidirectional I/O */
    assert_eq(4, fd_write(cf, "ping", 4));
    char buf[8] = { 0 };
    assert_eq(4, fd_read(af, buf, 4));
    assert_eq(0, memcmp(buf, "ping", 4));
    assert_eq(4, fd_write(af, "pong", 4));
    memset(buf, 0, sizeof(buf));
    assert_eq(4, fd_read(cf, buf, 4));
    assert_eq(0, memcmp(buf, "pong", 4));

    /* Unlink removes binding and allows rebind; second unlink -> -ENOENT */
    assert_eq(0, unix_bind_unlink_path("/tmp/gui.sock", NULL));
    assert_eq(-ENOENT, unix_bind_unlink_path("/tmp/gui.sock", NULL));

    fd_close(fs, afd);
    fd_close(fs, cfd);
    fd_close(fs, lfd);
    assert_eq(0, unix_sock_live_count_for_test());
}

/* ── 6. MSG_DONTWAIT, MSG_NOSIGNAL, and SIGPIPE ───────────── */
TEST_FUNC(test_unix_msg_flags_and_sigpipe)
{
    files_t *fs = new_table();
    g_task.pid = 77;
    int sv[2];
    make_pair(fs, sv);
    file_t *a = pair_file(fs, sv[0]);

    /* SO_PEERCRED on socketpair reports creator PID */
    struct os01_ucred cred;
    uint32_t clen = sizeof(cred);
    assert_eq(0, unix_socket_getsockopt(a, SOL_SOCKET, SO_PEERCRED, &cred, &clen));
    assert_eq(77, cred.pid);

    /* MSG_DONTWAIT read on empty blocking socket -> -EAGAIN, no schedule */
    g_schedule_calls = 0;
    host_test_schedule_hook = read_producer_hook;
    char ch = 0;
    assert_eq(-EAGAIN, unix_read_flags(a, &ch, 1, MSG_DONTWAIT));
    assert_eq(0, g_schedule_calls);
    host_test_schedule_hook = NULL;

    /* Close peer B -> write to A without MSG_NOSIGNAL delivers SIGPIPE */
    fd_close(fs, sv[1]);
    assert_eq(0, fake_signal_calls);
    assert_eq(-EPIPE, unix_write_flags(a, "x", 1, 0));
    assert_eq(1, fake_signal_calls);
    assert_eq(77, fake_last_signal_pid);
    assert_eq(SIGPIPE, fake_last_signal_sig);

    /* Write with MSG_NOSIGNAL suppresses SIGPIPE */
    assert_eq(-EPIPE, unix_write_flags(a, "x", 1, MSG_NOSIGNAL));
    assert_eq(1, fake_signal_calls);

    fd_close(fs, sv[0]);
    assert_eq(0, unix_sock_live_count_for_test());
}

/* ── 7. VFS parent validation & refcount hygiene ──────────── */
static vfs_node_t g_mock_parent;
static vfs_node_t g_mock_existing;
static int g_vfs_mode;

static int vfs_bind_hook(int dirfd, const char *path, int flags,
                         vfs_node_t **out)
{
    (void)dirfd; (void)path;
    if (g_vfs_mode == 1) /* missing parent */
        return -ENOENT;
    if (g_vfs_mode == 2 && !(flags & LOOKUP_NOFOLLOW)) {
        memset(&g_mock_parent, 0, sizeof(g_mock_parent));
        g_mock_parent.type = VFS_FILE;
        fake_vfs_node_live_refs++;
        *out = &g_mock_parent;
        return 0;
    }
    if (g_vfs_mode == 3 && !(flags & LOOKUP_NOFOLLOW)) {
        memset(&g_mock_parent, 0, sizeof(g_mock_parent));
        g_mock_parent.type = VFS_DIR;
        g_mock_parent.node_flags = VFS_NODE_ORPHANED;
        fake_vfs_node_live_refs++;
        *out = &g_mock_parent;
        return 0;
    }
    if (g_vfs_mode == 4) {
        if (!(flags & LOOKUP_NOFOLLOW)) {
            memset(&g_mock_parent, 0, sizeof(g_mock_parent));
            g_mock_parent.type = VFS_DIR;
            fake_vfs_node_live_refs++;
            *out = &g_mock_parent;
            return 0;
        }
        memset(&g_mock_existing, 0, sizeof(g_mock_existing));
        g_mock_existing.type = VFS_FILE;
        fake_vfs_node_live_refs++;
        *out = &g_mock_existing;
        return 0;
    }
    return -ENOENT;
}

TEST_FUNC(test_unix_bind_vfs_validation_and_invalid_paths)
{
    files_t *fs = new_table();
    int sfd = (int)do_unix_socket(1, 0);
    assert_true(sfd >= 0);
    file_t *sf = pair_file(fs, sfd);

    /* Invalid addresses: wrong family, empty path, abstract namespace */
    struct sockaddr_un bad;
    memset(&bad, 0, sizeof(bad));
    bad.sun_family = AF_INET;
    assert_eq(-EAFNOSUPPORT, unix_socket_bind(sf, &bad, sizeof(bad)));

    memset(&bad, 0, sizeof(bad));
    bad.sun_family = AF_UNIX;
    assert_eq(-EINVAL, unix_socket_bind(sf, &bad, (uint32_t)sizeof(uint16_t)));
    bad.sun_path[1] = 'x'; /* abstract namespace */
    assert_eq(-EINVAL, unix_socket_bind(sf, &bad, (uint32_t)(sizeof(uint16_t) + 2)));

    struct sockaddr_un addr;
    uint32_t alen = 0;
    make_sun(&addr, "/tmp/test.sock", &alen);

    fake_vfs_lookup_hook = vfs_bind_hook;

    g_vfs_mode = 1; /* missing parent */
    assert_eq(-ENOENT, unix_socket_bind(sf, &addr, alen));
    assert_eq(0, fake_vfs_node_live_refs);

    g_vfs_mode = 2; /* parent is VFS_FILE */
    assert_eq(-ENOTDIR, unix_socket_bind(sf, &addr, alen));
    assert_eq(0, fake_vfs_node_live_refs);

    g_vfs_mode = 3; /* orphaned parent dir */
    assert_eq(-ENOENT, unix_socket_bind(sf, &addr, alen));
    assert_eq(0, fake_vfs_node_live_refs);

    g_vfs_mode = 4; /* target already exists in VFS */
    assert_eq(-EADDRINUSE, unix_socket_bind(sf, &addr, alen));
    assert_eq(0, fake_vfs_node_live_refs);

    fake_vfs_lookup_hook = NULL;
    fd_close(fs, sfd);
    assert_eq(0, unix_sock_live_count_for_test());
}

/* ── 8. Backlog full, nonblocking accept, listener close drain ── */
TEST_FUNC(test_unix_backlog_and_listener_close_drain)
{
    files_t *fs = new_table();
    int lfd = (int)do_unix_socket(1 | SOCK_NONBLOCK, 0);
    assert_true(lfd >= 0);
    file_t *lf = pair_file(fs, lfd);

    struct sockaddr_un addr;
    uint32_t alen = 0;
    make_sun(&addr, "/tmp/bl.sock", &alen);
    assert_eq(0, unix_socket_bind(lf, &addr, alen));
    assert_eq(0, unix_socket_listen(lf, 2));

    /* Nonblocking accept with empty queue -> -EAGAIN */
    assert_eq(-EAGAIN, unix_socket_accept(lf, NULL, NULL));

    /* Connect 2 clients (fills backlog=2), 3rd -> -EAGAIN */
    int c1 = (int)do_unix_socket(1, 0);
    int c2 = (int)do_unix_socket(1, 0);
    int c3 = (int)do_unix_socket(1, 0);
    assert_eq(0, unix_socket_connect(pair_file(fs, c1), &addr, alen));
    assert_eq(0, unix_socket_connect(pair_file(fs, c2), &addr, alen));
    assert_eq(-EAGAIN, unix_socket_connect(pair_file(fs, c3), &addr, alen));
    fd_close(fs, c3);

    /* Close listener without accepting: queued clients must see POLLHUP|POLLERR */
    fd_close(fs, lfd);
    uint32_t m1 = pair_file(fs, c1)->f_ops->poll(pair_file(fs, c1), 0, NULL);
    uint32_t m2 = pair_file(fs, c2)->f_ops->poll(pair_file(fs, c2), 0, NULL);
    assert_true((m1 & (POLLHUP | POLLERR)) == (POLLHUP | POLLERR));
    assert_true((m2 & (POLLHUP | POLLERR)) == (POLLHUP | POLLERR));

    fd_close(fs, c1);
    fd_close(fs, c2);
    assert_eq(0, unix_sock_live_count_for_test());
}

/* ── Registration ─────────────────────────────────────────── */

TEST_LIST_BEGIN
    TEST_ENTRY(test_unix_socket_read_shut_rd_commits),
    TEST_ENTRY(test_unix_socket_read_fault_does_not_consume),
    TEST_ENTRY(test_unix_socket_poll_owner_lifetime),
    TEST_ENTRY(test_unix_socket_poll_wakes_on_peer_close),
    TEST_ENTRY(test_unix_socket_blocking_read_enqueues),
    TEST_ENTRY(test_unix_socket_blocking_write_enqueues),
    TEST_ENTRY(test_unix_named_lifecycle_and_peercred),
    TEST_ENTRY(test_unix_msg_flags_and_sigpipe),
    TEST_ENTRY(test_unix_bind_vfs_validation_and_invalid_paths),
    TEST_ENTRY(test_unix_backlog_and_listener_close_drain),
TEST_LIST_END

int main(void)
{
    RUN_ALL_TESTS();
    TEST_RESULTS();
    return __test_stats.failed ? 1 : 0;
}
