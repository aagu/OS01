/* @os01-test
 * id: test_tty_job_control
 * layer: host
 * subsystem: fs
 * timing: strict
 * tier: pr
 * link: tty-job-control
 * scenarios: [fs.tty.job_control.host]
 */
/*
 * test_tty_job_control.c — Host unit tests for TTY/PTY job control:
 *   - Physical TTY VSUSP default (26) and ISIG SIGTSTP dispatch outside fg_pgrp_lock
 *   - PTY master write ISIG interception (^C / ^\ / ^Z) outside pty->state_lock
 *   - PTY master write raw passthrough when ISIG is cleared
 *   - tty_check_bg_access() for SIGTTIN / SIGTTOU (foreground, blocked, ignored, orphaned, bg)
 *   - pty_slave_file_read() / pty_slave_file_write() (TOSTOP) background enforcement
 */

#include "test_framework.h"
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <fs/file.h>
#include <fs/poll.h>
#include <fs/devfs.h>
#include <tty/tty.h>
#include <tty/pty.h>
#include <sys/ioctl.h>
#include <arch/x86_64/uaccess.h>

/* ── Task + files plumbing (declared in gfx_test_runtime.h) ── */
static task_t test_task;
task_t *gfx_test_current = &test_task;
#define current gfx_test_current

uint64_t volatile jiffies;
/* ── Global task list / lock stubs ── */
gfx_test_task_union_t init_task_union;
spinlock_T task_list_lock = SPINLOCK_INIT;
spinlock_T serial_lock = SPINLOCK_INIT;

list_t *task_list_next(list_t *pos)
{
    return pos ? pos->next : NULL;
}

/* ── Signal & orphan mocks ── */
static tty_t *g_active_tty = NULL;
static pty_t *g_active_pty = NULL;
static int g_sig_count = 0;
static pid_t g_sig_pgrps[16];
static int g_sig_nums[16];
static int g_lock_held_at_sig = 0;
static bool g_mock_orphaned = false;

int signal_pgrp(pid_t target, int sig)
{
    if (g_sig_count < 16) {
        g_sig_pgrps[g_sig_count] = target;
        g_sig_nums[g_sig_count] = sig;
    }
    g_sig_count++;
    if (g_active_tty && spin_is_locked(&g_active_tty->fg_pgrp_lock))
        g_lock_held_at_sig++;
    if (g_active_pty && spin_is_locked(&g_active_pty->state_lock))
        g_lock_held_at_sig++;
    return 0;
}

bool sched_pgrp_is_orphaned_locked(pid_t pgrp, pid_t session)
{
    (void)pgrp;
    (void)session;
    return g_mock_orphaned;
}

/* ── Uaccess & minimal kernel stubs ── */
bool syscall_check_user_range(uint64_t addr, uint64_t len, bool writable)
{
    (void)len;
    (void)writable;
    return addr != 0;
}

ssize_t copy_from_user_ft_res(void *dst, const void *src, size_t n,
                              void (*on_fault)(void *), void *arg)
{
    (void)on_fault; (void)arg;
    memcpy(dst, src, n);
    return (ssize_t)n;
}

ssize_t copy_to_user_ft_res(void *dst, const void *src, size_t n,
                            void (*on_fault)(void *), void *arg)
{
    (void)on_fault; (void)arg;
    memcpy(dst, src, n);
    return (ssize_t)n;
}

