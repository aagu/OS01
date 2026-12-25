/* @os01-test
 * id: test_conc_unix_socket
 * layer: host
 * subsystem: ipc
 * timing: strict
 * tier: pr
 * link: conc-unix-socket
 * framework: none
 * scenarios: [ipc.conc.unix_socket]
 */

#include "test_framework.h"

#include <errno.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <stddef.h>

#include <sched/task.h>
#include <sched/resource.h>
#include <fs/file.h>
#include <fs/poll.h>
#include <fs/vfs.h>
#include <fs/unix_socket.h>
#include <uapi/sockaddr.h>
#include <uapi/time.h>
#include <sync/conc_point.h>
#include "det_sched.h"

/* Production task_t pointers switched by det_sched switch_hook. */
static task_t g_setup_task;
task_t *host_test_current = &g_setup_task;
mm_t init_mm;
thread_t init_thread;

/* Strong override of weak schedule hook in fd_install_stubs.c. */
void (*host_test_schedule_hook)(void) = det_sched_sleep;

/* Linker --wrap=task_wake bridge so production wait.c wakes fibers in det_sched. */
extern void __real_task_wake(struct task_struct *t);
void __wrap_task_wake(struct task_struct *t)
{
    __real_task_wake(t);
    det_sched_wake(t);
}

static void unix_switch_hook(void *task_obj)
{
    host_test_current = (task_t *)task_obj;
}

/* ── Minimal uaccess stubs required by unix_socket.c ────────────────────── */

ssize_t copy_to_user_ft_res(void *dst, const void *src, size_t n,
                            void (*on_fault)(void *), void *arg)
{
    (void)on_fault;
    (void)arg;
    if (!dst) {
        return -EFAULT;
    }
    memcpy(dst, src, n);
    return (ssize_t)n;
}

ssize_t copy_from_user_ft_res(void *dst, const void *src, size_t n,
                              void (*on_fault)(void *), void *arg)
{
    (void)on_fault;
    (void)arg;
    if (!src) {
        return -EFAULT;
    }
    memcpy(dst, src, n);
    return (ssize_t)n;
}

bool syscall_check_user_range(uint64_t addr, uint64_t size, bool writable)
{
    (void)size;
    (void)writable;
    return addr != 0;
}

/* ── Helpers ────────────────────────────────────────────────────────────── */

static void init_unix_task(task_t *t, int64_t pid, files_t *fs)
{
    memset(t, 0, sizeof(*t));
    t->pid = pid;
    t->state = TASK_RUNNING;
    list_init(&t->io_wait_node);
    task_nofile_init(t);
    t->files = fs;
}

static void make_sun(struct sockaddr_un *sun, const char *path, uint32_t *len_out)
{
    memset(sun, 0, sizeof(*sun));
    sun->sun_family = AF_UNIX;
    size_t n = strlen(path);
    memcpy(sun->sun_path, path, n + 1);
    if (len_out) {
        *len_out = (uint32_t)(offsetof(struct sockaddr_un, sun_path) + n + 1);
    }
}

/* ── 1. Socketpair blocking recv vs write + SHUT_WR (DFS) ───────────────── */

typedef struct {
    files_t *fs;
    int      sv[2];
    file_t  *f0;
    file_t  *f1;
    task_t   tasks[2];
    char     rx[16];
    int64_t  rx_n;
    int64_t  tx_n;
    int64_t  shut_rc;
} unix_pair_ctx_t;

static void unix_reader_fn(void *arg)
{
    unix_pair_ctx_t *ctx = (unix_pair_ctx_t *)arg;
    ctx->rx_n = unix_read_flags(ctx->f0, ctx->rx, sizeof(ctx->rx), 0);
}

static void unix_writer_fn(void *arg)
{
    unix_pair_ctx_t *ctx = (unix_pair_ctx_t *)arg;
    static const char msg[] = "ver3-ipc";
    ctx->tx_n = unix_write_flags(ctx->f1, msg, sizeof(msg) - 1, 0);
    CONC_SCHED_POINT("unix_writer_pre_shutdown");
    ctx->shut_rc = unix_socket_shutdown(ctx->f1, SHUT_WR);
}

static void unix_pair_setup(void *vctx)
{
    unix_pair_ctx_t *ctx = (unix_pair_ctx_t *)vctx;
    memset(ctx, 0, sizeof(*ctx));
    fake_fd_install_runtime_reset();
    unix_bind_table_reset_for_test();

    ctx->fs = files_alloc();
    init_unix_task(&g_setup_task, 800, ctx->fs);
    host_test_current = &g_setup_task;

    ctx->sv[0] = ctx->sv[1] = -1;
    (void)do_unix_socketpair(AF_UNIX, 0, 0, ctx->sv);
    ctx->f0 = ctx->fs->fd[ctx->sv[0]];
    ctx->f1 = ctx->fs->fd[ctx->sv[1]];

    init_unix_task(&ctx->tasks[0], 801, ctx->fs);
    init_unix_task(&ctx->tasks[1], 802, ctx->fs);

    det_sched_set_switch_hook(unix_switch_hook);
    det_sched_add_fiber(unix_reader_fn, ctx, &ctx->tasks[0]);
    det_sched_add_fiber(unix_writer_fn, ctx, &ctx->tasks[1]);
}

