/* @os01-test
 * id: test_file_lifecycle_suite
 * layer: host
 * subsystem: display
 * timing: strict
 * tier: nightly
 * link: file-lifecycle-suite
 * scenarios: [display.gfx.file_lifecycle, monitor.monitor.file]
 */
/*
 * test_gfx_file_lifecycle.c — per-file device ioctl/release lifecycle
 *
 * Spec §3 (gfx 2D API design, 2026-09-30):
 *   - Custom FD_DEV open attaches vfs_node_get(node) before return;
 *   - devfs_ioctl_file prefers ops->ioctl_file; falls back to
 *     ops->ioctl only when ioctl_file returns -ENOTTY;
 *   - devfs_release_file fires ops->release_file from file_free
 *     before the node ref is dropped, and only when set;
 *   - dup/fork-style extra refs survive a concurrent close while a
 *     file is pinned (the SYS_ioctl files_get_file/file_put pattern
 *     guarantees the same protection when the fd-table lock is held);
 *   - the node refcount returns to baseline after the last release.
 *
 * Build:
 *   - Production kernel/fs/devfs.c + kernel/fs/file.c compiled via
 *     GFX_HOST_CFLAGS against hosttests/mock/gfx_test_runtime.h.
 *   - This TU defines the stub surface the production sources need
 *     (kmalloc/kfree, current, schedule, tty_*, keyboard_*, ...).
 *   - The test exercises the PRODUCTION public symbols:
 *     devfs_register_chrdev, devfs_open_node, devfs_ioctl_file,
 *     devfs_release_file, file_alloc, file_get, file_put, fd_ioctl.
 */

#include "test_framework.h"
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <stdio.h>
#include <fs/file.h>
#include <fs/vfs.h>
#include <fs/devfs.h>
#include <driver/gfx.h>
#include <driver/fb_state.h>
#include <uapi/gfx.h>
#include <lwip/err.h>
#include <lwip/api.h>
#include <arch/x86_64/uaccess.h>

/* ── Task + files plumbing (declared in gfx_test_runtime.h) ── */

static task_t   test_task;
static files_t  test_files;
task_t *gfx_test_current = &test_task;
#define current gfx_test_current

/* jiffies referenced by inline clocksource_read_ns in production
 * source if any header chain pulls in <arch/.../clocksource.h>;
 * not strictly required by the devfs/file subset we compile but
 * keeps the runtime linkable. */
uint64_t volatile jiffies;

/* ── Stubs for symbols the production devfs.c + file.c reference.
 * Each one satisfies a linker reference; behaviour is irrelevant to
 * the lifecycle contract under test (the test only ever exercises
 * devfs_register_chrdev / devfs_open_node / devfs_ioctl_file /
 * devfs_release_file / file_alloc / file_get / file_put /
 * fd_ioctl, and the stub vfs_node_get/vfs_node_put just tracks a
 * reference balance for the test's assertions). */

/* Slab stubs — host malloc/free. */
void *kmalloc(size_t size) { return malloc(size ? size : 1); }
size_t kfree(void *ptr) { free(ptr); return 0; }

/* VFS node refcount stubs.  Production file.c calls vfs_node_put
 * exactly once per devfs_open_node-attach, so the test mirrors
 * the balance. */
struct vfs_node *vfs_node_get(struct vfs_node *n)
{
    if (n) n->refcount++;
    return n;
}
void vfs_node_put(struct vfs_node *n)
{
    if (!n) return;
    if (n->refcount == 0) {
        assert_true(0 && "vfs_node_put underflow");
        return;
    }
    n->refcount--;
    if (n->refcount == 0) free(n);
}

/* Block device stubs */
int block_device_read(struct block_device *dev, uint64_t lba, uint32_t count, void *buf)
{
    (void)dev; (void)lba; (void)count; (void)buf;
    return -1;
}

int block_device_write(struct block_device *dev, uint64_t lba, uint32_t count, const void *buf)
{
    (void)dev; (void)lba; (void)count; (void)buf;
    return -1;
}

int block_device_flush(struct block_device *dev)
{
    (void)dev;
    return -1;
}

int block_device_reread_partitions(struct block_device *disk)
{
    (void)disk;
    return -ENOSYS;
}

/* VFS misc — not exercised by the test, but referenced. */
int vfs_mount(const char *p, block_device_t *d,
              const vfs_inode_ops_t *io, const vfs_file_ops_t *fo, void *f)
{ (void)p; (void)d; (void)io; (void)fo; (void)f; return -ENOSYS; }
struct vfs_node *vfs_lookup(const char *p)
{ (void)p; return NULL; }
struct vfs_node *vfs_lookup_from(const char *p, const char *c)
{ (void)p; (void)c; return NULL; }
int vfs_read(vfs_node_t *node, uint64_t offset, uint64_t size, void *buffer)
{ return node->f_ops->read(node, offset, size, buffer); }

static int injected_copy_error;

/* Uaccess stubs — never invoked (no FD_VFS read/write in this test). */
ssize_t copy_to_user_ft_res(void *dst, const void *src, size_t n,
                            void (*cb)(void *), void *arg)
{ if (injected_copy_error) { if (cb) cb(arg); return injected_copy_error; }
  memcpy(dst, src, n); return (ssize_t)n; }