void *kmalloc(size_t size) { return malloc(size ? size : 1); }
size_t kfree(void *ptr) { free(ptr); return 0; }
struct vfs_node *vfs_node_get(struct vfs_node *n) { if (n) n->refcount++; return n; }
void vfs_node_put(struct vfs_node *n) { if (!n) return; n->refcount--; if (n->refcount == 0) free(n); }
int vfs_mount(const char *p, block_device_t *d, const vfs_inode_ops_t *io, const vfs_file_ops_t *fo, void *f) { (void)p; (void)d; (void)io; (void)fo; (void)f; return -ENOSYS; }
struct vfs_node *vfs_lookup(const char *p) { (void)p; return NULL; }
struct vfs_node *vfs_lookup_from(const char *p, const char *c) { (void)p; (void)c; return NULL; }
int vfs_read(vfs_node_t *node, uint64_t offset, uint64_t size, void *buffer) { (void)node; (void)offset; (void)size; (void)buffer; return -ENOSYS; }
int vfs_write(vfs_node_t *node, uint64_t offset, uint64_t size, void *buffer) { (void)node; (void)offset; (void)size; (void)buffer; return -ENOSYS; }
int strnlen_user(const void *p, size_t m) { (void)p; (void)m; return 0; }
int user_write_range_begin(uint64_t a, size_t l) { (void)a; (void)l; return 0; }
void user_write_range_end(void) {}
int user_read_range_begin(uint64_t a, size_t l) { (void)a; (void)l; return 0; }
void user_read_range_end(void) {}
void get_random_bytes(void *b, size_t n) { (void)b; (void)n; }
void random_add_entropy(const void *d, size_t n) { (void)d; (void)n; }
void *keyboard_get_tty(void) { return NULL; }
char read_serial(void) { return 0; }
void write_serial(char c) { (void)c; }
void write_serial_unlocked(unsigned char c) { (void)c; }
void schedule(void) {}
void task_wake(task_t *t) { (void)t; }
int color_printk(unsigned int f, unsigned int b, const char *fmt, ...) { (void)f; (void)b; (void)fmt; return 0; }
int serial_printk(const char *fmt, ...) { (void)fmt; return 0; }
void log_debug(const char *fmt, ...) { (void)fmt; }
void frame_buffer_init(void) {}
void frame_buffer_early_init(void) {}
int devfs_register_chrdev(const char *n, void *p, const struct devfs_ops *o) { (void)n; (void)p; (void)o; return 0; }
int devfs_ioctl_file(file_t *f, int cmd, void *arg) { (void)f; (void)cmd; (void)arg; return -ENOTTY; }
void devfs_release_file(file_t *f) { (void)f; }
void poll_wait(poll_table_t *pt, list_t *head, spinlock_T *lock) { (void)pt; (void)head; (void)lock; }

struct netconn;
struct netbuf;
void netconn_delete(struct netconn *conn) { (void)conn; }
void netbuf_delete(struct netbuf *nb) { (void)nb; }
int8_t netbuf_data(struct netbuf *buf, void **dataptr, uint16_t *len) { (void)buf; (void)dataptr; (void)len; return -1; }
int8_t netbuf_next(struct netbuf *buf) { (void)buf; return -1; }
int8_t netconn_recv(struct netconn *conn, struct netbuf **new_buf) { (void)conn; (void)new_buf; return -1; }
int8_t netconn_write_partly(struct netconn *conn, const void *dataptr, size_t size, uint8_t apiflags, size_t *bytes_written) { (void)conn; (void)dataptr; (void)size; (void)apiflags; (void)bytes_written; return -1; }

int g_log_level = 0;
void _log_err_impl(const char *f, ...) { (void)f; }
void _log_warn_impl(const char *f, ...) { (void)f; }
void _log_info_impl(const char *f, ...) { (void)f; }

void wait_queue_init(wait_queue_t *wq) { (void)wq; }
void wait_queue_sleep(wait_queue_t *wq) { (void)wq; }
void wait_queue_wake_one(wait_queue_t *wq) { (void)wq; }
void wait_queue_wake_all(wait_queue_t *wq) { (void)wq; }

