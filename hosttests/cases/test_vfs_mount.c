/* @os01-test
 * id: test_vfs_mount
 * layer: host
 * subsystem: fs
 * timing: strict
 * tier: pr
 * link: vfs-devfs-suite
 * scenarios: [fs.vfs_mount.runtime]
 */
#define HOSTTEST_SUITE_ID vfs_mount

#include "test_framework.h"
#include <fs/vfs.h>
#include <fs/devfs.h>
#include <fs/tmpfs.h>
#include <fs/procfs_fmt.h>
#include <uapi/mount.h>
#include <block/blockdev.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern int vfs_snapshot_procfs_mounts(struct procfs_mount_entry *out, size_t max_entries);

static task_t s_test_task = {
    .pid = 1,
    .addr_limit = 0x00007fffffffffffULL,
};
task_t *vfs_test_current = &s_test_task;
int g_log_level = 0;
void _log_write(int level, const char *fmt, ...) { (void)level; (void)fmt; }
void _log_err_impl(const char *fmt, ...) { (void)fmt; }
void _log_warn_impl(const char *fmt, ...) { (void)fmt; }

/* Strong overrides for weak bcache/block flush hooks in vfs.c to verify
 * surprise-unplug vs clean-unmount behavior. */
static int s_bcache_flush_calls = 0;
static int s_bcache_drop_calls = 0;
static int s_block_flush_calls = 0;

int bcache_flush_device(block_device_t *dev)
{
    (void)dev;
    s_bcache_flush_calls++;
    return 0;
}

void bcache_drop_device(block_device_t *dev)
{
    (void)dev;
    s_bcache_drop_calls++;
}

int block_device_flush(block_device_t *dev)
{
    (void)dev;
    s_block_flush_calls++;
    return 0;
}

int block_device_read(block_device_t *dev, uint64_t lba, uint32_t count, void *buf)
{
    if (!dev || !dev->present || !dev->ops || !dev->ops->read) return -EIO;
    return dev->ops->read(dev, lba, count, buf);
}

int block_device_write(block_device_t *dev, uint64_t lba, uint32_t count, const void *buf)
{
    if (!dev || !dev->present || !dev->ops || !dev->ops->write) return -EIO;
    return dev->ops->write(dev, lba, count, buf);
}

uint64_t alloc_4k_page(void) { return (uint64_t)(uintptr_t)calloc(1, 4096); }
void free_4k_page(uint64_t addr) { free((void *)(uintptr_t)addr); }
void get_random_bytes(void *b, size_t n) { if (b && n) memset(b, 0x5A, n); }
void random_add_entropy(const void *d, size_t n) { (void)d; (void)n; }
bool uaccess_addr_is_user(uint64_t a) { (void)a; return false; }
int  uaccess_user_write_begin(uint64_t a, size_t l) { (void)a; (void)l; return 0; }
void uaccess_user_write_end(void) {}
int  user_write_range_begin(uint64_t a, size_t l) { (void)a; (void)l; return 0; }
void user_write_range_end(void) {}
int  user_read_range_begin(uint64_t a, size_t l) { (void)a; (void)l; return 0; }
void user_read_range_end(void) {}
void *keyboard_get_tty(void) { return NULL; }
char read_serial(void) { return 0; }
void write_serial(char c) { (void)c; }
tty_t *get_dev_tty(void) { return NULL; }

extern void *__real_kmalloc(size_t size);
void *__wrap_kmalloc(size_t size) { return __real_kmalloc(size); }
int procfs_register_fs(void) { return 0; }

static bool mount_visible(const char *target, uint32_t *flags_out)
{
    struct procfs_mount_entry entries[16];
    int n = vfs_snapshot_procfs_mounts(entries, 16);
    for (int i = 0; i < n; i++) {
        if (strcmp(entries[i].target, target) == 0) {
            if (flags_out) *flags_out = entries[i].flags;
            return true;
        }
    }
    return false;
}

static void setup_root_with_mnt(void)
{
    vfs_init();
    tmpfs_register_fs();
    assert_eq(0, vfs_mount_fs("tmpfs", "/", NULL, NULL));
    assert_eq(0, vfs_mkdir("/mnt", "/"));
}