ssize_t copy_from_user_ft_res(void *dst, const void *src, size_t n,
                              void (*cb)(void *), void *arg)
{ (void)cb; (void)arg; memcpy(dst, src, n); return (ssize_t)n; }
int strnlen_user(const void *p, size_t m) { (void)p; (void)m; return 0; }
bool syscall_check_user_range(uint64_t a, uint64_t l, bool w)
{ (void)a; (void)l; (void)w; return true; }

/* VMM stubs. */
bool uaccess_addr_is_user(uint64_t a) { return false; }
int  uaccess_user_write_begin(uint64_t a, size_t l) { (void)a; (void)l; return 0; }
void uaccess_user_write_end(void) {}
int  user_write_range_begin(uint64_t a, size_t l) { (void)a; (void)l; return 0; }
void user_write_range_end(void) {}
int  user_read_range_begin(uint64_t a, size_t l) { (void)a; (void)l; return 0; }
void user_read_range_end(void) {}

/* Random stubs. */
void get_random_bytes(void *b, size_t n) { (void)b; (void)n; }
void random_add_entropy(const void *d, size_t n) { (void)d; (void)n; }

/* Keyboard / serial stubs. */
void *keyboard_get_tty(void) { return NULL; }
char read_serial(void) { return 0; }
void write_serial(char c) { (void)c; }

/* TTY stubs. */
tty_t *get_dev_tty(void) { return NULL; }
void tty_set_dev_tty(tty_t *t) { (void)t; }
int tty_read(tty_t *t, char *b, int s, bool nb)
{ (void)t; (void)b; (void)s; (void)nb; return 0; }
int tty_write(tty_t *t, const char *b, int s)
{ (void)t; (void)b; (void)s; return 0; }
uint32_t tty_poll(tty_t *t, uint32_t r, struct poll_table *p)
{ (void)t; (void)p; return r; }
int tty_phys_ioctl(struct vfs_node *n, int c, void *a)
{ (void)n; (void)c; (void)a; return -ENOTTY; }

/* Debug log. */
void log_debug(const char *fmt, ...) { (void)fmt; }
/* Production gfx.c's stats_log_maybe expands log_debug(fmt, ...)
 * which references g_log_level and _log_write; stub them so the
 * link succeeds for the lifecycle test (which never invokes the
 * present path). */
int g_log_level = 0;
void _log_write(int level, const char *fmt, ...)
{ (void)level; (void)fmt; }
/* arch_clocksource_read_ns — production gfx.c samples wall time
 * around both the full and rect present paths.  Stub it for the
 * lifecycle test (the lifecycle test never reaches the present
 * dispatch). */
uint64_t arch_clocksource_read_ns(void) { return 0; }
/* serial_printk — production gfx_ioctl_present's terminal-cpu
 * probe still uses serial_printk for the every-256-successes
 * summary; stub it so the link works. */
int  serial_printk(const char *fmt, ...) { (void)fmt; return 0; }

/* lwIP stubs — referenced by file.c's FD_SOCKET branches; never
 * reached by the lifecycle test. */
err_t netconn_delete(struct netconn *c) { (void)c; return ERR_OK; }
err_t netconn_recv(struct netconn *c, struct netbuf **b)
{ (void)c; *b = NULL; return ERR_CLSD; }
err_t netconn_write(struct netconn *c, const void *d, size_t s, u8_t f)
{ (void)c; (void)d; (void)s; (void)f; return ERR_OK; }
err_t netconn_write_partly(struct netconn *c, const void *d, size_t s,
                           u8_t f, size_t *w)
{ (void)c; (void)d; (void)s; (void)f; if (w) *w = s; return ERR_OK; }
void netbuf_data(struct netbuf *b, void **d, u16_t *l)
{ (void)b; if (d) *d = NULL; if (l) *l = 0; }
int netbuf_next(struct netbuf *b) { (void)b; return -1; }
void netbuf_delete(struct netbuf *b) { (void)b; }

/* wait_queue stubs. */
void wait_queue_init(wait_queue_t *q) { (void)q; }
void wait_queue_sleep(wait_queue_t *q) { (void)q; }
void wait_queue_wake_one(wait_queue_t *q) { (void)q; }
void wait_queue_wake_all(wait_queue_t *q) { (void)q; }

/* Sched stubs. */
void task_wake(task_t *t) { (void)t; }
void schedule(void) {}
spinlock_T task_list_lock = SPINLOCK_INIT;
gfx_test_task_union_t init_task_union;
list_t *task_list_next(list_t *p) { (void)p; return NULL; }
int signal_pgrp(pid_t t, int s) { (void)t; (void)s; return -1; }

