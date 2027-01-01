/* @os01-test
 * id: test_pty_winsize
 * layer: host
 * subsystem: fs
 * timing: strict
 * tier: nightly
 * link: pty-winsize
 * scenarios: [fs.pty.winsize]
 */
/*
 * test_pty_winsize.c — PTY master window resize notifications and SIGWINCH
 *
 * QEMU Resolution Switcher Task 6 (Spec §6.3):
 *   - Common pty_ioctl for TIOCGWINSZ, TIOCSWINSZ, TIOCGPGRP, TIOCSPGRP
 *   - PTY master handles TIOCSWINSZ / TIOCGWINSZ / TIOCSPGRP / TIOCGPGRP
 *   - Four-field winsize (ws_row, ws_col, ws_xpixel, ws_ypixel) atomic snapshot
 *   - SIGWINCH sent only when at least one field changes and pgrp > 0
 *   - signal_pgrp called strictly outside pty->state_lock
 *   - User memory fault safety (-EFAULT on invalid user pointers)
 *   - Regression: PTY master preserves TCGETS and rejects unknown ioctls with -ENOTTY
 *   - Reader-first and concurrent resize reads see consistent A/B windows;
 *     fixture stop/start flags use atomics, with results checked after join
 *   - TCSETS/TCSETSW commit under state_lock; TCGETS on both ends uses
 *     one stable snapshot and all faultable user copies happen unlocked
 */

#include "test_framework.h"
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <fs/file.h>
#include <fs/devfs.h>
#include <tty/pty.h>
#include <sys/ioctl.h>
#include <arch/x86_64/uaccess.h>

/* Host pthread declarations without relying on host/libc header mix */
typedef unsigned long host_pthread_t;
extern int pthread_create(host_pthread_t *thread, const void *attr, void *(*start_routine)(void *), void *arg);
extern int pthread_join(host_pthread_t thread, void **retval);

/* ── Task + files plumbing (declared in gfx_test_runtime.h) ── */
static task_t   test_task;
task_t *gfx_test_current = &test_task;
#define current gfx_test_current

gfx_test_task_union_t init_task_union;
spinlock_T task_list_lock = SPINLOCK_INIT;

uint64_t volatile jiffies;

/* ── Global mock state ── */
static pty_t *g_active_pty = NULL;
static int g_signal_call_count = 0;
static pid_t g_signal_last_target = 0;
static int g_signal_last_sig = 0;
static int g_signal_state_lock_held_at_call = -1;

static bool g_user_range_valid = true;
static bool g_user_writable_ok = true;
static bool g_inject_copy_from_fault = false;
static bool g_inject_copy_to_fault = false;
static bool g_observe_termios = false;
static unsigned g_state_acquires, g_state_releases, g_copy_while_locked;
static bool g_term_at_acquire_ok, g_term_at_release_ok;
static struct termios g_term_before, g_term_after;
static bool g_update_during_copy;
static struct termios g_copy_update;
static int g_copy_update_rc;

static bool termios_equal(const struct termios *a, const struct termios *b)
{
    return a->c_iflag == b->c_iflag && a->c_oflag == b->c_oflag &&
           a->c_cflag == b->c_cflag && a->c_lflag == b->c_lflag &&
           a->c_line == b->c_line &&
           memcmp(a->c_cc, b->c_cc, NCCS) == 0 &&
           a->__c_ispeed == b->__c_ispeed && a->__c_ospeed == b->__c_ospeed;
}

void pty_test_state_acquire(spinlock_T *lock)
{
    if (g_observe_termios && lock == &g_active_pty->state_lock) {
        g_state_acquires++;
        g_term_at_acquire_ok = termios_equal(&g_active_pty->term, &g_term_before);
    }
}

void pty_test_state_release(spinlock_T *lock)
{
    if (g_observe_termios && lock == &g_active_pty->state_lock) {
        g_state_releases++;
        g_term_at_release_ok = termios_equal(&g_active_pty->term, &g_term_after);
    }
}

static bool termios_copy_is_locked(void)
{
    if (g_observe_termios && spin_is_locked(&g_active_pty->state_lock)) {
        g_copy_while_locked++;
        return true;
    }
    return false;
}

/* ── signal_pgrp host mock ── */
int signal_pgrp(pid_t target, int sig)
{
    g_signal_call_count++;
    g_signal_last_target = target;
    g_signal_last_sig = sig;
    if (g_active_pty) {
        /* Under OS01 convention: 1 = unlocked, 0 = locked.
         * If lock was held during signal delivery, lock == 0.
         * We set g_signal_state_lock_held_at_call to 1 if held, 0 if unlocked. */
        g_signal_state_lock_held_at_call = spin_is_locked(&g_active_pty->state_lock) ? 1 : 0;
    } else {
        g_signal_state_lock_held_at_call = -1;
    }
    return 0;
}

/* ── Uaccess stubs ── */
bool syscall_check_user_range(uint64_t addr, uint64_t len, bool writable)
{
    (void)len;
    if (addr == 0) return false;
    if (!g_user_range_valid) return false;
    if (writable && !g_user_writable_ok) return false;
    return true;
}

ssize_t copy_from_user_ft_res(void *dst, const void *src, size_t n,
                              void (*on_fault)(void *), void *arg)
{
    (void)on_fault; (void)arg;
    if (termios_copy_is_locked()) return -EFAULT;
    if (g_inject_copy_from_fault) return -EFAULT;
    memcpy(dst, src, n);
    return (ssize_t)n;
}

ssize_t copy_to_user_ft_res(void *dst, const void *src, size_t n,
                            void (*on_fault)(void *), void *arg)
{
    (void)on_fault; (void)arg;
    if (termios_copy_is_locked()) return -EFAULT;
    if (g_inject_copy_to_fault) return -EFAULT;
    if (g_update_during_copy && n == sizeof(struct termios)) {
        g_update_during_copy = false;
        memcpy(dst, src, n / 2);
        g_copy_update_rc = pty_slave_ioctl(g_active_pty, TCSETS, &g_copy_update);
        memcpy((char *)dst + n / 2, (const char *)src + n / 2, n - n / 2);
        return (ssize_t)n;
    }
    memcpy(dst, src, n);
    return (ssize_t)n;
}

