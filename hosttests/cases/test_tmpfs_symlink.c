/* @os01-test
 * id: test_tmpfs_symlink
 * layer: host
 * subsystem: fs
 * timing: strict
 * tier: pr
 * link: vfs-devfs-suite
 * scenarios: [fs.tmpfs.symlink]
 */
/*
 * tmpfs symlink/readlink VFS ops:
 *   - create + NOFOLLOW lookup + readlink roundtrip, lstat shape (S_IFLNK)
 *   - path resolution follows absolute and relative targets
 *   - dangling symlink: follow -> -ENOENT, NOFOLLOW + readlink still work
 *   - POSIX errors: -EEXIST dup, -ENOTDIR file parent, -EINVAL readlink on
 *     non-symlink, -ENOTDIR rmdir on symlink
 *   - unlink removes the link only; rename keeps the link live
 *   - readdir reports the VFS_SYMLINK entry type
 */
#define HOSTTEST_SUITE_ID tmpfs_symlink

#include "test_framework.h"
#include <fs/vfs.h>
#include <fs/tmpfs.h>
#include <fs/devfs.h>
#include <block/blockdev.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static task_t s_test_task = {
    .pid = 1,
    .addr_limit = 0x00007fffffffffffULL,
};
task_t *vfs_test_current = &s_test_task;
int g_log_level = 0;
void _log_write(int level, const char *fmt, ...) { (void)level; (void)fmt; }
void _log_err_impl(const char *fmt, ...) { (void)fmt; }
void _log_warn_impl(const char *fmt, ...) { (void)fmt; }

int block_device_read(block_device_t *dev, uint64_t lba, uint32_t count, void *buf)
{
    (void)dev; (void)lba; (void)count; (void)buf;
    return -EIO;
}