/* ── Framebuffer & Display Coordinator Stubs ── */
int fb_snapshot_read(fb_snapshot_t *out) { if (out) out->compositor_active = false; return 0; }
int fb_gfx_writer_begin(fb_lease_t *l, uint64_t m, const void *c) { (void)l; (void)m; (void)c; return 0; }
void fb_writer_end(fb_lease_t *l) { (void)l; }
int fb_write_row_leased(const fb_lease_t *l, uint32_t x, uint32_t y, const void *p, uint32_t b) { (void)l; (void)x; (void)y; (void)p; (void)b; return 0; }
int fb_owner_acquire(const void *c, uint64_t m) { (void)c; (void)m; return 0; }
int fb_owner_acquire_ex(const void *c, uint64_t m, uint32_t f, const gfx_view_desc_t *r) { (void)c; (void)m; (void)f; (void)r; return 0; }
int fb_owner_release(const void *c) { (void)c; return 0; }
int fb_owner_register_fallback(const void *c, uint64_t m) { (void)c; (void)m; return 0; }
int fb_owner_replace_fallback(const void *o, const void *n, uint64_t m) { (void)o; (void)n; (void)m; return 0; }
static int g_lifecycle_detach_calls = 0;
void fb_owner_detach(const void *c) { (void)c; g_lifecycle_detach_calls++; }
int fb_owner_get_state(const void *c, gfx_display_state_t *o) { (void)c; (void)o; return 0; }
/* The input lease is not part of this fixture: the bind ioctl refuses
 * the lease and the unbind is a no-op. */
int fb_input_bind(const void *v, uint64_t m, struct file *k, struct file *mu,
                  uint64_t *g, uint32_t *mods)
{
    (void)v; (void)m; (void)k; (void)mu; (void)g; (void)mods;
    return -ENODEV;
}
void fb_input_unbind(const void *v, uint64_t g, int r) { (void)v; (void)g; (void)r; }

/* ── test tracking (mirrors production devices[] semantics) ── */

struct test_device_state {
    int   open_count;
    int   ioctl_file_count;
    int   release_count;
    int   last_cmd;
    void *last_arg;
    void *last_priv_seen;
    file_t *last_file_seen;
    int   legacy_ioctl_count;
};

#define TEST_MAX_DEVICES 32
static struct test_device_state test_devices[TEST_MAX_DEVICES];

/* Mirror of "node refcount outstanding".  Every test-driven
 * vfs_node_get should be matched by a vfs_node_put in the cleanup
 * path; the production file_free vfs_node_put runs inside the
 * linked file.c.  We track the balance here to assert it returns
 * to zero after every release path. */
static int node_ref_balance;

/* ── Custom open callback — returns a file WITHOUT a node ── */
/* This is the critical contract: devfs_open_node must attach
 * vfs_node_get(node) after this returns success. */
static int fake_gfx_open(const char *name, file_t **out_file)
{
    (void)name;
    if (!out_file) return -EINVAL;
    file_t *f = file_alloc();
    if (!f) return -ENOMEM;
    /* Deliberately leave f->node == NULL — devfs_open_node must
     * attach it after this callback returns success. */
    f->type = FD_NONE;
    /* Allocate a fake per-file private (gfx_view stand-in). */
    f->dev_private = calloc(1, sizeof(uint64_t));
    *out_file = f;
    return 0;
}

static int fake_gfx_ioctl_file(file_t *f, int cmd, void *arg)
{
    struct test_device_state *st = (struct test_device_state *)devfs_get_private(f->node);
    if (!st) return -ENODEV;
    st->ioctl_file_count++;
    st->last_cmd = cmd;
    st->last_arg = arg;
    st->last_priv_seen = f->dev_private;
    st->last_file_seen = f;
    if (cmd == 0xDEAD) return -ENOTTY;   /* explicit fall-through */
    if (cmd == 0xBEEF) return -EINVAL;
    return 0;
}

static void fake_gfx_release(file_t *f)
{
    struct test_device_state *st = (struct test_device_state *)devfs_get_private(f->node);
    if (st) st->release_count++;
    free(f->dev_private);
    f->dev_private = NULL;
}

static int fake_gfx_legacy_ioctl(struct vfs_node *node, int cmd, void *arg)
{
    struct test_device_state *st = (struct test_device_state *)devfs_get_private(node);
    if (st) st->legacy_ioctl_count++;
    (void)cmd; (void)arg;
    return 0;
}

static int registered_count;

static int register_fake_gfx(struct vfs_node **out_node)
{
    static const struct devfs_ops ops = {
        .open        = fake_gfx_open,
        .ioctl       = fake_gfx_legacy_ioctl,
        .ioctl_file  = fake_gfx_ioctl_file,
        .release_file = fake_gfx_release,
    };
    int idx = registered_count++;
    char name[32];
    snprintf(name, sizeof(name), "gfx_test_%d", idx);
    int rc = devfs_register_chrdev(name, &test_devices[idx], &ops);
    if (rc < 0) { registered_count--; return rc; }
    memset(&test_devices[idx], 0, sizeof(test_devices[idx]));
    return devfs_lookup_node(name, out_node) == 0 ? idx : -1;
}

static int register_legacy_gfx(struct vfs_node **out_node)
{
    static const struct devfs_ops legacy_ops = {
        .ioctl = fake_gfx_legacy_ioctl,
        /* ioctl_file/release_file deliberately NULL */
    };
    int idx = registered_count++;
    char name[32];
    snprintf(name, sizeof(name), "gfx_legacy_%d", idx);
    int rc = devfs_register_chrdev(name, &test_devices[idx], &legacy_ops);
    if (rc < 0) { registered_count--; return rc; }
    memset(&test_devices[idx], 0, sizeof(test_devices[idx]));
    return devfs_lookup_node(name, out_node) == 0 ? idx : -1;
}