/* ── Minimal kernel stubs for file.c / pty.c link ── */
void *kmalloc(size_t size) { return malloc(size ? size : 1); }
size_t kfree(void *ptr) { free(ptr); return 0; }
struct vfs_node *vfs_node_get(struct vfs_node *n) { if (n) n->refcount++; return n; }
void vfs_node_put(struct vfs_node *n) { if (!n) return; n->refcount--; if (n->refcount == 0) free(n); }
int vfs_mount(const char *p, block_device_t *d, const vfs_inode_ops_t *io, const vfs_file_ops_t *fo, void *f) { (void)p; (void)d; (void)io; (void)fo; (void)f; return -ENOSYS; }
struct vfs_node *vfs_lookup(const char *p) { (void)p; return NULL; }
struct vfs_node *vfs_lookup_from(const char *p, const char *c) { (void)p; (void)c; return NULL; }
int vfs_read(vfs_node_t *node, uint64_t offset, uint64_t size, void *buffer) { return node->f_ops->read(node, offset, size, buffer); }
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
list_t *task_list_next(list_t *pos) { return pos ? pos->next : NULL; }
int color_printk(unsigned int f, unsigned int b, const char *fmt, ...) { (void)f; (void)b; (void)fmt; return 0; }
int serial_printk(const char *fmt, ...) { (void)fmt; return 0; }
void log_debug(const char *fmt, ...) { (void)fmt; }
void frame_buffer_init(void) {}
void frame_buffer_early_init(void) {}
/* devfs registry mock: devfs has no unregister API, so a name that is
 * registered twice fails with -EEXIST.  The mock models that contract
 * so the PTY slave-node lifetime is observable from the host tests. */
#define MOCK_DEVFS_MAX_NAMES 16
static char g_devfs_names[MOCK_DEVFS_MAX_NAMES][16];
static const struct devfs_ops *g_devfs_ops[MOCK_DEVFS_MAX_NAMES];
static int g_devfs_name_count;

static void mock_devfs_reset(void)
{
    memset(g_devfs_names, 0, sizeof(g_devfs_names));
    memset(g_devfs_ops, 0, sizeof(g_devfs_ops));
    g_devfs_name_count = 0;
}

static const struct devfs_ops *mock_devfs_find(const char *name)
{
    for (int i = 0; i < g_devfs_name_count; i++) {
        if (strcmp(g_devfs_names[i], name) == 0) return g_devfs_ops[i];
    }
    return NULL;
}

int devfs_register_chrdev(const char *n, void *p, const struct devfs_ops *o)
{
    (void)p;
    if (!n) return -EINVAL;
    if (mock_devfs_find(n)) return -EEXIST;
    if (g_devfs_name_count >= MOCK_DEVFS_MAX_NAMES) return -ENOSPC;
    snprintf(g_devfs_names[g_devfs_name_count], 16, "%s", n);
    g_devfs_ops[g_devfs_name_count] = o;
    g_devfs_name_count++;
    return 0;
}

int devfs_ioctl_file(file_t *f, int cmd, void *arg) { (void)f; (void)cmd; (void)arg; return -ENOTTY; }

/* ── Stubs pulled in by file_free() ────────────────────────────
 * The PTY reopen regression releases a master through the production
 * file_put() path, so kernel/fs/file.c's release sections stay alive
 * in the link.  Those sections reference the devfs release hook and
 * the lwIP socket teardown; neither is reached by this test. */
void devfs_release_file(file_t *f) { (void)f; }

struct netconn;
struct netbuf;
void netconn_delete(struct netconn *conn) { (void)conn; }
void netbuf_delete(struct netbuf *nb) { (void)nb; }
int vfs_write(vfs_node_t *node, uint64_t offset, uint64_t size, void *buffer)
{ (void)node; (void)offset; (void)size; (void)buffer; return -ENOSYS; }
int8_t netbuf_data(struct netbuf *buf, void **dataptr, uint16_t *len)
{ (void)buf; (void)dataptr; (void)len; return -1; }
int8_t netbuf_next(struct netbuf *buf) { (void)buf; return -1; }
int8_t netconn_recv(struct netconn *conn, struct netbuf **new_buf)
{ (void)conn; (void)new_buf; return -1; }
int8_t netconn_write_partly(struct netconn *conn, const void *dataptr, size_t size,
                            uint8_t apiflags, size_t *bytes_written)
{ (void)conn; (void)dataptr; (void)size; (void)apiflags; (void)bytes_written; return -1; }

/* Log sink: pty_init reports a failed device registration. */
int g_log_level = 0;
void _log_err_impl(const char *f, ...) { (void)f; }
void _log_warn_impl(const char *f, ...) { (void)f; }
void _log_info_impl(const char *f, ...) { (void)f; }

void wait_queue_init(wait_queue_t *wq) { (void)wq; }
void wait_queue_sleep(wait_queue_t *wq) { (void)wq; }
void wait_queue_wake_one(wait_queue_t *wq) { (void)wq; }
void wait_queue_wake_all(wait_queue_t *wq) { (void)wq; }

/* ── Test Helpers ── */
static void reset_test_state(void)
{
    g_signal_call_count = 0;
    g_signal_last_target = 0;
    g_signal_last_sig = 0;
    g_signal_state_lock_held_at_call = -1;
    g_user_range_valid = true;
    g_user_writable_ok = true;
    g_inject_copy_from_fault = false;
    g_inject_copy_to_fault = false;
    g_observe_termios = false;
    g_update_during_copy = false;
    g_state_acquires = g_state_releases = g_copy_while_locked = 0;
    g_term_at_acquire_ok = g_term_at_release_ok = false;
    list_init(&init_task_union.task.list);
    spin_init(&task_list_lock);
    test_task.pid = 10;
    test_task.pgrp = 10;
    test_task.session = 10;
    test_task.ctty_type = CTTY_NONE;
    test_task.ctty = NULL;
}