static void test_mount_umount_clean(void)
{
    TEST_SUITE("test_mount_umount_clean");
    setup_root_with_mnt();
    assert_eq(0, vfs_mkdir("/mnt/usb", "/"));
    assert_eq(0, vfs_mount_fs_flags("tmpfs", "/mnt/usb", NULL, 0, NULL));

    uint32_t mflags = 99;
    assert_true(mount_visible("/mnt/usb", &mflags));
    assert_eq(0, mflags);

    vfs_node_t *f = NULL;
    assert_eq(0, vfs_create_file("/mnt/usb/hello.txt", "/", &f));
    assert_not_null(f);
    char msg[] = "hello-usbhp5";
    assert_eq((int64_t)strlen(msg), vfs_write(f, 0, strlen(msg), msg));
    char buf[32] = {0};
    assert_eq((int64_t)strlen(msg), vfs_read(f, 0, sizeof(buf) - 1, buf));
    assert_str_eq(msg, buf);
    vfs_node_put(f);

    assert_eq(0, vfs_umount("/mnt/usb", 0));
    assert_false(mount_visible("/mnt/usb", NULL));

    /* Re-mounting at the same path must succeed cleanly. */
    assert_eq(0, vfs_mount_fs_flags("tmpfs", "/mnt/usb", NULL, 0, NULL));
    assert_true(mount_visible("/mnt/usb", NULL));
    assert_eq(0, vfs_umount("/mnt/usb", 0));
}

static void test_umount_ebusy_open_node_and_submount(void)
{
    TEST_SUITE("test_umount_ebusy_open_node_and_submount");
    setup_root_with_mnt();
    assert_eq(0, vfs_mkdir("/mnt/busy", "/"));
    assert_eq(0, vfs_mount_fs_flags("tmpfs", "/mnt/busy", NULL, 0, NULL));

    /* Root mount cannot be unmounted. */
    assert_eq(-EBUSY, vfs_umount("/", 0));
    /* Non-mount path returns -EINVAL. */
    assert_eq(-EINVAL, vfs_umount("/mnt", 0));
    /* Invalid flags return -EINVAL. */
    assert_eq(-EINVAL, vfs_umount("/mnt/busy", 0x8000u));

    /* Open file node blocks normal umount with -EBUSY. */
    vfs_node_t *f = NULL;
    assert_eq(0, vfs_create_file("/mnt/busy/lock", "/", &f));
    assert_not_null(f);
    assert_eq(-EBUSY, vfs_umount("/mnt/busy", 0));
    assert_true(mount_visible("/mnt/busy", NULL));

    /* Submount blocks parent umount with -EBUSY even after file closed. */
    vfs_node_put(f);
    assert_eq(0, vfs_mkdir("/mnt/busy/sub", "/"));
    assert_eq(0, vfs_mount_fs_flags("tmpfs", "/mnt/busy/sub", NULL, 0, NULL));
    assert_eq(-EBUSY, vfs_umount("/mnt/busy", 0));
    assert_eq(0, vfs_umount("/mnt/busy/sub", 0));
    assert_eq(0, vfs_umount("/mnt/busy", 0));
    assert_false(mount_visible("/mnt/busy", NULL));
}

static void test_mount_rdonly_enforced(void)
{
    TEST_SUITE("test_mount_rdonly_enforced");
    setup_root_with_mnt();
    assert_eq(0, vfs_mkdir("/mnt/ro", "/"));
    assert_eq(0, vfs_mount_fs_flags("tmpfs", "/mnt/ro", NULL, VFS_MNT_RDONLY, NULL));

    uint32_t mflags = 0;
    assert_true(mount_visible("/mnt/ro", &mflags));
    assert_eq(1, mflags); /* bit 0 == "ro" in /proc/mounts */

    vfs_node_t *f = NULL;
    assert_eq(-EROFS, vfs_create_file("/mnt/ro/a", "/", &f));
    assert_null(f);
    assert_eq(-EROFS, vfs_mkdir("/mnt/ro/d", "/"));
    assert_eq(-EROFS, vfs_unlink("/mnt/ro/a", "/"));
    assert_eq(-EROFS, vfs_rmdir("/mnt/ro/d", "/"));
    assert_eq(-EROFS, vfs_symlink("x", "/mnt/ro/s", "/"));
    assert_eq(-EROFS, vfs_rename("/mnt/ro/a", "/mnt/ro/b", "/"));

    assert_eq(0, vfs_umount("/mnt/ro", 0));
    assert_false(mount_visible("/mnt/ro", NULL));
}