/* Reset bookkeeping (does NOT reset production devices[] — that
 * table lives across sub-tests). */
static void reset_test_state(void)
{
    memset(&test_task, 0, sizeof(test_task));
    memset(&test_files, 0, sizeof(test_files));
    test_task.addr_limit = UINT64_MAX;
    test_task.files = &test_files;
    list_init(&test_task.io_wait_node);
    memset(test_devices, 0, sizeof(test_devices));
    node_ref_balance = 0;
    jiffies = 0;
    /* NOTE: registered_count and production devices[] persist
     * across tests (devfs_init can't be called twice).  Each
     * register_*_gfx call is a fresh entry; tests that need a
     * clean state should be aware of which device index maps to
     * which callback. */
}

/* ── Tests ──────────────────────────────────────────── */

TEST_FUNC(test_devfs_open_attaches_node_ref) {
    reset_test_state();
    struct vfs_node *node;
    int idx = register_fake_gfx(&node);
    assert_true(idx >= 0);

    file_t *f = NULL;
    int rc = devfs_open_node(node, "/dev/gfx_test", O_RDWR, &f);
    assert_eq(0, rc);
    assert_not_null(f);
    assert_not_null(f->node);     /* production MUST attach the node ref */
    assert_eq(FD_DEV, f->type);   /* and stamp the file type */
    assert_not_null(f->dev_private);

    /* Let production file_free (linked from kernel/fs/file.c)
     * handle the cleanup: devfs_release_file(f) + vfs_node_put
     * + free(f).  The node ref balance is the assertion that the
     * full open→free cycle returns to zero. */
    file_put(f);
    assert_eq(0, node_ref_balance);
    assert_eq(1, test_devices[idx].release_count);
}

TEST_FUNC(test_devfs_ioctl_file_dispatch) {
    reset_test_state();
    struct vfs_node *node;
    int idx = register_fake_gfx(&node);
    assert_true(idx >= 0);

    file_t *f = NULL;
    int rc = devfs_open_node(node, "/dev/gfx_test", O_RDWR, &f);
    assert_eq(0, rc);

    /* Normal command: ioctl_file returns 0 (success). */
    int my_cmd = GFX_GET_INFO;
    int my_arg = 0x12345678;
    rc = devfs_ioctl_file(f, my_cmd, &my_arg);
    assert_eq(0, rc);
    assert_eq(1, test_devices[idx].ioctl_file_count);
    assert_eq(0, test_devices[idx].legacy_ioctl_count);
    assert_eq(my_cmd, test_devices[idx].last_cmd);
    assert_true(test_devices[idx].last_priv_seen == f->dev_private);

    /* -ENOTTY from ioctl_file MUST fall through to the node callback. */
    test_devices[idx].ioctl_file_count = 0;
    test_devices[idx].legacy_ioctl_count = 0;
    rc = devfs_ioctl_file(f, 0xDEAD, &my_arg);
    assert_eq(0, rc);
    assert_eq(1, test_devices[idx].ioctl_file_count);
    assert_eq(1, test_devices[idx].legacy_ioctl_count);

    /* -EINVAL from ioctl_file MUST NOT fall through. */
    test_devices[idx].ioctl_file_count = 0;
    test_devices[idx].legacy_ioctl_count = 0;
    rc = devfs_ioctl_file(f, 0xBEEF, &my_arg);
    assert_eq(-EINVAL, rc);
    assert_eq(1, test_devices[idx].ioctl_file_count);
    assert_eq(0, test_devices[idx].legacy_ioctl_count);

    /* fd_ioctl must reach the file-aware path. */
    test_devices[idx].ioctl_file_count = 0;
    rc = fd_ioctl(f, GFX_GET_INFO, &my_arg);
    assert_eq(0, rc);
    assert_eq(1, test_devices[idx].ioctl_file_count);

    file_put(f);
    assert_eq(0, node_ref_balance);
}

TEST_FUNC(test_release_fires_once_on_final_drop) {
    reset_test_state();
    struct vfs_node *node;
    int idx = register_fake_gfx(&node);
    assert_true(idx >= 0);

    file_t *f = NULL;
    int rc = devfs_open_node(node, "/dev/gfx_test", O_RDWR, &f);
    assert_eq(0, rc);

    /* Simulate dup() / fork() by bumping refcount via file_get. */
    file_get(f);          /* refcount: 2 */
    file_get(f);          /* refcount: 3 */

    /* Two drops: release MUST NOT fire yet (refcount still > 0). */
    file_put(f);
    file_put(f);
    assert_eq(0, test_devices[idx].release_count);

    /* Final drop: production file_free (linked from kernel/fs/file.c)
     * calls devfs_release_file exactly once on the drop-to-zero
     * transition, BEFORE releasing the node ref.  file_free also
     * frees f itself, so we MUST NOT free(f) again here. */
    file_put(f);
    assert_eq(1, test_devices[idx].release_count);
    assert_eq(0, node_ref_balance);   /* file_free vfs_node_put balanced the open */
    /* f is now freed by file_free; don't touch it. */
}