static void init_test_files(pty_t *pty, file_t *fm, file_t *fs)
{
    memset(fm, 0, sizeof(*fm));
    fm->type = FD_PTY_MASTER;
    fm->pty = pty;
    fm->flags = O_RDWR;
    fm->refcount = 1;

    memset(fs, 0, sizeof(*fs));
    fs->type = FD_PTY_SLAVE;
    fs->pty = pty;
    fs->flags = O_RDWR;
    fs->refcount = 1;

    g_active_pty = pty;
}

/* ═══════════════════════════════════════════════════════════════
 *  TEST 1: test_master_slave_winsize
 *  Master writes (30, 100, 800, 600), slave reads all 4 fields identical,
 *  master reads all 4 fields identical, and signal_pgrp is called once.
 * ═══════════════════════════════════════════════════════════════ */
TEST_FUNC(test_master_slave_winsize)
{
    reset_test_state();
    pty_t *pty = pty_alloc();
    assert_true(pty != NULL);

    file_t fm, fs;
    init_test_files(pty, &fm, &fs);

    /* Set foreground process group to 100 via master */
    pid_t pgrp = 100;
    current->pgrp = pgrp;
    int rc = fd_ioctl(&fm, TIOCSPGRP, &pgrp);
    assert_eq(0, rc);

    /* Master sets winsize to (30, 100, 800, 600) */
    struct winsize ws_in = {
        .ws_row = 30,
        .ws_col = 100,
        .ws_xpixel = 800,
        .ws_ypixel = 600,
    };
    rc = fd_ioctl(&fm, TIOCSWINSZ, &ws_in);
    assert_eq(0, rc);

    /* Slave reads 4 fields — must match */
    struct winsize ws_out_slave = {0};
    rc = fd_ioctl(&fs, TIOCGWINSZ, &ws_out_slave);
    assert_eq(0, rc);
    assert_eq(30, ws_out_slave.ws_row);
    assert_eq(100, ws_out_slave.ws_col);
    assert_eq(800, ws_out_slave.ws_xpixel);
    assert_eq(600, ws_out_slave.ws_ypixel);

    /* Master reads 4 fields — must match */
    struct winsize ws_out_master = {0};
    rc = fd_ioctl(&fm, TIOCGWINSZ, &ws_out_master);
    assert_eq(0, rc);
    assert_eq(30, ws_out_master.ws_row);
    assert_eq(100, ws_out_master.ws_col);
    assert_eq(800, ws_out_master.ws_xpixel);
    assert_eq(600, ws_out_master.ws_ypixel);

    /* Exactly 1 signal_pgrp call for pgrp=100 with SIGWINCH (28) */
    assert_eq(1, g_signal_call_count);
    assert_eq(100, g_signal_last_target);
    assert_eq(28, g_signal_last_sig);
    /* Crucial: lock must NOT be held during signal delivery */
    assert_eq(0, g_signal_state_lock_held_at_call);
}

/* ═══════════════════════════════════════════════════════════════
 *  TEST 2: test_winsize_no_signal_when_unchanged
 *  Setting identical dimensions sends 0 signals.
 * ═══════════════════════════════════════════════════════════════ */
TEST_FUNC(test_winsize_no_signal_when_unchanged)
{
    reset_test_state();
    pty_t *pty = pty_alloc();
    assert_true(pty != NULL);

    file_t fm, fs;
    init_test_files(pty, &fm, &fs);

    pid_t pgrp = 200;
    current->pgrp = pgrp;
    assert_eq(0, fd_ioctl(&fm, TIOCSPGRP, &pgrp));

    struct winsize ws = { .ws_row = 25, .ws_col = 80, .ws_xpixel = 640, .ws_ypixel = 480 };
    assert_eq(0, fd_ioctl(&fm, TIOCSWINSZ, &ws));
    assert_eq(1, g_signal_call_count);

    /* Reset counter, write exact same dimensions again */
    g_signal_call_count = 0;
    int rc = fd_ioctl(&fm, TIOCSWINSZ, &ws);
    assert_eq(0, rc);
    assert_eq(0, g_signal_call_count);

    /* Also try via slave — exact same dimensions, 0 signals */
    rc = fd_ioctl(&fs, TIOCSWINSZ, &ws);
    assert_eq(0, rc);
    assert_eq(0, g_signal_call_count);
}

/* ═══════════════════════════════════════════════════════════════
 *  TEST 3: test_winsize_signal_on_each_field_change
 *  Changing any ONE of the 4 fields triggers SIGWINCH exactly once.
 * ═══════════════════════════════════════════════════════════════ */
TEST_FUNC(test_winsize_signal_on_each_field_change)
{
    reset_test_state();
    pty_t *pty = pty_alloc();
    assert_true(pty != NULL);

    file_t fm, fs;
    init_test_files(pty, &fm, &fs);

    pid_t pgrp = 300;
    current->pgrp = pgrp;
    assert_eq(0, fd_ioctl(&fm, TIOCSPGRP, &pgrp));

    /* Base dimensions */
    struct winsize ws = { .ws_row = 25, .ws_col = 80, .ws_xpixel = 640, .ws_ypixel = 480 };
    assert_eq(0, fd_ioctl(&fm, TIOCSWINSZ, &ws));
    assert_eq(1, g_signal_call_count);

    /* 1. Change ws_row only */
    ws.ws_row = 26;
    assert_eq(0, fd_ioctl(&fm, TIOCSWINSZ, &ws));
    assert_eq(2, g_signal_call_count);
    assert_eq(300, g_signal_last_target);

    /* 2. Change ws_col only */
    ws.ws_col = 81;
    assert_eq(0, fd_ioctl(&fm, TIOCSWINSZ, &ws));
    assert_eq(3, g_signal_call_count);

    /* 3. Change ws_xpixel only */
    ws.ws_xpixel = 641;
    assert_eq(0, fd_ioctl(&fm, TIOCSWINSZ, &ws));
    assert_eq(4, g_signal_call_count);

    /* 4. Change ws_ypixel only */
    ws.ws_ypixel = 481;
    assert_eq(0, fd_ioctl(&fm, TIOCSWINSZ, &ws));
    assert_eq(5, g_signal_call_count);
}

/* ═══════════════════════════════════════════════════════════════
 *  TEST 4: test_winsize_pgrp_zero_no_signal
 *  When pgrp == 0, dimensions are updated but no signal is sent.
 * ═══════════════════════════════════════════════════════════════ */