static bool unix_pair_check(void *vctx)
{
    unix_pair_ctx_t *ctx = (unix_pair_ctx_t *)vctx;
    bool ok = (ctx->tx_n == 8 && ctx->shut_rc == 0 &&
               ctx->rx_n == 8 && memcmp(ctx->rx, "ver3-ipc", 8) == 0);
    host_test_current = &g_setup_task;
    files_free(ctx->fs);
    ctx->fs = NULL;
    return ok && unix_sock_live_count_for_test() == 0;
}

static void test_unix_socketpair_send_recv_close_dfs(void)
{
    unix_pair_ctx_t ctx;
    det_err_t err = det_sched_run_dfs(unix_pair_setup, &ctx, 2, 64, unix_pair_check);
    if (err != DET_OK) {
        det_sched_dump_trace();
    }
    assert_eq(err, DET_OK);
}

/* ── 2. Named AF_UNIX bind/listen/connect/accept dual state_lock (random) ─ */

typedef struct {
    files_t *fs_srv;
    files_t *fs_cli;
    task_t   srv;
    task_t   cli;
    int      srv_fd;
    int      cli_fd;
    volatile int listening;
    int64_t  accept_fd;
    int64_t  connect_rc;
    int64_t  rx_n;
    char     rx[16];
} unix_named_ctx_t;

static void unix_server_fn(void *arg)
{
    unix_named_ctx_t *ctx = (unix_named_ctx_t *)arg;
    struct sockaddr_un sun;
    uint32_t sun_len = 0;
    make_sun(&sun, "/tmp/ver3.sock", &sun_len);

    ctx->srv_fd = (int)do_unix_socket(1, 0);
    if (ctx->srv_fd < 0) return;
    file_t *sf = ctx->fs_srv->fd[ctx->srv_fd];
    if (unix_socket_bind(sf, &sun, sun_len) != 0) return;
    if (unix_socket_listen(sf, 4) != 0) return;
    __atomic_store_n(&ctx->listening, 1, __ATOMIC_RELEASE);

    CONC_SCHED_POINT("unix_srv_pre_accept");
    ctx->accept_fd = unix_socket_accept(sf, NULL, NULL);
    if (ctx->accept_fd >= 0) {
        file_t *af = ctx->fs_srv->fd[ctx->accept_fd];
        ctx->rx_n = unix_read_flags(af, ctx->rx, sizeof(ctx->rx), 0);
    }
}

static void unix_client_fn(void *arg)
{
    unix_named_ctx_t *ctx = (unix_named_ctx_t *)arg;
    while (!__atomic_load_n(&ctx->listening, __ATOMIC_ACQUIRE)) {
        CONC_SCHED_POINT("unix_cli_wait_listen");
    }
    struct sockaddr_un sun;
    uint32_t sun_len = 0;
    make_sun(&sun, "/tmp/ver3.sock", &sun_len);

    ctx->cli_fd = (int)do_unix_socket(1, 0);
    if (ctx->cli_fd < 0) return;
    file_t *cf = ctx->fs_cli->fd[ctx->cli_fd];
    ctx->connect_rc = unix_socket_connect(cf, &sun, sun_len);
    if (ctx->connect_rc == 0) {
        static const char ping[] = "ping";
        (void)unix_write_flags(cf, ping, 4, 0);
        (void)unix_socket_shutdown(cf, SHUT_WR);
    }
}

static void unix_named_setup(void *vctx)
{
    unix_named_ctx_t *ctx = (unix_named_ctx_t *)vctx;
    memset(ctx, 0, sizeof(*ctx));
    ctx->srv_fd = -1;
    ctx->cli_fd = -1;
    ctx->accept_fd = -1;
    ctx->connect_rc = -1;
    fake_fd_install_runtime_reset();
    unix_bind_table_reset_for_test();

    ctx->fs_srv = files_alloc();
    ctx->fs_cli = files_alloc();
    init_unix_task(&ctx->srv, 810, ctx->fs_srv);
    init_unix_task(&ctx->cli, 811, ctx->fs_cli);

    det_sched_set_switch_hook(unix_switch_hook);
    det_sched_add_fiber(unix_server_fn, ctx, &ctx->srv);
    det_sched_add_fiber(unix_client_fn, ctx, &ctx->cli);
}

static bool unix_named_check(void *vctx)
{
    unix_named_ctx_t *ctx = (unix_named_ctx_t *)vctx;
    bool ok = (ctx->connect_rc == 0 && ctx->accept_fd >= 0 &&
               ctx->rx_n == 4 && memcmp(ctx->rx, "ping", 4) == 0);
    host_test_current = &ctx->srv;
    files_free(ctx->fs_srv);
    host_test_current = &ctx->cli;
    files_free(ctx->fs_cli);
    unix_bind_table_reset_for_test();
    return ok && unix_sock_live_count_for_test() == 0;
}

static void test_unix_named_bind_connect_accept_random(void)
{
    unix_named_ctx_t ctx;
    det_err_t err = det_sched_run_random(unix_named_setup, &ctx,
                                         0xAF000033ULL, 40,
                                         unix_named_check);
    if (err != DET_OK) {
        det_sched_dump_trace();
    }
    assert_eq(err, DET_OK);
    assert_eq(det_sched_last_runs(), 40);
}

HOST_CASE(conc_unix_socket, test_unix_socketpair_send_recv_close_dfs, NULL, test_unix_socketpair_send_recv_close_dfs, NULL);
HOST_CASE(conc_unix_socket, test_unix_named_bind_connect_accept_random, NULL, test_unix_named_bind_connect_accept_random, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)