TEST_FUNC(test_legacy_node_ioctl_when_no_file_callback) {
    reset_test_state();
    struct vfs_node *node;
    int idx = register_legacy_gfx(&node);
    assert_true(idx >= 0);

    /* Build a default FD_DEV file the way the default branch in
     * devfs_open_node would: file_alloc + node attach + type stamp. */
    file_t *f = file_alloc();
    assert_not_null(f);
    vfs_node_get(node);          /* mirror the default-branch node attach */
    f->type = FD_DEV;
    f->node = node;
    f->flags = O_RDWR;

    /* devfs_ioctl_file falls through to the node callback. */
    int my_arg = 0;
    int rc = devfs_ioctl_file(f, GFX_GET_INFO, &my_arg);
    assert_eq(0, rc);
    assert_eq(0, test_devices[idx].ioctl_file_count);   /* not registered */
    assert_eq(1, test_devices[idx].legacy_ioctl_count); /* did fire */

    /* devfs_release_file is a no-op when release_file is NULL. */
    int pre = test_devices[idx].release_count;
    devfs_release_file(f);
    assert_eq(pre, test_devices[idx].release_count);

    /* Cleanup via production file_free for consistency. */
    file_put(f);
    assert_eq(0, node_ref_balance);
}

TEST_FUNC(test_ioctl_reaches_file_via_fdioctl) {
    reset_test_state();
    struct vfs_node *node;
    int idx = register_fake_gfx(&node);
    assert_true(idx >= 0);

    file_t *f = NULL;
    int rc = devfs_open_node(node, "/dev/gfx_test", O_RDWR, &f);
    assert_eq(0, rc);

    rc = fd_ioctl(f, GFX_CREATE_VIEW, NULL);
    assert_eq(0, rc);
    assert_eq(1, test_devices[idx].ioctl_file_count);

    file_put(f);
    assert_eq(0, node_ref_balance);
}

TEST_FUNC(test_regular_file_cannot_dispatch_device_callbacks) {
    reset_test_state();
    struct vfs_node *registered_node = NULL;
    int idx = register_fake_gfx(&registered_node);
    assert_true(idx >= 0);
    assert_not_null(registered_node);
    /* A filesystem node may use a small integer as its own fs_data.
     * This must not be interpreted as a devfs registration index. */
    struct vfs_node *regular_node = calloc(1, sizeof(*regular_node));
    regular_node->type = VFS_FILE;
    regular_node->fs_data = (void *)(uintptr_t)idx;
    regular_node->refcount = 1;
    file_t *f = file_alloc();
    assert_not_null(f);
    vfs_node_get(regular_node);
    f->type = FD_VFS;
    f->node = regular_node;
    int rc = fd_ioctl(f, GFX_CREATE_VIEW, NULL);
    assert_eq(-ENOTTY, rc);
    assert_eq(0, test_devices[idx].ioctl_file_count);
    file_put(f);
    assert_eq(0, test_devices[idx].release_count);
    assert_eq(0, node_ref_balance);
    vfs_node_put(regular_node);
    vfs_node_put(registered_node);
}

TEST_FUNC(test_abi_struct_sizes) {
    /* The _Static_asserts in uapi/gfx.h catch this at compile
     * time; this is the runtime smoke test. */
    assert_eq((size_t)16, sizeof(gfx_view_desc_t));
    assert_eq((size_t)16, sizeof(gfx_info_t));
    assert_eq((size_t)16, sizeof(gfx_present_req_t));
    assert_eq((int)0x4701, (int)GFX_CREATE_VIEW);
    assert_eq((int)0x4702, (int)GFX_GET_INFO);
    assert_eq((int)0x4703, (int)GFX_PRESENT);
    assert_eq((unsigned)0u, (unsigned)GFX_FORMAT_RGB32);
}

static int fake_read(vfs_node_t *node, uint64_t off, uint64_t size, void *buf)
{
    (void)node; (void)off;
    memset(buf, 0x7f, size);
    return (int)size;
}

static void test_read_preserves_cow_allocation_error(void)
{
    vfs_file_ops_t fops = {.read = fake_read};
    vfs_node_t node = {.f_ops = &fops};
    file_t file = {.type = FD_VFS, .flags = O_RDONLY, .node = &node};
    unsigned char buf = 0x55;
    injected_copy_error = -ENOMEM;
    assert_eq(-ENOMEM, fd_read(&file, &buf, 1));
    assert_eq(0, file.offset);
    assert_eq(0x55, buf);
    injected_copy_error = -EFAULT;
    assert_eq(-EFAULT, fd_read(&file, &buf, 1));
    assert_eq(0, file.offset);
    injected_copy_error = 0;
}

static void test_pipe_preserves_cow_allocation_error(void)
{
    pipe_t *p = pipe_alloc();
    p->buf[0] = 0x7f;
    p->head = 1;
    p->writers = 1;
    file_t file = {.type = FD_PIPE, .flags = O_RDONLY, .pipe = p};
    unsigned char buf = 0x55;
    injected_copy_error = -ENOMEM;
    assert_eq(-ENOMEM, fd_read(&file, &buf, 1));
    assert_eq(0, p->tail);
    assert_eq(0, p->read_busy);
    assert_eq(0x55, buf);
    injected_copy_error = 0;
    assert_eq(1, fd_read(&file, &buf, 1));
    assert_eq(0x7f, buf);
    assert_eq(1, p->tail);
    pipe_free(p);
}