int block_device_write(block_device_t *dev, uint64_t lba, uint32_t count, const void *buf)
{
    (void)dev; (void)lba; (void)count; (void)buf;
    return -EIO;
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
int procfs_register_fs(void) { return 0; }

extern void *__real_kmalloc(size_t size);
void *__wrap_kmalloc(size_t size) { return __real_kmalloc(size); }

static void setup_tmpfs_root(void)
{
    vfs_init();
    tmpfs_register_fs();
    assert_eq(0, vfs_mount_fs("tmpfs", "/", NULL, NULL));
}

/* NOFOLLOW lookup of the last component; asserts the node came back. */
static vfs_node_t *lookup_nofollow(const char *path)
{
    vfs_node_t *node = NULL;
    assert_eq(0, vfs_lookup_at(AT_FDCWD, path, LOOKUP_NOFOLLOW, &node));
    assert_not_null(node);
    return node;
}

static void test_symlink_create_readlink_lstat(void)
{
    TEST_SUITE("test_symlink_create_readlink_lstat");
    setup_tmpfs_root();

    assert_eq(0, vfs_symlink("/target", "/ln", "/"));

    vfs_node_t *ln = lookup_nofollow("/ln");
    assert_eq(VFS_SYMLINK, ln->type);

    /* readlink: POSIX style — returns byte count without NUL. */
    char buf[VFS_NAME_MAX];
    memset(buf, 'Z', sizeof(buf));
    int tlen = ln->i_ops->readlink(ln, buf, sizeof(buf) - 1);
    assert_eq((int)strlen("/target"), tlen);
    assert_eq(0, memcmp(buf, "/target", (size_t)tlen));

    /* lstat shape: S_IFLNK, st_size = target length, nlink = 1. */
    struct stat st;
    assert_eq(0, vfs_stat(ln, &st));
    assert_eq(S_IFLNK, st.st_mode & S_IFMT);
    assert_eq((int)strlen("/target"), (int)st.st_size);
    assert_eq(1, (int)st.st_nlink);

    /* readlink argument guards. */
    assert_eq(-EINVAL, ln->i_ops->readlink(ln, NULL, 16));
    assert_eq(-EINVAL, ln->i_ops->readlink(ln, buf, 0));
    vfs_node_put(ln);
}

static void test_symlink_follow_absolute(void)
{
    TEST_SUITE("test_symlink_follow_absolute");
    setup_tmpfs_root();

    vfs_node_t *real = NULL;
    assert_eq(0, vfs_create_file("/real", "/", &real));
    assert_not_null(real);
    vfs_node_put(real);

    assert_eq(0, vfs_symlink("/real", "/ln", "/"));

    /* Following lookup resolves to the TARGET's node, not the link. */
    vfs_node_t *n = vfs_lookup("/ln");
    assert_not_null(n);
    assert_eq(VFS_FILE, n->type);
    struct stat st;
    assert_eq(0, vfs_stat(n, &st));
    assert_eq(S_IFREG, st.st_mode & S_IFMT);

    /* The resolved node is not a symlink: readlink must refuse. */
    assert_eq(-EINVAL, n->i_ops->readlink(n, (char[16]){0}, 15));
    vfs_node_put(n);

    /* NOFOLLOW still hands back the link itself. */
    vfs_node_t *ln = lookup_nofollow("/ln");
    assert_eq(VFS_SYMLINK, ln->type);
    vfs_node_put(ln);
}

static void test_symlink_follow_relative(void)
{
    TEST_SUITE("test_symlink_follow_relative");
    setup_tmpfs_root();

    assert_eq(0, vfs_mkdir("/d", "/"));
    vfs_node_t *f = NULL;
    assert_eq(0, vfs_create_file("/d/f", "/", &f));
    assert_not_null(f);
    vfs_node_put(f);

    /* Relative target resolves against the link's directory (/d). */
    assert_eq(0, vfs_symlink("f", "/d/rel", "/"));
    vfs_node_t *n = vfs_lookup("/d/rel");
    assert_not_null(n);
    assert_eq(VFS_FILE, n->type);
    vfs_node_put(n);

    /* Relative target from a subdirectory resolves via consumed prefix. */
    assert_eq(0, vfs_symlink("../d/f", "/d/up", "/"));
    n = vfs_lookup("/d/up");
    assert_not_null(n);
    assert_eq(VFS_FILE, n->type);
    vfs_node_put(n);
}

static void test_symlink_dangling(void)
{
    TEST_SUITE("test_symlink_dangling");
    setup_tmpfs_root();

    assert_eq(0, vfs_symlink("/nowhere", "/dang", "/"));

    /* Following a dangling link misses with -ENOENT. */
    vfs_node_t *n = NULL;
    assert_eq(-ENOENT, vfs_lookup_at(AT_FDCWD, "/dang", LOOKUP_FOLLOW, &n));
    assert_null(vfs_lookup("/dang"));

    /* The link itself is still readable NOFOLLOW. */
    vfs_node_t *ln = lookup_nofollow("/dang");
    assert_eq(VFS_SYMLINK, ln->type);
    char buf[VFS_NAME_MAX];
    int tlen = ln->i_ops->readlink(ln, buf, sizeof(buf) - 1);
    assert_eq((int)strlen("/nowhere"), tlen);
    assert_eq(0, memcmp(buf, "/nowhere", (size_t)tlen));
    vfs_node_put(ln);
}

static void test_symlink_posix_errors(void)
{
    TEST_SUITE("test_symlink_posix_errors");
    setup_tmpfs_root();

    vfs_node_t *f = NULL;
    assert_eq(0, vfs_create_file("/x", "/", &f));
    assert_not_null(f);
    vfs_node_put(f);

    /* Duplicate name (any node type at the destination). */
    assert_eq(-EEXIST, vfs_symlink("/t", "/x", "/"));
    /* Missing parent directory. */
    assert_eq(-ENOENT, vfs_symlink("/t", "/nofile/y", "/"));
    /* Parent is a file. */
    assert_eq(-ENOTDIR, vfs_symlink("/t", "/x/y", "/"));
    /* Empty target never reaches the FS (VFS guards it). */
    assert_eq(-ENOENT, vfs_symlink("", "/e", "/"));

    /* readlink on a non-symlink node must refuse. */
    vfs_node_t *x = lookup_nofollow("/x");
    char buf[16];
    assert_eq(-EINVAL, x->i_ops->readlink(x, buf, sizeof(buf) - 1));
    vfs_node_put(x);
}

static void test_symlink_unlink_rename(void)
{
    TEST_SUITE("test_symlink_unlink_rename");
    setup_tmpfs_root();

    vfs_node_t *real = NULL;
    assert_eq(0, vfs_create_file("/real", "/", &real));
    assert_not_null(real);
    vfs_node_put(real);
    assert_eq(0, vfs_symlink("/real", "/ln", "/"));

    /* Rename moves the link; the target string travels with it. */
    assert_eq(0, vfs_rename("/ln", "/ln2", "/"));
    vfs_node_t *ln = lookup_nofollow("/ln2");
    assert_eq(VFS_SYMLINK, ln->type);
    char buf[VFS_NAME_MAX];
    int tlen = ln->i_ops->readlink(ln, buf, sizeof(buf) - 1);
    assert_eq((int)strlen("/real"), tlen);
    assert_eq(0, memcmp(buf, "/real", (size_t)tlen));
    vfs_node_put(ln);
    assert_eq(-ENOENT, vfs_lookup_at(AT_FDCWD, "/ln", LOOKUP_NOFOLLOW, &ln));

    /* Unlink removes the link only — the target survives. */
    assert_eq(0, vfs_unlink("/ln2", "/"));
    assert_null(vfs_lookup("/ln2"));
    vfs_node_t *n = vfs_lookup("/real");
    assert_not_null(n);
    assert_eq(VFS_FILE, n->type);
    vfs_node_put(n);

    /* rmdir on a symlink is not a directory operation. */
    assert_eq(0, vfs_symlink("/real", "/sl", "/"));
    assert_eq(-ENOTDIR, vfs_rmdir("/sl", "/"));
}

static void test_symlink_readdir_type(void)
{
    TEST_SUITE("test_symlink_readdir_type");
    setup_tmpfs_root();

    vfs_node_t *real = NULL;
    assert_eq(0, vfs_create_file("/real", "/", &real));
    assert_not_null(real);
    vfs_node_put(real);
    assert_eq(0, vfs_symlink("/real", "/ln", "/"));

    vfs_node_t *root = lookup_nofollow("/");
    assert_eq(VFS_DIR, root->type);

    struct vfs_dirent de;
    char namebuf[VFS_NAME_MAX];
    de.name = namebuf;
    bool found = false;
    for (uint64_t i = 0; ; i++) {
        int rc = root->f_ops->readdir(root, i, &de);
        if (rc != 0 || de.name[0] == '\0') break;
        if (strcmp(de.name, "ln") == 0) {
            found = true;
            assert_eq(VFS_SYMLINK, de.type);
            assert_eq((uint64_t)strlen("/real"), de.size);
        }
    }
    assert_true(found);
    vfs_node_put(root);
}

HOST_CASE(tmpfs_symlink, test_symlink_create_readlink_lstat, NULL,
          test_symlink_create_readlink_lstat, NULL);
HOST_CASE(tmpfs_symlink, test_symlink_follow_absolute, NULL,
          test_symlink_follow_absolute, NULL);
HOST_CASE(tmpfs_symlink, test_symlink_follow_relative, NULL,
          test_symlink_follow_relative, NULL);
HOST_CASE(tmpfs_symlink, test_symlink_dangling, NULL,
          test_symlink_dangling, NULL);
HOST_CASE(tmpfs_symlink, test_symlink_posix_errors, NULL,
          test_symlink_posix_errors, NULL);
HOST_CASE(tmpfs_symlink, test_symlink_unlink_rename, NULL,
          test_symlink_unlink_rename, NULL);
HOST_CASE(tmpfs_symlink, test_symlink_readdir_type, NULL,
          test_symlink_readdir_type, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