static void test_umount_force_stale_eio_and_deferred_destroy(void)
{
    TEST_SUITE("test_umount_force_stale_eio_and_deferred_destroy");
    setup_root_with_mnt();
    assert_eq(0, vfs_mkdir("/mnt/force", "/"));
    assert_eq(0, vfs_mount_fs_flags("tmpfs", "/mnt/force", NULL, 0, NULL));

    vfs_node_t *f = NULL;
    assert_eq(0, vfs_create_file("/mnt/force/open.txt", "/", &f));
    assert_not_null(f);
    char data[] = "data";
    assert_eq(4, vfs_write(f, 0, 4, data));

    /* Normal umount fails with -EBUSY while f is held. */
    assert_eq(-EBUSY, vfs_umount("/mnt/force", 0));

    /* Force umount detaches immediately and poisons active nodes. */
    assert_eq(0, vfs_umount("/mnt/force", MNT_FORCE));
    assert_false(mount_visible("/mnt/force", NULL));

    char buf[16] = {0};
    char xdata[] = "xxxx";
    assert_eq(-EIO, vfs_read(f, 0, 4, buf));
    assert_eq(-EIO, vfs_write(f, 0, 4, xdata));
    assert_eq(-EIO, vfs_truncate(f, 0));

    /* Releasing last held node triggers deferred mount teardown cleanly. */
    vfs_node_put(f);

    /* Path can be re-mounted after forced teardown. */
    assert_eq(0, vfs_mount_fs_flags("tmpfs", "/mnt/force", NULL, 0, NULL));
    assert_true(mount_visible("/mnt/force", NULL));
    assert_eq(0, vfs_umount("/mnt/force", 0));
}

static void test_umount_post_unplug_drops_bcache(void)
{
    TEST_SUITE("test_umount_post_unplug_drops_bcache");
    setup_root_with_mnt();
    assert_eq(0, vfs_mkdir("/mnt/unplug", "/"));

    block_device_t fake_dev;
    memset(&fake_dev, 0, sizeof(fake_dev));
    strncpy(fake_dev.name, "usba1", sizeof(fake_dev.name) - 1);
    fake_dev.sector_size = 512;
    fake_dev.sector_count = 1024;
    fake_dev.present = true;

    assert_eq(0, vfs_mount_fs_flags("tmpfs", "/mnt/unplug", &fake_dev, 0, NULL));
    assert_true(mount_visible("/mnt/unplug", NULL));

    /* Simulate surprise USB unplug: device is no longer present. */
    fake_dev.present = false;
    s_bcache_flush_calls = 0;
    s_bcache_drop_calls = 0;
    s_block_flush_calls = 0;

    assert_eq(0, vfs_umount("/mnt/unplug", MNT_FORCE));
    assert_false(mount_visible("/mnt/unplug", NULL));
    assert_eq(0, s_bcache_flush_calls);
    assert_eq(0, s_block_flush_calls);
    assert_eq(1, s_bcache_drop_calls);
}

static bool path_exists(const char *path)
{
    vfs_node_t *n = vfs_lookup(path);
    if (!n) return false;
    vfs_node_put(n);
    return true;
}

static bool path_is_dir(const char *path)
{
    vfs_node_t *n = vfs_lookup(path);
    if (!n) return false;
    bool ok = (n->type == VFS_DIR);
    vfs_node_put(n);
    return ok;
}

static void test_mkdir_trailing_slash(void)
{
    TEST_SUITE("test_mkdir_trailing_slash");
    setup_root_with_mnt();

    /* Trailing slashes are ignored: mkdir("d/") creates "d". */
    assert_eq(0, vfs_mkdir("/newdir/", "/"));
    assert_true(path_is_dir("/newdir"));
    assert_eq(-EEXIST, vfs_mkdir("/newdir/", "/"));
    assert_eq(-EEXIST, vfs_mkdir("/mnt/", "/"));
    assert_eq(-EEXIST, vfs_mkdir("/", "/"));

    assert_eq(0, vfs_mkdir("/newdir/sub/", "/"));
    assert_true(path_is_dir("/newdir/sub"));
}