TEST_FUNC(test_winsize_pgrp_zero_no_signal)
{
    reset_test_state();
    pty_t *pty = pty_alloc();
    assert_true(pty != NULL);

    file_t fm, fs;
    init_test_files(pty, &fm, &fs);

    /* Explicitly set pgrp to 0 */
    pid_t pgrp = 0;
    assert_eq(0, fd_ioctl(&fm, TIOCSPGRP, &pgrp));
    g_signal_call_count = 0;

    struct winsize ws = { .ws_row = 40, .ws_col = 120, .ws_xpixel = 1024, .ws_ypixel = 768 };
    int rc = fd_ioctl(&fm, TIOCSWINSZ, &ws);
    assert_eq(0, rc);

    /* Dimensions must be updated */
    struct winsize ws_out = {0};
    assert_eq(0, fd_ioctl(&fs, TIOCGWINSZ, &ws_out));
    assert_eq(40, ws_out.ws_row);
    assert_eq(120, ws_out.ws_col);
    assert_eq(1024, ws_out.ws_xpixel);
    assert_eq(768, ws_out.ws_ypixel);

    /* But NO signal sent */
    assert_eq(0, g_signal_call_count);
}

/* ═══════════════════════════════════════════════════════════════
 *  TEST 5: test_winsize_user_fault
 *  User memory fault returns -EFAULT, does not modify state, and does not signal.
 * ═══════════════════════════════════════════════════════════════ */
TEST_FUNC(test_winsize_user_fault)
{
    reset_test_state();
    pty_t *pty = pty_alloc();
    assert_true(pty != NULL);

    file_t fm, fs;
    init_test_files(pty, &fm, &fs);

    pid_t pgrp = 400;
    current->pgrp = pgrp;
    assert_eq(0, fd_ioctl(&fm, TIOCSPGRP, &pgrp));
    g_signal_call_count = 0;

    /* Baseline: (25, 80, 0, 0) from pty_alloc */

    /* 1. NULL pointer on TIOCSWINSZ */
    int rc = fd_ioctl(&fm, TIOCSWINSZ, NULL);
    assert_eq(-EFAULT, rc);
    assert_eq(0, g_signal_call_count);

    /* 2. Range check failure on TIOCSWINSZ */
    struct winsize ws_bad = { .ws_row = 50, .ws_col = 100, .ws_xpixel = 800, .ws_ypixel = 600 };
    g_user_range_valid = false;
    rc = fd_ioctl(&fm, TIOCSWINSZ, &ws_bad);
    assert_eq(-EFAULT, rc);
    assert_eq(0, g_signal_call_count);
    g_user_range_valid = true;

    /* 3. copy_from_user fault on TIOCSWINSZ */
    g_inject_copy_from_fault = true;
    rc = fd_ioctl(&fm, TIOCSWINSZ, &ws_bad);
    assert_eq(-EFAULT, rc);
    assert_eq(0, g_signal_call_count);
    g_inject_copy_from_fault = false;

    /* Verify dimensions remain pristine default (25, 80, 0, 0) */
    struct winsize ws_check = {0};
    assert_eq(0, fd_ioctl(&fs, TIOCGWINSZ, &ws_check));
    assert_eq(25, ws_check.ws_row);
    assert_eq(80, ws_check.ws_col);
    assert_eq(0, ws_check.ws_xpixel);
    assert_eq(0, ws_check.ws_ypixel);

    /* 4. NULL pointer on TIOCGWINSZ */
    rc = fd_ioctl(&fm, TIOCGWINSZ, NULL);
    assert_eq(-EFAULT, rc);

    /* 5. Range check failure on TIOCGWINSZ (writable check) */
    g_user_writable_ok = false;
    rc = fd_ioctl(&fm, TIOCGWINSZ, &ws_check);
    assert_eq(-EFAULT, rc);
    g_user_writable_ok = true;

    /* 6. copy_to_user fault on TIOCGWINSZ */
    g_inject_copy_to_fault = true;
    rc = fd_ioctl(&fm, TIOCGWINSZ, &ws_check);
    assert_eq(-EFAULT, rc);
    g_inject_copy_to_fault = false;
}

/* ═══════════════════════════════════════════════════════════════
 *  TEST 6: test_master_pgrp_support
 *  TIOCSPGRP and TIOCGPGRP on master and slave, with fault checking.
 * ═══════════════════════════════════════════════════════════════ */
TEST_FUNC(test_master_pgrp_support)
{
    reset_test_state();
    pty_t *pty = pty_alloc();
    assert_true(pty != NULL);

    file_t fm, fs;
    init_test_files(pty, &fm, &fs);

    /* Initial pgrp is 0 */
    pid_t pg_out = -1;
    int rc = fd_ioctl(&fm, TIOCGPGRP, &pg_out);
    assert_eq(0, rc);
    assert_eq(0, pg_out);

    /* Master sets pgrp to 555 */
    pid_t pg_in = 555;
    current->pgrp = pg_in;
    rc = fd_ioctl(&fm, TIOCSPGRP, &pg_in);
    assert_eq(0, rc);

    /* Read back via master and slave */
    pg_out = 0;
    assert_eq(0, fd_ioctl(&fm, TIOCGPGRP, &pg_out));
    assert_eq(555, pg_out);

    pg_out = 0;
    assert_eq(0, fd_ioctl(&fs, TIOCGPGRP, &pg_out));
    assert_eq(555, pg_out);

    /* Slave sets pgrp to 777 */
    pg_in = 777;
    current->pgrp = pg_in;
    rc = fd_ioctl(&fs, TIOCSPGRP, &pg_in);
    assert_eq(0, rc);

    /* Read back via master */
    pg_out = 0;
    assert_eq(0, fd_ioctl(&fm, TIOCGPGRP, &pg_out));
    assert_eq(777, pg_out);

    /* Fault tests on master TIOCSPGRP */
    assert_eq(-EFAULT, fd_ioctl(&fm, TIOCSPGRP, NULL));
    g_user_range_valid = false;
    assert_eq(-EFAULT, fd_ioctl(&fm, TIOCSPGRP, &pg_in));
    g_user_range_valid = true;
    g_inject_copy_from_fault = true;
    assert_eq(-EFAULT, fd_ioctl(&fm, TIOCSPGRP, &pg_in));
    g_inject_copy_from_fault = false;

    /* Fault tests on master TIOCGPGRP */
    assert_eq(-EFAULT, fd_ioctl(&fm, TIOCGPGRP, NULL));
    g_user_writable_ok = false;
    assert_eq(-EFAULT, fd_ioctl(&fm, TIOCGPGRP, &pg_out));
    g_user_writable_ok = true;
    g_inject_copy_to_fault = true;
    assert_eq(-EFAULT, fd_ioctl(&fm, TIOCGPGRP, &pg_out));
    g_inject_copy_to_fault = false;
}