static void reset_mocks(void)
{
    memset(&test_task, 0, sizeof(test_task));
    test_task.pid = 20;
    test_task.pgrp = 20;
    test_task.session = 10;
    test_task.flags = PF_PROCESS;
    test_task.ctty_type = CTTY_NONE;
    test_task.ctty = NULL;

    list_init(&init_task_union.task.list);
    spin_init(&task_list_lock);
    spin_init(&serial_lock);
    memset(pty_table, 0, sizeof(pty_table));

    g_active_tty = NULL;
    g_active_pty = NULL;
    g_sig_count = 0;
    memset(g_sig_pgrps, 0, sizeof(g_sig_pgrps));
    memset(g_sig_nums, 0, sizeof(g_sig_nums));
    g_lock_held_at_sig = 0;
    g_mock_orphaned = false;
}

TEST_FUNC(test_phys_tty_vsusp_isig)
{
    reset_mocks();
    tty_t *tty = tty_alloc(NULL, NULL);
    assert_true(tty != NULL);
    g_active_tty = tty;

    assert_true((tty->term.c_lflag & ISIG) != 0);
    assert_eq(26, (int)tty->term.c_cc[VSUSP]);

    tty->fg_pgrp = 42;
    tty_push_input(tty, 0x1a);
    assert_eq(1, g_sig_count);
    assert_eq(42, g_sig_pgrps[0]);
    assert_eq(SIGTSTP, g_sig_nums[0]);
    assert_eq(0, g_lock_held_at_sig);
    /* Control char must not be queued into ring */
    assert_eq(tty->head, tty->tail);

    /* With ISIG cleared, 0x1a passes into ring and does not signal */
    g_sig_count = 0;
    tty->term.c_lflag &= ~ISIG;
    tty_push_input(tty, 0x1a);
    assert_eq(0, g_sig_count);
    assert_true(tty->head != tty->tail);

    char out = 0;
    int n = tty_read(tty, &out, 1, true);
    assert_eq(1, n);
    assert_eq(0x1a, (int)(unsigned char)out);

    free(tty);
}

TEST_FUNC(test_pty_master_write_isig_and_raw)
{
    reset_mocks();
    pty_t *pty = pty_alloc();
    assert_true(pty != NULL);
    g_active_pty = pty;

    assert_true((pty->term.c_lflag & ISIG) != 0);
    assert_eq(3, (int)pty->term.c_cc[VINTR]);
    assert_eq(28, (int)pty->term.c_cc[VQUIT]);
    assert_eq(26, (int)pty->term.c_cc[VSUSP]);

    pty->pgrp = 77;

    file_t fm, fs;
    memset(&fm, 0, sizeof(fm));
    fm.type = FD_PTY_MASTER;
    fm.pty = pty;
    fm.flags = O_RDWR;

    memset(&fs, 0, sizeof(fs));
    fs.type = FD_PTY_SLAVE;
    fs.pty = pty;
    fs.flags = O_RDWR | O_NONBLOCK;

    /* Foreground slave so read succeeds */
    test_task.pgrp = 77;
    test_task.ctty_type = CTTY_PTY;
    test_task.ctty = pty;

    /* Write mixed data + ^C + ^\ + ^Z + data */
    const char payload[] = { 'a', 'b', 0x03, 'c', 0x1c, 0x1a, 'd' };
    int64_t wr = fd_write(&fm, payload, sizeof(payload));
    assert_eq((int64_t)sizeof(payload), wr);
    assert_eq(3, g_sig_count);
    assert_eq(77, g_sig_pgrps[0]);
    assert_eq(SIGINT, g_sig_nums[0]);
    assert_eq(77, g_sig_pgrps[1]);
    assert_eq(SIGQUIT, g_sig_nums[1]);
    assert_eq(77, g_sig_pgrps[2]);
    assert_eq(SIGTSTP, g_sig_nums[2]);
    assert_eq(0, g_lock_held_at_sig);

    char rbuf[16] = {0};
    int64_t rd = fd_read(&fs, rbuf, sizeof(rbuf));
    assert_eq(4, rd);
    assert_eq(0, memcmp(rbuf, "abcd", 4));

    /* Disable ISIG: control chars must pass through verbatim */
    g_sig_count = 0;
    pty->term.c_lflag &= ~ISIG;
    const char raw_payload[] = { 0x03, 0x1c, 0x1a };
    wr = fd_write(&fm, raw_payload, sizeof(raw_payload));
    assert_eq(3, wr);
    assert_eq(0, g_sig_count);

    memset(rbuf, 0, sizeof(rbuf));
    rd = fd_read(&fs, rbuf, sizeof(rbuf));
    assert_eq(3, rd);
    assert_eq(0, memcmp(rbuf, raw_payload, 3));
}