static void test_rmdir_trailing_slash(void)
{
    TEST_SUITE("test_rmdir_trailing_slash");
    setup_root_with_mnt();

    assert_eq(0, vfs_mkdir("/gone", "/"));
    assert_eq(0, vfs_rmdir("/gone/", "/"));
    assert_false(path_exists("/gone"));

    vfs_node_t *f = NULL;
    assert_eq(0, vfs_create_file("/plain", "/", &f));
    assert_not_null(f);
    vfs_node_put(f);

    /* Non-directory target with trailing slash must report ENOTDIR. */
    assert_eq(-ENOTDIR, vfs_rmdir("/plain/", "/"));
    assert_true(path_exists("/plain"));
    assert_eq(-EBUSY, vfs_rmdir("/", "/"));
}

static void test_unlink_trailing_slash_errno(void)
{
    TEST_SUITE("test_unlink_trailing_slash_errno");
    setup_root_with_mnt();

    vfs_node_t *f = NULL;
    assert_eq(0, vfs_create_file("/plain", "/", &f));
    assert_not_null(f);
    vfs_node_put(f);
    assert_eq(0, vfs_mkdir("/dir", "/"));

    /* unlink must still refuse trailing-slash paths, with Linux errnos. */
    assert_eq(-ENOTDIR, vfs_unlink("/plain/", "/"));
    assert_eq(-EISDIR, vfs_unlink("/dir/", "/"));
    assert_eq(-ENOENT, vfs_unlink("/missing/", "/"));
    assert_true(path_exists("/plain"));
    assert_true(path_is_dir("/dir"));
}

static void test_rename_trailing_slash(void)
{
    TEST_SUITE("test_rename_trailing_slash");
    setup_root_with_mnt();

    vfs_node_t *f = NULL;
    assert_eq(0, vfs_create_file("/plain", "/", &f));
    assert_not_null(f);
    vfs_node_put(f);
    assert_eq(0, vfs_mkdir("/srcdir", "/"));

    /* oldpath with trailing slash requires a directory. */
    assert_eq(-ENOTDIR, vfs_rename("/plain/", "/moved", "/"));
    assert_true(path_exists("/plain"));
    assert_eq(-ENOENT, vfs_rename("/missing/", "/moved", "/"));

    /* Directory oldpath with trailing slash renames normally. */
    assert_eq(0, vfs_rename("/srcdir/", "/dstdir", "/"));
    assert_false(path_exists("/srcdir"));
    assert_true(path_is_dir("/dstdir"));

    /* newpath with trailing slash requires a directory source. */
    assert_eq(0, vfs_rename("/dstdir", "/dstdir2/", "/"));
    assert_false(path_exists("/dstdir"));
    assert_true(path_is_dir("/dstdir2"));
    assert_eq(-ENOTDIR, vfs_rename("/plain", "/plain2/", "/"));
    assert_true(path_exists("/plain"));
}

HOST_CASE(vfs_mount, test_mount_umount_clean, NULL, test_mount_umount_clean, NULL);
HOST_CASE(vfs_mount, test_umount_ebusy_open_node_and_submount, NULL, test_umount_ebusy_open_node_and_submount, NULL);
HOST_CASE(vfs_mount, test_mount_rdonly_enforced, NULL, test_mount_rdonly_enforced, NULL);
HOST_CASE(vfs_mount, test_umount_force_stale_eio_and_deferred_destroy, NULL, test_umount_force_stale_eio_and_deferred_destroy, NULL);
HOST_CASE(vfs_mount, test_umount_post_unplug_drops_bcache, NULL, test_umount_post_unplug_drops_bcache, NULL);
HOST_CASE(vfs_mount, test_mkdir_trailing_slash, NULL, test_mkdir_trailing_slash, NULL);
HOST_CASE(vfs_mount, test_rmdir_trailing_slash, NULL, test_rmdir_trailing_slash, NULL);
HOST_CASE(vfs_mount, test_unlink_trailing_slash_errno, NULL, test_unlink_trailing_slash_errno, NULL);
HOST_CASE(vfs_mount, test_rename_trailing_slash, NULL, test_rename_trailing_slash, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