/* ═══════════════════════════════════════════════════════════════
 *  TEST 7: test_master_tcgets_regression
 *  Master retains TCGETS and rejects unknown ioctls with -ENOTTY.
 * ═══════════════════════════════════════════════════════════════ */
TEST_FUNC(test_master_tcgets_regression)
{
    reset_test_state();
    pty_t *pty = pty_alloc();
    assert_true(pty != NULL);

    file_t fm, fs;
    init_test_files(pty, &fm, &fs);

    /* Master TCGETS */
    struct termios tio = {0};
    int rc = fd_ioctl(&fm, TCGETS, &tio);
    assert_eq(0, rc);
    assert_eq(ICRNL, tio.c_iflag);
    assert_eq((tcflag_t)(OPOST | ONLCR), tio.c_oflag);

    /* Unknown ioctl on master -> -ENOTTY */
    rc = fd_ioctl(&fm, 0x9876, &tio);
    assert_eq(-ENOTTY, rc);

    /* Unknown ioctl on slave -> -ENOTTY */
    rc = fd_ioctl(&fs, 0x9876, &tio);
    assert_eq(-ENOTTY, rc);
}

/* ═══════════════════════════════════════════════════════════════
 *  TEST 8: test_concurrent_resize_consistency
 *  Concurrent reader / writer threads running TIOCSWINSZ / TIOCGWINSZ
 *  never see a torn quad of (row, col, xpixel, ypixel).
 * ═══════════════════════════════════════════════════════════════ */
#define CONCURRENT_ITERS 20000

typedef struct {
    file_t *fm;
    file_t *fs;
    bool stop;                  /* atomic accesses while workers run */
    bool reader_ready;          /* reader-first handshake */
    int torn_count;             /* reader-owned; inspected after join */
    int read_iterations;
    int read_error, write_error;
    unsigned read_count, write_count;
    struct winsize bad_snapshot;
} resize_thread_arg_t;

static void *resize_writer_thread(void *arg)
{
    resize_thread_arg_t *ctx = (resize_thread_arg_t *)arg;
    struct winsize mode_a = { .ws_row = 25, .ws_col = 80, .ws_xpixel = 640, .ws_ypixel = 480 };
    struct winsize mode_b = { .ws_row = 50, .ws_col = 160, .ws_xpixel = 1280, .ws_ypixel = 960 };

    while (!__atomic_load_n(&ctx->reader_ready, __ATOMIC_ACQUIRE) &&
           !__atomic_load_n(&ctx->stop, __ATOMIC_RELAXED)) {}
    for (int i = 0; i < CONCURRENT_ITERS &&
         !__atomic_load_n(&ctx->stop, __ATOMIC_RELAXED); i++) {
        struct winsize *ws = (i & 1) ? &mode_a : &mode_b;
        int rc = fd_ioctl(ctx->fm, TIOCSWINSZ, ws);
        if (rc != 0) {
            ctx->write_error = rc;
            __atomic_store_n(&ctx->stop, true, __ATOMIC_RELAXED);
            break;
        }
        ctx->write_count++;
    }
    return NULL;
}

static void *resize_reader_thread(void *arg)
{
    resize_thread_arg_t *ctx = (resize_thread_arg_t *)arg;
    for (int i = 0; i < ctx->read_iterations &&
         !__atomic_load_n(&ctx->stop, __ATOMIC_RELAXED); i++) {
        struct winsize ws = {0};
        int rc = fd_ioctl(ctx->fs, TIOCGWINSZ, &ws);
        if (rc != 0) {
            ctx->read_error = rc;
            __atomic_store_n(&ctx->stop, true, __ATOMIC_RELAXED);
            break;
        }
        ctx->read_count++;

        bool is_a = (ws.ws_row == 25 && ws.ws_col == 80 && ws.ws_xpixel == 640 && ws.ws_ypixel == 480);
        bool is_b = (ws.ws_row == 50 && ws.ws_col == 160 && ws.ws_xpixel == 1280 && ws.ws_ypixel == 960);
        if (!is_a && !is_b) {
            ctx->torn_count++;
            ctx->bad_snapshot = ws;
            __atomic_store_n(&ctx->stop, true, __ATOMIC_RELAXED);
            break;
        }
        __atomic_store_n(&ctx->reader_ready, true, __ATOMIC_RELEASE);
    }
    return NULL;
}