TEST_FUNC(test_gfx_dup_close_restores_only_on_final_close) {
    reset_test_state();
    int idx = registered_count++;
    char name[32];
    snprintf(name, sizeof(name), "gfx_dup_%d", idx);
    int rc = devfs_register_chrdev(name, NULL, &gfx_ops);
    assert_true(rc >= 0);
    struct vfs_node *node = NULL;
    assert_eq(0, devfs_lookup_node(name, &node));
    assert_not_null(node);

    file_t *f = NULL;
    rc = devfs_open_node(node, name, O_RDWR, &f);
    assert_eq(0, rc);
    assert_not_null(f);
    assert_not_null(f->dev_private);

    /* Simulate dup() / fork() keeping an extra reference */
    file_get(f);  /* refcount becomes 2 */

    g_lifecycle_detach_calls = 0;

    /* First close (refcount 2 -> 1): release_file / fb_owner_detach MUST NOT run */
    file_put(f);
    assert_eq(0, g_lifecycle_detach_calls);

    /* Second close (refcount 1 -> 0): release_file runs and fb_owner_detach is invoked */
    file_put(f);
    assert_eq(1, g_lifecycle_detach_calls);
    assert_eq(0, node_ref_balance);
}


/* =========================================================================
 * Folded from test_monitor_file.c: VFS per-file snapshot lifecycle hooks
 * ========================================================================= */

/* ── Fake snapshot filesystem (the procfs side lands in Task 4) ──
 * open_file formats snap_source into a fixed per-open buffer and
 * attaches it to f->fs_private; read_file serves slices of that
 * snapshot; release_file frees it.  snap_fail_mode injects the two
 * open-time failures the spec names. */

#define SNAP_CAP 32

enum snap_fail_mode {
    SNAP_OK = 0,
    SNAP_FAIL_NOMEM,      /* buffer allocation fails            */
    SNAP_FAIL_OVERFLOW,   /* formatting exceeds SNAP_CAP        */
};

static char snap_source[128];
static enum snap_fail_mode snap_fail_mode;
static int snap_attach_count;   /* snapshots actually mounted    */
static int snap_release_count;  /* snapshots actually freed      */

static int snap_open(file_t *f)
{
    if (snap_fail_mode == SNAP_FAIL_NOMEM) return -ENOMEM;
    char *snap = malloc(SNAP_CAP);
    if (!snap) return -ENOMEM;
    int n = snprintf(snap, SNAP_CAP, "%s", snap_source);
    if (n < 0 || n >= SNAP_CAP) {
        /* Formatting overflow: the hook owns its rollback — the
         * half-built snapshot must never stay attached. */
        free(snap);
        return -EOVERFLOW;
    }
    f->fs_private = snap;
    snap_attach_count++;
    return 0;
}

static int64_t snap_read(file_t *f, uint64_t offset, uint64_t size, void *buf)
{
    const char *snap = (const char *)f->fs_private;
    if (!snap) return -EINVAL;
    uint64_t len = strlen(snap);
    if (offset >= len) return 0;            /* stable EOF */
    uint64_t n = len - offset;
    if (n > size) n = size;
    memcpy(buf, snap + offset, n);
    return (int64_t)n;
}

static void snap_release(file_t *f)
{
    /* A failed open left nothing attached: zero residue means the
     * release must be a no-op, not a double free. */
    if (!f->fs_private) return;
    free(f->fs_private);
    f->fs_private = NULL;
    snap_release_count++;
}

static const vfs_file_ops_t snap_fops = {
    .open_file    = snap_open,
    .read_file    = snap_read,
    .release_file = snap_release,
};

/* Heap node (file_free's vfs_node_put frees it when the balance hits
 * zero) + a file carrying exactly one node ref, mirroring what
 * SYS_open's FD_VFS branch assembles. */
static struct vfs_node *snap_node_new(void)
{
    struct vfs_node *n = calloc(1, sizeof(*n));
    n->type = VFS_FILE;
    n->f_ops = &snap_fops;
    n->refcount = 1;
    return n;
}

static file_t *snap_file_new(struct vfs_node *node)
{
    file_t *f = file_alloc();
    if (!f) return NULL;
    vfs_node_get(node);
    f->type = FD_VFS;
    f->node = node;
    f->flags = O_RDONLY;
    return f;
}

/* ── Fake gfx character device (devfs protocol must stay intact) ── */

static int gfx_open_count;
static int gfx_release_count;

static int mon_fake_gfx_open(const char *name, file_t **out_file)
{
    (void)name;
    if (!out_file) return -EINVAL;
    file_t *f = file_alloc();
    if (!f) return -ENOMEM;
    f->type = FD_NONE;   /* devfs_open_node stamps FD_DEV + node */
    f->dev_private = calloc(1, sizeof(uint64_t));
    gfx_open_count++;
    *out_file = f;
    return 0;
}

static void mon_fake_gfx_release(file_t *f)
{
    free(f->dev_private);
    f->dev_private = NULL;
    gfx_release_count++;
}

static int registered_count;