TEST_FUNC(test_tty_check_bg_access_sigttin_sigttou)
{
    reset_mocks();
    tty_t *tty = tty_alloc(NULL, NULL);
    assert_true(tty != NULL);
    g_active_tty = tty;

    test_task.ctty_type = CTTY_PHYS;
    test_task.ctty = tty;
    test_task.pgrp = 20;

    /* Foreground: allowed */
    assert_eq(0, tty_check_bg_access(CTTY_PHYS, tty, 20, SIGTTIN));
    assert_eq(0, tty_check_bg_access(CTTY_PHYS, tty, 20, SIGTTOU));
    assert_eq(0, g_sig_count);

    /* Background SIGTTIN normal -> signal SIGTTIN, return -EINTR */
    assert_eq(-EINTR, tty_check_bg_access(CTTY_PHYS, tty, 10, SIGTTIN));
    assert_eq(1, g_sig_count);
    assert_eq(20, g_sig_pgrps[0]);
    assert_eq(SIGTTIN, g_sig_nums[0]);

    /* Background SIGTTIN blocked -> -EIO, no signal */
    g_sig_count = 0;
    test_task.blocked = (1ULL << (SIGTTIN - 1));
    assert_eq(-EIO, tty_check_bg_access(CTTY_PHYS, tty, 10, SIGTTIN));
    assert_eq(0, g_sig_count);

    /* Background SIGTTIN ignored -> -EIO, no signal */
    test_task.blocked = 0;
    test_task.sighand[SIGTTIN].sa_handler = SIG_IGN;
    assert_eq(-EIO, tty_check_bg_access(CTTY_PHYS, tty, 10, SIGTTIN));
    assert_eq(0, g_sig_count);

    /* Background SIGTTIN orphaned -> -EIO, no signal */
    test_task.sighand[SIGTTIN].sa_handler = SIG_DFL;
    g_mock_orphaned = true;
    assert_eq(-EIO, tty_check_bg_access(CTTY_PHYS, tty, 10, SIGTTIN));
    assert_eq(0, g_sig_count);
    g_mock_orphaned = false;

    /* Background SIGTTOU blocked -> allowed (0) */
    test_task.blocked = (1ULL << (SIGTTOU - 1));
    assert_eq(0, tty_check_bg_access(CTTY_PHYS, tty, 10, SIGTTOU));
    assert_eq(0, g_sig_count);

    /* Background SIGTTOU ignored -> allowed (0, shell tcsetpgrp) */
    test_task.blocked = 0;
    test_task.sighand[SIGTTOU].sa_handler = SIG_IGN;
    assert_eq(0, tty_check_bg_access(CTTY_PHYS, tty, 10, SIGTTOU));
    assert_eq(0, g_sig_count);

    /* Background SIGTTOU normal -> signal SIGTTOU, return -EINTR */
    test_task.sighand[SIGTTOU].sa_handler = SIG_DFL;
    assert_eq(-EINTR, tty_check_bg_access(CTTY_PHYS, tty, 10, SIGTTOU));
    assert_eq(1, g_sig_count);
    assert_eq(20, g_sig_pgrps[0]);
    assert_eq(SIGTTOU, g_sig_nums[0]);

    /* Background SIGTTOU orphaned -> -EIO, no signal */
    g_sig_count = 0;
    g_mock_orphaned = true;
    assert_eq(-EIO, tty_check_bg_access(CTTY_PHYS, tty, 10, SIGTTOU));
    assert_eq(0, g_sig_count);

    free(tty);
}