TEST_FUNC(test_concurrent_resize_consistency)
{
    reset_test_state();
    pty_t *pty = pty_alloc();
    assert_true(pty != NULL);
    if (!pty) return;

    file_t fm, fs;
    init_test_files(pty, &fm, &fs);

    /* The reader accepts A/B, so publish A before either worker can run. */
    struct winsize initial = {25, 80, 640, 480};
    assert_eq(0, fd_ioctl(&fm, TIOCSWINSZ, &initial));

    resize_thread_arg_t ctx = {
        .fm = &fm,
        .fs = &fs,
        .stop = false,
        .torn_count = 0,
        .read_iterations = 1,
    };

    host_pthread_t th_writer, th_reader;
    /* Force a read before any writer runs; creation order alone cannot
     * guarantee that the writer has already published an A/B window. */
    int rc = pthread_create(&th_reader, NULL, resize_reader_thread, &ctx);
    assert_eq(0, rc);
    if (rc != 0) return;
    rc = pthread_join(th_reader, NULL);
    assert_eq(0, rc);
    if (rc != 0) return;
    if (ctx.torn_count)
        printf("reader-first unexpected winsize: %u,%u,%u,%u\n",
               ctx.bad_snapshot.ws_row, ctx.bad_snapshot.ws_col,
               ctx.bad_snapshot.ws_xpixel, ctx.bad_snapshot.ws_ypixel);
    assert_eq(0, ctx.torn_count);
    assert_eq(0, ctx.read_error);
    assert_eq(1, ctx.read_count);
    __atomic_store_n(&ctx.stop, false, __ATOMIC_RELAXED);
    __atomic_store_n(&ctx.reader_ready, false, __ATOMIC_RELAXED);
    ctx.torn_count = 0;
    ctx.read_count = 0;
    ctx.read_iterations = CONCURRENT_ITERS;

    rc = pthread_create(&th_writer, NULL, resize_writer_thread, &ctx);
    assert_eq(0, rc);
    if (rc != 0) return;
    rc = pthread_create(&th_reader, NULL, resize_reader_thread, &ctx);
    assert_eq(0, rc);
    if (rc != 0) {
        __atomic_store_n(&ctx.stop, true, __ATOMIC_RELAXED);
        pthread_join(th_writer, NULL);
        return;
    }

    assert_eq(0, pthread_join(th_writer, NULL));
    __atomic_store_n(&ctx.stop, true, __ATOMIC_RELAXED);
    assert_eq(0, pthread_join(th_reader, NULL));

    if (ctx.torn_count)
        printf("concurrent unexpected winsize: %u,%u,%u,%u\n",
               ctx.bad_snapshot.ws_row, ctx.bad_snapshot.ws_col,
               ctx.bad_snapshot.ws_xpixel, ctx.bad_snapshot.ws_ypixel);
    assert_eq(0, ctx.torn_count);
    assert_eq(0, ctx.read_error);
    assert_eq(0, ctx.write_error);
    assert_true(ctx.read_count > 0);
    assert_eq(CONCURRENT_ITERS, ctx.write_count);
}

static struct termios termios_pattern(unsigned seed)
{
    struct termios t = {0};
    t.c_iflag = seed;
    t.c_oflag = seed + 1;
    t.c_cflag = seed + 2;
    t.c_lflag = seed + 3;
    t.c_line = seed;
    for (unsigned i = 0; i < NCCS; i++) t.c_cc[i] = seed + i;
    t.__c_ispeed = seed + 100;
    t.__c_ospeed = seed + 200;
    return t;
}

TEST_FUNC(test_termios_set_commits_inside_state_lock)
{
    const int commands[] = {TCSETS, TCSETSW};
    for (unsigned i = 0; i < 2; i++) {
        reset_test_state();
        pty_t pty = {0};
        spin_init(&pty.state_lock);
        file_t fm, fs;
        init_test_files(&pty, &fm, &fs);
        g_term_before = termios_pattern(10);
        g_term_after = termios_pattern(70);
        pty.term = g_term_before;
        g_observe_termios = true;
        int rc = fd_ioctl(&fs, commands[i], &g_term_after);
        g_observe_termios = false;
        assert_eq(0, rc);
        assert_true(termios_equal(&pty.term, &g_term_after));
        /* Two acquisitions: the SIGTTOU background snapshot (released
         * before any signal may post, matching the TIOCSPGRP shape)
         * plus the commit itself.  The commit lands in the final
         * hold, so the last release observes the after-state. */
        assert_eq(2, g_state_acquires);
        assert_eq(2, g_state_releases);
        assert_true(g_term_at_acquire_ok);
        assert_true(g_term_at_release_ok);
        assert_eq(0, g_copy_while_locked);
        assert_eq(1, pty.state_lock.lock);
    }
}

TEST_FUNC(test_termios_get_uses_stable_snapshot)
{
    for (unsigned master = 0; master < 2; master++) {
        reset_test_state();
        pty_t pty = {0};
        spin_init(&pty.state_lock);
        file_t fm, fs;
        init_test_files(&pty, &fm, &fs);
        struct termios original = termios_pattern(10), out = {0};
        pty.term = original;
        g_copy_update = termios_pattern(70);
        g_update_during_copy = true;
        int rc = fd_ioctl(master ? &fm : &fs, TCGETS, &out);
        assert_eq(0, rc);
        assert_eq(0, g_copy_update_rc);
        assert_false(g_update_during_copy);
        assert_true(termios_equal(&original, &out));
        assert_true(termios_equal(&g_copy_update, &pty.term));

        /* Ordinary reads use one lock and copy to user after unlocking. */
        g_term_before = g_term_after = g_copy_update;
        g_observe_termios = true;
        rc = fd_ioctl(master ? &fm : &fs, TCGETS, &out);
        g_observe_termios = false;
        assert_eq(0, rc);
        assert_true(termios_equal(&g_copy_update, &out));
        assert_eq(1, g_state_acquires);
        assert_eq(1, g_state_releases);
        assert_true(g_term_at_acquire_ok);
        assert_true(g_term_at_release_ok);
        assert_eq(0, g_copy_while_locked);
    }
}

TEST_FUNC(test_termios_faults_preserve_state)
{
    reset_test_state();
    pty_t pty = {0};
    spin_init(&pty.state_lock);
    file_t fm, fs;
    init_test_files(&pty, &fm, &fs);
    struct termios original = termios_pattern(10);
    struct termios replacement = termios_pattern(70), out;
    pty.term = original;
    const int commands[] = {TCSETS, TCSETSW};
    g_observe_termios = true;
    for (unsigned i = 0; i < 2; i++) {
        assert_eq(-EFAULT, fd_ioctl(&fs, commands[i], NULL));
        g_user_range_valid = false;
        assert_eq(-EFAULT, fd_ioctl(&fs, commands[i], &replacement));
        g_user_range_valid = true;
        g_inject_copy_from_fault = true;
        assert_eq(-EFAULT, fd_ioctl(&fs, commands[i], &replacement));
        g_inject_copy_from_fault = false;
        assert_true(termios_equal(&original, &pty.term));
    }
    assert_eq(0, g_state_acquires);
    assert_eq(0, g_state_releases);
    for (unsigned master = 0; master < 2; master++) {
        file_t *f = master ? &fm : &fs;
        assert_eq(-EFAULT, fd_ioctl(f, TCGETS, NULL));
        g_user_writable_ok = false;
        assert_eq(-EFAULT, fd_ioctl(f, TCGETS, &out));
        g_user_writable_ok = true;
        g_inject_copy_to_fault = true;
        assert_eq(-EFAULT, fd_ioctl(f, TCGETS, &out));
        g_inject_copy_to_fault = false;
        assert_eq(1, pty.state_lock.lock);
        assert_true(termios_equal(&original, &pty.term));
    }
    g_observe_termios = false;
    assert_eq(0, g_copy_while_locked);
}