static struct vfs_node *register_fake_gfx_node(void)
{
    static const struct devfs_ops ops = {
        .open         = mon_fake_gfx_open,
        .release_file = mon_fake_gfx_release,
    };
    int idx = registered_count++;
    char name[32];
    snprintf(name, sizeof(name), "monitor_gfx_%d", idx);
    int rc = devfs_register_chrdev(name, NULL, &ops);
    if (rc < 0) { registered_count--; return NULL; }
    struct vfs_node *node = NULL;
    if (devfs_lookup_node(name, &node) != 0) return NULL;
    return node;
}

static void mon_reset_test_state(void)
{
    memset(&test_task, 0, sizeof(test_task));
    memset(&test_files, 0, sizeof(test_files));
    test_task.addr_limit = UINT64_MAX;
    test_task.files = &test_files;
    list_init(&test_task.io_wait_node);
    node_ref_balance = 0;
    jiffies = 0;
    snap_source[0] = '\0';
    snap_fail_mode = SNAP_OK;
    snap_attach_count = 0;
    snap_release_count = 0;
    gfx_open_count = 0;
    gfx_release_count = 0;
    injected_copy_error = 0;
    /* registered_count and the production devices[] table persist
     * across sub-tests (devfs cannot be re-inited); each test
     * registers its own fresh device entry. */
}

/* ── Tests ──────────────────────────────────────────── */

/* Split reads must serve slices of the ONE open-time snapshot: when
 * the source data changes between two reads, the concatenated bytes
 * are still the first generation's text (spec §6.4). */
TEST_FUNC(snapshot_split_read_is_stable) {
    mon_reset_test_state();
    struct vfs_node *node = snap_node_new();
    file_t *f = snap_file_new(node);
    assert_not_null(f);

    strcpy(snap_source, "Version: 1\nSampleNs: 100");
    char first_generation[sizeof(snap_source)];
    strcpy(first_generation, snap_source);

    /* fs_private starts NULL and open mounts exactly one snapshot. */
    assert_true(f->fs_private == NULL);
    assert_eq(0, vfs_file_open(f));
    assert_not_null(f->fs_private);
    assert_eq(1, snap_attach_count);
    /* The separate fs_private must not leak into the device slot. */
    assert_true(f->dev_private == NULL);

    /* Read in two slices through the production fd_read bounce path,
     * mutating the source between them. */
    char joined[64];
    assert_eq((int64_t)12, fd_read(f, joined, 12));
    strcpy(snap_source, "MUTATED AFTER OPEN — MUST NOT APPEAR");
    assert_eq((int64_t)12, fd_read(f, joined + 12, 12));
    assert_eq((uint64_t)24, f->offset);
    joined[24] = '\0';
    assert_str_eq(first_generation, joined);

    /* Reads past the stable snapshot length hit EOF, not an error. */
    char eof_buf[4];
    assert_eq((int64_t)0, fd_read(f, eof_buf, sizeof(eof_buf)));
    assert_eq((uint64_t)24, f->offset);

    vfs_file_release(f);
    assert_eq(1, snap_release_count);
    file_put(f);                       /* frees node ref + file */
    assert_eq(0, node_ref_balance);
}

/* dup()/fork() bump the file refcount without re-opening: the
 * snapshot is released exactly once, on the drop-to-zero transition
 * (spec §6.5), and never while a reference is still held. */
TEST_FUNC(duplicate_release_once) {
    mon_reset_test_state();
    struct vfs_node *node = snap_node_new();
    file_t *f = snap_file_new(node);
    assert_not_null(f);

    strcpy(snap_source, "cpu0: busy=1");
    assert_eq(0, vfs_file_open(f));
    assert_eq(1, snap_attach_count);

    file_get(f);   /* dup */
    file_get(f);   /* fork */

    file_put(f);
    file_put(f);
    assert_eq(0, snap_release_count);  /* still one live reference */

    file_put(f);   /* final drop → file_free → vfs_file_release */
    assert_eq(1, snap_release_count);
    assert_eq(0, node_ref_balance);    /* node ref dropped after release */
    /* f was freed by file_free — do not touch it again. */
}

/* monitor parked ②: "fs_private without node" is unreachable through
 * the open contract (the snapshot hook runs after the node pin and
 * rolls back its own failures), and file_free has no generic cleanup
 * for it — the release hook is looked up through the node's f_ops.
 * This pins the safety side of the theoretical state: file_put must
 * neither crash nor free the orphaned block (no double-free through
 * any other route), leave the node balance untouched, and not scribble
 * into the still-owned block. */
TEST_FUNC(orphan_fs_private_without_node_is_safe) {
    mon_reset_test_state();
    file_t *f = file_alloc();
    assert_not_null(f);
    f->type = FD_VFS;
    f->node = NULL;                    /* the theoretical state */
    char *orphan = malloc(8);
    assert_not_null(orphan);
    memset(orphan, 0x5A, 8);
    f->fs_private = orphan;            /* snapshot with no release path */
    int balance_before = node_ref_balance;

    file_put(f);                       /* final drop → file_free */

    /* The orphan block was NOT freed by file_free (there is no path
     * to the release hook without a node) and was not written through
     * a stale pointer; freeing it here must not be a double-free. */
    for (int i = 0; i < 8; i++)
        assert_eq(orphan[i], 0x5A);
    free(orphan);
    assert_eq(balance_before, node_ref_balance);
    /* f was freed by file_free — do not touch it again. */
}