TEST_FUNC(test_pty_slave_bg_read_write)
{
    reset_mocks();
    pty_t *pty = pty_alloc();
    assert_true(pty != NULL);
    g_active_pty = pty;
    pty->pgrp = 10;

    file_t fs;
    memset(&fs, 0, sizeof(fs));
    fs.type = FD_PTY_SLAVE;
    fs.pty = pty;
    fs.flags = O_RDWR | O_NONBLOCK;

    test_task.ctty_type = CTTY_PTY;
    test_task.ctty = pty;
    test_task.pgrp = 20; /* background */

    /* Background slave read -> SIGTTIN + -EINTR */
    char buf[8];
    assert_eq(-EINTR, fd_read(&fs, buf, sizeof(buf)));
    assert_eq(1, g_sig_count);
    assert_eq(SIGTTIN, g_sig_nums[0]);

    /* Background slave write without TOSTOP -> allowed */
    g_sig_count = 0;
    assert_eq(2, fd_write(&fs, "hi", 2));
    assert_eq(0, g_sig_count);

    /* Background slave write with TOSTOP -> SIGTTOU + -EINTR */
    pty->term.c_lflag |= TOSTOP;
    assert_eq(-EINTR, fd_write(&fs, "hi", 2));
    assert_eq(1, g_sig_count);
    assert_eq(SIGTTOU, g_sig_nums[0]);
}

static void jc_eintr_dummy_handler(int sig) { (void)sig; }

TEST_FUNC(test_tty_read_survivable_signal_eintr)
{
    reset_mocks();
    tty_t *tty = tty_alloc(NULL, NULL);
    assert_true(tty != NULL);
    g_active_tty = tty;

    /* Empty tty + pending survivable signal (handled SIGCHLD): a
     * blocked-capable tty_read must report -EINTR, never 0 — 0 is EOF
     * and readline-style callers treat it as hangup and exit. */
    test_task.pid = 20;
    test_task.pgrp = 20;
    test_task.session = 10;
    test_task.ctty_type = CTTY_NONE;
    test_task.ctty = NULL;
    test_task.blocked = 0;
    test_task.sighand[SIGCHLD].sa_handler = jc_eintr_dummy_handler;
    __atomic_store_n(&test_task.signal, (1ULL << (SIGCHLD - 1)),
                     __ATOMIC_RELAXED);

    char buf[4];
    int rc1 = tty_read(tty, buf, sizeof(buf), false);
    assert_eq(-EINTR, rc1);

    /* Nonblocking reads still report emptiness, not signal
     * interference, when nothing is pending. */
    __atomic_store_n(&test_task.signal, 0, __ATOMIC_RELAXED);
    test_task.sighand[SIGCHLD].sa_handler = SIG_DFL;
    int rc2 = tty_read(tty, buf, sizeof(buf), true);
    assert_eq(0, rc2);

    free(tty);
}

HOST_CASE(tty_job_control, test_phys_tty_vsusp_isig, NULL, test_phys_tty_vsusp_isig, NULL);
HOST_CASE(tty_job_control, test_pty_master_write_isig_and_raw, NULL, test_pty_master_write_isig_and_raw, NULL);
HOST_CASE(tty_job_control, test_tty_check_bg_access_sigttin_sigttou, NULL, test_tty_check_bg_access_sigttin_sigttou, NULL);
HOST_CASE(tty_job_control, test_pty_slave_bg_read_write, NULL, test_pty_slave_bg_read_write, NULL);
HOST_CASE(tty_job_control, test_tty_read_survivable_signal_eintr, NULL, test_tty_read_survivable_signal_eintr, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