TEST_FUNC(test_pty_struct_pgrp_field)
{
    pty_t pty;
    memset(&pty, 0, sizeof(pty));
    pty.pgrp = 42;
    assert_eq(42, pty.pgrp);
}

/* ═══════════════════════════════════════════════════════════════
 *  TEST: the PTY slave node must survive the PTY it was created for
 *
 *  devfs has no unregister API: a device node lives until the system
 *  reboots.  "/dev/pts{N}" is a permanent binding to &pty_table[N],
 *  so it is registered ONCE by pty_init.  Registering it again on
 *  every master open made the second master fail with -EEXIST, and
 *  every later open("/dev/ptmx") failed — a terminal that restarted
 *  could never get its PTY back.
 * ═══════════════════════════════════════════════════════════════ */
TEST_FUNC(test_ptmx_reopen_after_master_release)
{
    mock_devfs_reset();

    int rc = pty_init();
    assert_eq(0, rc);
    if (rc != 0) return;

    /* pty_init registers /dev/ptmx plus one node per PTY slot. */
    assert_eq(PTY_MAX + 1, g_devfs_name_count);
    const struct devfs_ops *ptmx_ops = mock_devfs_find("ptmx");
    assert_not_null(ptmx_ops);
    if (!ptmx_ops) return;

    file_t *master = NULL;
    rc = ptmx_ops->open("/dev/ptmx", &master);
    assert_eq(0, rc);
    assert_not_null(master);
    if (!master) return;
    assert_eq(FD_PTY_MASTER, master->type);
    assert_true(pty_table[0].allocated);

    /* A master open must not register a device node: the slave node
     * is already bound to this slot. */
    assert_eq(PTY_MAX + 1, g_devfs_name_count);

    /* The master is released without ever opening the slave, so the
     * PTY slot goes back to the pool. */
    file_put(master);
    assert_false(pty_table[0].allocated);

    /* The next master must get the PTY again — this is the terminal
     * restart path that used to fail with -EEXIST. */
    file_t *master2 = NULL;
    rc = ptmx_ops->open("/dev/ptmx", &master2);
    assert_eq(0, rc);
    assert_not_null(master2);
    if (!master2) return;
    assert_eq(FD_PTY_MASTER, master2->type);
    assert_true(pty_table[0].allocated);
    file_put(master2);
}


/* ═══════════════════════════════════════════════════════════════
 *  TEST: PTY slave write applies OPOST | ONLCR (\n -> \r\n)
 * ═══════════════════════════════════════════════════════════════ */
TEST_FUNC(test_pty_slave_write_onlcr)
{
    reset_test_state();
    pty_t *pty = pty_alloc();
    assert_not_null(pty);
    if (!pty) return;

    file_t fm, fs;
    init_test_files(pty, &fm, &fs);

    /* Default termios has OPOST | ONLCR enabled. */
    const char *msg = "hello\nworld\n";
    int64_t wr = fd_write(&fs, msg, 12);
    /* Must return exact input byte count (12), not expanded count (14). */
    assert_eq(12, wr);

    char out[32] = {0};
    int64_t rd = fd_read(&fm, out, sizeof(out));
    assert_eq(14, rd);
    assert_eq(0, memcmp(out, "hello\r\nworld\r\n", 14));

    /* Disabling ONLCR must pass '\n' through verbatim. */
    struct termios tio;
    assert_eq(0, fd_ioctl(&fs, TCGETS, &tio));
    tio.c_oflag &= ~((tcflag_t)ONLCR);
    assert_eq(0, fd_ioctl(&fs, TCSETS, &tio));

    wr = fd_write(&fs, msg, 12);
    assert_eq(12, wr);
    memset(out, 0, sizeof(out));
    rd = fd_read(&fm, out, sizeof(out));
    assert_eq(12, rd);
    assert_eq(0, memcmp(out, msg, 12));

    /* Disabling OPOST (even with ONLCR set) must pass '\n' through verbatim. */
    tio.c_oflag = ONLCR;
    assert_eq(0, fd_ioctl(&fs, TCSETS, &tio));
    wr = fd_write(&fs, msg, 12);
    assert_eq(12, wr);
    memset(out, 0, sizeof(out));
    rd = fd_read(&fm, out, sizeof(out));
    assert_eq(12, rd);
    assert_eq(0, memcmp(out, msg, 12));

    /* Re-enable OPOST | ONLCR and verify copy_from_user fault returns -EFAULT. */
    tio.c_oflag = OPOST | ONLCR;
    assert_eq(0, fd_ioctl(&fs, TCSETS, &tio));
    g_inject_copy_from_fault = true;
    assert_eq(-EFAULT, fd_write(&fs, msg, 12));
    g_inject_copy_from_fault = false;

    /* Boundary check: exactly 2 bytes free accepts '\n' as atomic "\r\n". */
    char fill[PIPE_SIZE - 3];
    memset(fill, 'x', sizeof(fill));
    assert_eq((int64_t)sizeof(fill), fd_write(&fs, fill, sizeof(fill)));
    assert_eq(1, fd_write(&fs, "\n", 1));
    char drain[PIPE_SIZE];
    int64_t got = fd_read(&fm, drain, sizeof(drain));
    assert_eq((int64_t)(sizeof(fill) + 2), got);
    assert_eq('\r', drain[got - 2]);
    assert_eq('\n', drain[got - 1]);

    pipe_free(pty->master_to_slave);
    pipe_free(pty->slave_to_master);
    pty->allocated = false;
}

/* ═══════════════════════════════════════════════════════════════
 *  TEST: TIOCSCTTY binds ctty + pty->pgrp so TIOCSWINSZ sends SIGWINCH
 * ═══════════════════════════════════════════════════════════════ */