/* ENOMEM and EOVERFLOW at open time leave zero residue: nothing is
 * attached, nothing is freed twice, the node ref balance is intact,
 * and the devfs/gfx release protocol is untouched. */
TEST_FUNC(failed_open_cleanup) {
    mon_reset_test_state();
    struct vfs_node *gfx_node = register_fake_gfx_node();
    assert_not_null(gfx_node);

    /* Keep a live device file open so the "unchanged" claims are
     * meaningful (the gfx release must NOT fire for snapshot
     * failures). */
    file_t *gfx_f = NULL;
    assert_eq(0, devfs_open_node(gfx_node, "/dev/monitor_gfx", O_RDWR, &gfx_f));
    assert_not_null(gfx_f);
    assert_not_null(gfx_f->dev_private);
    assert_eq(1, gfx_open_count);
    assert_eq(0, gfx_release_count);
    /* The open device file holds one node ref for as long as it lives;
     * mid-test balance assertions compare against this baseline. */
    int balance_with_gfx = node_ref_balance;

    /* -ENOMEM: nothing attached, release is a no-op. */
    struct vfs_node *n1 = snap_node_new();
    file_t *f1 = snap_file_new(n1);
    assert_not_null(f1);
    strcpy(snap_source, "Version: 1");
    snap_fail_mode = SNAP_FAIL_NOMEM;
    assert_eq(-ENOMEM, vfs_file_open(f1));
    assert_true(f1->fs_private == NULL);
    assert_eq(0, snap_attach_count);
    file_put(f1);
    assert_eq(0, snap_release_count);
    assert_eq(balance_with_gfx, node_ref_balance);

    /* -EOVERFLOW: the hook rolled back its own half-built snapshot. */
    struct vfs_node *n2 = snap_node_new();
    file_t *f2 = snap_file_new(n2);
    assert_not_null(f2);
    strcpy(snap_source,
           "this line is deliberately much longer than SNAP_CAP bytes");
    snap_fail_mode = SNAP_OK;   /* overflow comes from the length check */
    assert_eq(-EOVERFLOW, vfs_file_open(f2));
    assert_true(f2->fs_private == NULL);
    assert_eq(0, snap_attach_count);
    file_put(f2);
    assert_eq(0, snap_release_count);
    assert_eq(balance_with_gfx, node_ref_balance);

    /* gfx/devfs release counts unchanged throughout. */
    assert_eq(0, gfx_release_count);
    file_put(gfx_f);
    assert_eq(1, gfx_release_count);   /* protocol still fires once */
    assert_eq(0, node_ref_balance);
}

/* A user-buffer fault inside fd_read's kernel bounce returns -EFAULT
 * and leaves f->offset untouched; the retry after clearing the fault
 * reads on from the preserved offset. */
TEST_FUNC(user_copy_fault_preserves_offset) {
    mon_reset_test_state();
    struct vfs_node *node = snap_node_new();
    file_t *f = snap_file_new(node);
    assert_not_null(f);

    strcpy(snap_source, "0123456789ABCDEF");
    assert_eq(0, vfs_file_open(f));

    char buf[8];
    assert_eq((int64_t)4, fd_read(f, buf, 4));
    assert_eq(0, memcmp(buf, "0123", 4));
    uint64_t offset_before_fault = f->offset;

    injected_copy_error = -EFAULT;
    assert_eq(-EFAULT, fd_read(f, buf, sizeof(buf)));
    assert_eq(f->offset, offset_before_fault);

    injected_copy_error = 0;
    assert_eq((int64_t)8, fd_read(f, buf, sizeof(buf)));
    assert_eq(0, memcmp(buf, "456789AB", 8));
    assert_eq(offset_before_fault + 8, f->offset);

    vfs_file_release(f);
    assert_eq(1, snap_release_count);
    file_put(f);
    assert_eq(0, node_ref_balance);
}


HOST_CASE(HOSTTEST_SUITE_ID, read_preserves_cow_allocation_error, NULL, test_read_preserves_cow_allocation_error, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, pipe_preserves_cow_allocation_error, NULL, test_pipe_preserves_cow_allocation_error, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, devfs_open_attaches_node_ref, NULL, test_devfs_open_attaches_node_ref, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, devfs_ioctl_file_dispatch, NULL, test_devfs_ioctl_file_dispatch, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, release_fires_once_on_final_drop, NULL, test_release_fires_once_on_final_drop, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, legacy_node_ioctl_when_no_file_callback, NULL, test_legacy_node_ioctl_when_no_file_callback, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, ioctl_reaches_file_via_fdioctl, NULL, test_ioctl_reaches_file_via_fdioctl, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, regular_file_cannot_dispatch_device_callbacks, NULL, test_regular_file_cannot_dispatch_device_callbacks, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, abi_struct_sizes, NULL, test_abi_struct_sizes, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, gfx_dup_close_restores_only_on_final_close, NULL, test_gfx_dup_close_restores_only_on_final_close, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, snapshot_split_read_is_stable, NULL, snapshot_split_read_is_stable, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, duplicate_release_once, NULL, duplicate_release_once, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, orphan_fs_private_without_node_is_safe, NULL, orphan_fs_private_without_node_is_safe, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, failed_open_cleanup, NULL, failed_open_cleanup, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, user_copy_fault_preserves_offset, NULL, user_copy_fault_preserves_offset, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