TEST_FUNC(test_pty_tiocsctty_sets_pgrp_and_sigwinch)
{
    reset_test_state();
    pty_t *pty = pty_alloc();
    assert_not_null(pty);
    if (!pty) return;

    file_t fm, fs;
    init_test_files(pty, &fm, &fs);
    assert_eq(0, pty->pgrp);

    current->ctty_type = 0;
    current->ctty = NULL;
    current->pgrp = 777;

    assert_eq(0, fd_ioctl(&fs, TIOCSCTTY, NULL));
    assert_eq(CTTY_PTY, current->ctty_type);
    assert_eq((uintptr_t)pty, (uintptr_t)current->ctty);
    assert_eq(777, pty->pgrp);

    /* Master TIOCSWINSZ now delivers SIGWINCH to pgrp 777 with state_lock unlocked. */
    struct winsize ws = { .ws_row = 40, .ws_col = 120, .ws_xpixel = 960, .ws_ypixel = 640 };
    assert_eq(0, fd_ioctl(&fm, TIOCSWINSZ, &ws));
    assert_eq(1, g_signal_call_count);
    assert_eq(777, g_signal_last_target);
    assert_eq(SIGWINCH, g_signal_last_sig);
    assert_eq(0, g_signal_state_lock_held_at_call);

    /* Calling TIOCSCTTY with current->pgrp == 0 must not clobber existing pgrp. */
    current->pgrp = 0;
    assert_eq(0, fd_ioctl(&fs, TIOCSCTTY, NULL));
    assert_eq(777, pty->pgrp);

    pipe_free(pty->master_to_slave);
    pipe_free(pty->slave_to_master);
    pty->allocated = false;
}

HOST_CASE(pty_winsize, test_master_slave_winsize, NULL, test_master_slave_winsize, NULL);
HOST_CASE(pty_winsize, test_winsize_no_signal_when_unchanged, NULL, test_winsize_no_signal_when_unchanged, NULL);
HOST_CASE(pty_winsize, test_winsize_signal_on_each_field_change, NULL, test_winsize_signal_on_each_field_change, NULL);
HOST_CASE(pty_winsize, test_winsize_pgrp_zero_no_signal, NULL, test_winsize_pgrp_zero_no_signal, NULL);
HOST_CASE(pty_winsize, test_winsize_user_fault, NULL, test_winsize_user_fault, NULL);
HOST_CASE(pty_winsize, test_master_pgrp_support, NULL, test_master_pgrp_support, NULL);
HOST_CASE(pty_winsize, test_master_tcgets_regression, NULL, test_master_tcgets_regression, NULL);
HOST_CASE(pty_winsize, test_concurrent_resize_consistency, NULL, test_concurrent_resize_consistency, NULL);
HOST_CASE(pty_winsize, test_termios_set_commits_inside_state_lock, NULL, test_termios_set_commits_inside_state_lock, NULL);
HOST_CASE(pty_winsize, test_termios_get_uses_stable_snapshot, NULL, test_termios_get_uses_stable_snapshot, NULL);
HOST_CASE(pty_winsize, test_termios_faults_preserve_state, NULL, test_termios_faults_preserve_state, NULL);
HOST_CASE(pty_winsize, test_pty_struct_pgrp_field, NULL, test_pty_struct_pgrp_field, NULL);
HOST_CASE(pty_winsize, test_ptmx_reopen_after_master_release, NULL, test_ptmx_reopen_after_master_release, NULL);
HOST_CASE(pty_winsize, test_pty_slave_write_onlcr, NULL, test_pty_slave_write_onlcr, NULL);
TEST_FUNC(test_pty_alloc_default_isig_and_tiocspgrp_validation)
{
    reset_test_state();
    pty_t *pty = pty_alloc();
    assert_true(pty != NULL);

    /* pty_alloc defaults: ISIG enabled with VINTR=3, VQUIT=28, VSUSP=26 */
    assert_true((pty->term.c_lflag & ISIG) != 0);
    assert_eq(0, (int)(pty->term.c_lflag & (ICANON | ECHO)));
    assert_eq(3, (int)pty->term.c_cc[VINTR]);
    assert_eq(28, (int)pty->term.c_cc[VQUIT]);
    assert_eq(26, (int)pty->term.c_cc[VSUSP]);

    file_t fm, fs;
    init_test_files(pty, &fm, &fs);

    /* Negative pgid rejected with -EINVAL */
    pid_t neg_pg = -5;
    assert_eq(-EINVAL, fd_ioctl(&fs, TIOCSPGRP, &neg_pg));

    /* Cross-session pgid rejected with -EPERM */
    task_t other_sess;
    memset(&other_sess, 0, sizeof(other_sess));
    other_sess.pid = 888;
    other_sess.pgrp = 888;
    other_sess.session = 999; /* different from current->session (10) */
    list_add_to_before(&init_task_union.task.list, &other_sess.list);

    pid_t bad_pg = 888;
    assert_eq(-EPERM, fd_ioctl(&fs, TIOCSPGRP, &bad_pg));

    /* Same-session pgid accepted */
    task_t same_sess;
    memset(&same_sess, 0, sizeof(same_sess));
    same_sess.pid = 777;
    same_sess.pgrp = 777;
    same_sess.session = 10;
    list_add_to_before(&init_task_union.task.list, &same_sess.list);

    pid_t ok_pg = 777;
    assert_eq(0, fd_ioctl(&fs, TIOCSPGRP, &ok_pg));
    assert_eq(777, pty->pgrp);

    list_del_init(&other_sess.list);
    list_del_init(&same_sess.list);
    pipe_free(pty->master_to_slave);
    pipe_free(pty->slave_to_master);
    pty->allocated = false;
}

HOST_CASE(pty_winsize, test_pty_tiocsctty_sets_pgrp_and_sigwinch, NULL, test_pty_tiocsctty_sets_pgrp_and_sigwinch, NULL);
HOST_CASE(pty_winsize, test_pty_alloc_default_isig_and_tiocspgrp_validation, NULL, test_pty_alloc_default_isig_and_tiocspgrp_validation, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
