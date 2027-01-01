/* @os01-test
 * id: test_vfs_devfs_suite
 * layer: host
 * subsystem: fs
 * timing: strict
 * tier: nightly
 * link: vfs-devfs-suite
 * scenarios: [fs.vfs_devfs.suite]
 */
/*
 * Aggregated VFS & devfs suite combining:
 *   - test_vfs_fs_registry
 *   - test_vfs_iops_fops
 *   - test_vfs_mount_tree
 *   - test_vfs_dcache
 *   - test_devfs_capacity
 *   - test_devfs_hierarchy
 */
#define HOSTTEST_SUITE_ID vfs_devfs_suite

#include "test_framework.h"
#include <fs/vfs.h>
#include <fs/devfs.h>
#include <fs/tmpfs.h>
#include <fs/ext2.h>
#include <fs/fat.h>
#include <block/blockdev.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <arch/x86_64/uaccess.h>

static task_t s_test_task = {
    .pid = 1,
    .addr_limit = 0x00007fffffffffffULL,
};
task_t *vfs_test_current = &s_test_task;
int g_log_level = 0;
void _log_write(int level, const char *fmt, ...) { (void)level; (void)fmt; }
void _log_err_impl(const char *fmt, ...) { (void)fmt; }
void _log_warn_impl(const char *fmt, ...) { (void)fmt; }

static void (*s_on_block_read)(block_device_t *dev, uint64_t lba) = NULL;

int block_device_read(block_device_t *dev, uint64_t lba, uint32_t count, void *buf)
{
    if (s_on_block_read) s_on_block_read(dev, lba);
    if (!dev || !dev->ops || !dev->ops->read) return -EIO;
    return dev->ops->read(dev, lba, count, buf);
}

int block_device_write(block_device_t *dev, uint64_t lba, uint32_t count, const void *buf)
{
    if (!dev || !dev->ops || !dev->ops->write) return -EIO;
    return dev->ops->write(dev, lba, count, buf);
}

int block_device_reread_partitions(block_device_t *disk)
{
    (void)disk;
    return -ENOSYS;
}

uint64_t alloc_4k_page(void) { return (uint64_t)(uintptr_t)calloc(1, 4096); }
void free_4k_page(uint64_t addr) { free((void *)(uintptr_t)addr); }

void get_random_bytes(void *b, size_t n) { if (b && n) memset(b, 0x5A, n); }
void random_add_entropy(const void *d, size_t n) { (void)d; (void)n; }
bool uaccess_addr_is_user(uint64_t a) { return false; }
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

static int s_proc_lookup_calls = 0;
static int host_proc_lookup(struct vfs_node *dir, const char *name, struct vfs_node **out)
{
    s_proc_lookup_calls++;
    if (strcmp(name, "meminfo") != 0) return -ENOENT;
    vfs_node_t *n = (vfs_node_t *)calloc(1, sizeof(vfs_node_t));
    n->name = strdup("meminfo");
    n->type = VFS_FILE;
    n->ino = 100;
    n->mode = S_IFREG | 0444;
    n->nlink = 1;
    n->mount = dir->mount;
    n->parent = vfs_node_get(dir);
    n->i_ops = dir->i_ops;
    n->f_ops = dir->f_ops;
    n->refcount = 1;
    vfs_active_node_register(n);
    *out = n;
    return 0;
}

static const vfs_inode_ops_t s_ro_proc_iops = {
    .lookup = host_proc_lookup,
};
static const vfs_file_ops_t s_ro_proc_fops = {0};
static int host_procfs_mount(struct vfs_mount *mp, block_device_t *dev, void *data)
{
    (void)dev; (void)data;
    mp->i_ops = &s_ro_proc_iops;
    mp->f_ops = &s_ro_proc_fops;
    mp->root->i_ops = &s_ro_proc_iops;
    mp->root->f_ops = &s_ro_proc_fops;
    mp->root->ino = VFS_SYNTH_ROOT_INO;
    mp->root->mode = S_IFDIR | 0555;
    mp->root->nlink = 2;
    return 0;
}
static vfs_fs_type_t s_host_procfs_type = {
    .name     = "procfs",
    .fs_flags = VFS_FS_NO_DCACHE,
    .mount    = host_procfs_mount,
};
int procfs_register_fs(void) { return vfs_register_filesystem(&s_host_procfs_type); }

#define RAM_DISK_SECTOR_SIZE 512
#define RAM_DISK_SECTOR_COUNT 1024
static uint8_t s_ram_disk[RAM_DISK_SECTOR_SIZE * RAM_DISK_SECTOR_COUNT];

static int ram_disk_read(block_device_t *dev, uint64_t lba, uint32_t count, void *buf)
{
    (void)dev;
    if (lba + count > RAM_DISK_SECTOR_COUNT) return -EIO;
    memcpy(buf, s_ram_disk + lba * RAM_DISK_SECTOR_SIZE, count * RAM_DISK_SECTOR_SIZE);
    return 0;
}

static int ram_disk_write(block_device_t *dev, uint64_t lba, uint32_t count, const void *buf)
{
    (void)dev;
    if (lba + count > RAM_DISK_SECTOR_COUNT) return -EIO;
    memcpy(s_ram_disk + lba * RAM_DISK_SECTOR_SIZE, buf, count * RAM_DISK_SECTOR_SIZE);
    return 0;
}

static const struct block_device_ops s_ram_disk_ops = {
    .read = ram_disk_read,
    .write = ram_disk_write,
};

static block_device_t s_ram_block_dev = {
    .name = "ram0",
    .sector_count = RAM_DISK_SECTOR_COUNT,
    .sector_size = RAM_DISK_SECTOR_SIZE,
    .present = 1,
    .kind = BLOCK_DISK,
    .ops = &s_ram_disk_ops,
};

static void format_mock_fat32_disk(void)
{
    memset(s_ram_disk, 0, sizeof(s_ram_disk));
    FAT32_BPB *bpb = (FAT32_BPB *)s_ram_disk;

    bpb->bytes_per_sector = 512;
    bpb->sectors_per_cluster = 1;
    bpb->reserved_sectors = 32;
    bpb->num_fats = 2;
    bpb->sectors_per_fat_32 = 16;
    bpb->root_cluster = 2;
    bpb->total_sectors_32 = 256;
    bpb->media = 0xF8;
    bpb->sectors_per_fat_16 = 0;

    s_ram_disk[510] = 0x55;
    s_ram_disk[511] = 0xAA;

    uint32_t fat_start = bpb->reserved_sectors;
    uint32_t *fat1 = (uint32_t *)(s_ram_disk + fat_start * 512);
    fat1[0] = 0x0FFFFFF8;
    fat1[1] = 0x0FFFFFFF;
    fat1[2] = FAT32_EOC_MIN;

    uint32_t *fat2 = (uint32_t *)(s_ram_disk + (fat_start + bpb->sectors_per_fat_32) * 512);
    fat2[0] = 0x0FFFFFF8;
    fat2[1] = 0x0FFFFFFF;
    fat2[2] = FAT32_EOC_MIN;
}



extern void *__real_kmalloc(size_t size);
static bool s_inject_kmalloc_fail = false;
static bool s_check_active_register_lock = false;
static void reset_suite_hooks(void)
{
    s_on_block_read = NULL;
    s_inject_kmalloc_fail = false;
    s_proc_lookup_calls = 0;
    s_check_active_register_lock = false;
}
static void setup_iops_fops_case(void)
{
    reset_suite_hooks();
    s_check_active_register_lock = true;
}
void *__wrap_kmalloc(size_t size)
{
    if (s_inject_kmalloc_fail) return NULL;
    return __real_kmalloc(size);
}

file_t *file_alloc(void)
{
    file_t *f = (file_t *)calloc(1, sizeof(file_t));
    if (f) {
        f->refcount = 1;
        f->type = FD_NONE;
    }
    return f;
}

void file_free(file_t *f)
{
    if (!f) return;
    if (f->type == FD_DEV) {
        devfs_release_file(f);
    }
    if (f->node) {
        vfs_node_put(f->node);
        f->node = NULL;
    }
    free(f);
}

static int test_cap_read(vfs_node_t *node, uint64_t offset, uint64_t size, void *buffer)
{
    (void)offset;
    if (!node || !buffer || size < sizeof(uint64_t)) return -EINVAL;
    void *priv = devfs_get_private(node);
    if (!priv) return -EIO;
    uint64_t id = (uint64_t)(uintptr_t)priv;
    memcpy(buffer, &id, sizeof(id));
    return (int)sizeof(id);
}

static const struct devfs_ops s_test_cap_ops = {
    .read = test_cap_read,
};

/* ── Test Cases ────────────────────────────────────────────── */


static int hier_read(vfs_node_t *node, uint64_t offset, uint64_t size, void *buffer)
{
    (void)offset;
    if (!node || !buffer || size < sizeof(uint64_t)) return -EINVAL;
    void *priv = devfs_get_private(node);
    if (!priv) return -EIO;
    uint64_t id = (uint64_t)(uintptr_t)priv;
    memcpy(buffer, &id, sizeof(id));
    return (int)sizeof(id);
}

static const struct devfs_ops s_hier_ops = {
    .read = hier_read,
};

/* ── Helpers ─────────────────────────────────────────────────── */

// Does `dir` list an entry called `name` with the given type?
// type == 0 matches any type.
static bool readdir_has(vfs_node_t *dir, const char *name, uint8_t type)
{
    char name_buf[VFS_NAME_MAX];
    vfs_dirent_t entry;
    uint64_t idx = 0;
    while (1) {
        memset(&entry, 0, sizeof(entry));
        entry.name = name_buf;
        if (dir->f_ops->readdir(dir, idx++, &entry) != 0) return false;
        if (entry.name[0] == '\0') return false;
        if (strcmp(entry.name, name) == 0)
            return type == 0 || entry.type == type;
    }
}

/* ── Test Cases ────────────────────────────────────────────── */
// NOTE: devfs records live until shutdown (ARCH-10 §7.3), so they
// survive the vfs_init()/devfs_init() pair each case runs.  Every
// case therefore registers under its OWN top-level directory name to
// stay independent of the cases that ran before it.



static const vfs_inode_ops_t s_dummy_iops = {0};
static const vfs_file_ops_t  s_dummy_fops = {0};
static int s_mock_mount_calls = 0;
static int s_mock_mount_ret = 0;
static int s_unreg_inside_mount_rc = 0;
static bool s_try_unreg_inside_mount = false;

static int mock_fs_mount(struct vfs_mount *mp, block_device_t *dev, void *data)
{
    (void)dev;
    s_mock_mount_calls++;
    if (s_try_unreg_inside_mount && mp && mp->fs_type) {
        s_unreg_inside_mount_rc = vfs_unregister_filesystem(mp->fs_type->name);
    }
    if (s_mock_mount_ret < 0) {
        return s_mock_mount_ret;
    }
    mp->i_ops = &s_dummy_iops;
    mp->f_ops = &s_dummy_fops;
    mp->fs_data = data;
    if (mp->root) {
        mp->root->i_ops = &s_dummy_iops;
        mp->root->f_ops = &s_dummy_fops;
    }
    return 0;
}

/* ══ Section: fs_registry (test_vfs_fs_registry.c, 5 cases) ══ */
static void test_fs_register_and_find(void) {
    vfs_init();

    vfs_fs_type_t custom = {
        .name = "customfs",
        .fs_flags = VFS_FS_NO_DCACHE,
        .mount = mock_fs_mount,
    };

    assert_eq(0, vfs_register_filesystem(&custom));
    const vfs_fs_type_t *found = vfs_find_filesystem("customfs");
    assert_true(found == &custom);
    assert_eq(VFS_FS_NO_DCACHE, found->fs_flags);

    assert_null(vfs_find_filesystem("nonexistent"));
    assert_null(vfs_find_filesystem(""));
    assert_null(vfs_find_filesystem(NULL));

    assert_eq(0, vfs_unregister_filesystem("customfs"));
    assert_null(vfs_find_filesystem("customfs"));
}

static void test_fs_register_invalid_and_duplicate(void) {
    vfs_init();

    vfs_fs_type_t no_name = { .name = NULL, .mount = mock_fs_mount };
    vfs_fs_type_t empty_name = { .name = "", .mount = mock_fs_mount };
    vfs_fs_type_t no_mount = { .name = "nomount", .mount = NULL };
    vfs_fs_type_t valid1 = { .name = "dupfs", .mount = mock_fs_mount };
    vfs_fs_type_t valid2 = { .name = "dupfs", .mount = mock_fs_mount };

    assert_eq(-EINVAL, vfs_register_filesystem(NULL));
    assert_eq(-EINVAL, vfs_register_filesystem(&no_name));
    assert_eq(-EINVAL, vfs_register_filesystem(&empty_name));
    assert_eq(-EINVAL, vfs_register_filesystem(&no_mount));

    assert_eq(0, vfs_register_filesystem(&valid1));
    assert_eq(-EEXIST, vfs_register_filesystem(&valid2));
    assert_eq(-EINVAL, vfs_unregister_filesystem(NULL));
    assert_eq(-EINVAL, vfs_unregister_filesystem(""));
    assert_eq(-ENOENT, vfs_unregister_filesystem("missing_fs"));
}

static void test_fs_mount_validation_and_rollback(void) {
    vfs_init();
    s_mock_mount_calls = 0;
    s_mock_mount_ret = 0;
    s_try_unreg_inside_mount = false;

    vfs_fs_type_t dev_fs = {
        .name = "mockblk",
        .fs_flags = VFS_FS_REQUIRES_DEV,
        .mount = mock_fs_mount,
    };
    assert_eq(0, vfs_register_filesystem(&dev_fs));

    /* Invalid args & relative path rejected before mount() callback */
    assert_eq(-EINVAL, vfs_mount_fs(NULL, "/mnt", NULL, NULL));
    assert_eq(-EINVAL, vfs_mount_fs("", "/mnt", NULL, NULL));
    assert_eq(-EINVAL, vfs_mount_fs("mockblk", NULL, NULL, NULL));
    assert_eq(-EINVAL, vfs_mount_fs("mockblk", "", NULL, NULL));
    assert_eq(-EINVAL, vfs_mount_fs("mockblk", "relative/path", NULL, NULL));
    assert_eq(-ENODEV, vfs_mount_fs("unknown_fs", "/mnt", NULL, NULL));

    /* REQUIRES_DEV with NULL block_device_t -> -EINVAL */
    assert_eq(-EINVAL, vfs_mount_fs("mockblk", "/mnt", NULL, NULL));
    assert_eq(0, s_mock_mount_calls);

    /* Failing mount() propagates -errno, does not publish mount, releases reservation */
    block_device_t fake_bdev;
    memset(&fake_bdev, 0, sizeof(fake_bdev));
    s_mock_mount_ret = -EIO;
    assert_eq(-EIO, vfs_mount_fs("mockblk", "/fail", &fake_bdev, NULL));
    assert_eq(1, s_mock_mount_calls);
    assert_null(vfs_lookup("/fail"));
    assert_eq(0, vfs_unregister_filesystem("mockblk"));
}

static void test_fs_unregister_busy_and_in_progress(void) {
    vfs_init();
    s_mock_mount_calls = 0;
    s_mock_mount_ret = 0;
    s_try_unreg_inside_mount = true;
    s_unreg_inside_mount_rc = 0;

    vfs_fs_type_t mem_fs = {
        .name = "mockmem",
        .fs_flags = VFS_FS_CASE_INSENSITIVE,
        .mount = mock_fs_mount,
    };
    assert_eq(0, vfs_register_filesystem(&mem_fs));

    int tag = 42;
    assert_eq(0, vfs_mount_fs("mockmem", "/", NULL, &tag));
    /* Unregister attempted inside mount() must have seen -EBUSY */
    assert_eq(-EBUSY, s_unreg_inside_mount_rc);
    /* Unregister while mounted must also return -EBUSY */
    assert_eq(-EBUSY, vfs_unregister_filesystem("mockmem"));

    vfs_node_t *root = vfs_lookup("/");
    assert_not_null(root);
    assert_not_null(root->mount);
    assert_true(root->mount->fs_type == &mem_fs);
    assert_eq(VFS_FS_CASE_INSENSITIVE, root->mount->mnt_flags);
    assert_true(root->mount->fs_data == &tag);
    vfs_node_put(root);
}

static void test_builtin_filesystems_registered_on_init(void) {
    /* Call vfs_init() twice to pin idempotent re-registration without cycle */
    vfs_init();
    vfs_init();

    const vfs_fs_type_t *devfs_t  = vfs_find_filesystem("devfs");
    const vfs_fs_type_t *ext2_t   = vfs_find_filesystem("ext2");
    const vfs_fs_type_t *vfat_t   = vfs_find_filesystem("vfat");
    const vfs_fs_type_t *tmpfs_t  = vfs_find_filesystem("tmpfs");
    const vfs_fs_type_t *procfs_t = vfs_find_filesystem("procfs");

    assert_not_null(devfs_t);
    assert_eq(VFS_FS_NO_DCACHE, devfs_t->fs_flags);
    assert_not_null(devfs_t->mount);

    assert_not_null(ext2_t);
    assert_eq(VFS_FS_REQUIRES_DEV, ext2_t->fs_flags);
    assert_not_null(ext2_t->mount);

    assert_not_null(vfat_t);
    assert_eq(VFS_FS_REQUIRES_DEV | VFS_FS_CASE_INSENSITIVE, vfat_t->fs_flags);
    assert_not_null(vfat_t->mount);

    assert_not_null(tmpfs_t);
    assert_eq(0u, tmpfs_t->fs_flags);
    assert_not_null(tmpfs_t->mount);

    assert_not_null(procfs_t);
    assert_eq(VFS_FS_NO_DCACHE, procfs_t->fs_flags);
    assert_not_null(procfs_t->mount);
}



/* ══ Section: iops_fops (test_vfs_iops_fops.c, 11 cases) ══ */
static void test_lookup_300_entries_tmpfs(void) {
    vfs_init();
    vfs_test_set_sched_ready(true);
    assert_eq(0, vfs_mount_fs("tmpfs", "/", NULL, NULL));

    for (int i = 0; i < 300; i++) {
        char path[64];
        snprintf(path, sizeof(path), "/file_%03d", i);
        vfs_node_t *created = NULL;
        assert_eq(0, vfs_create_file(path, "/", &created));
        assert_not_null(created);
        vfs_node_put(created);
    }

    /* Lookup the 300th entry (index 299, well past the old 256 readdir cap) */
    vfs_node_t *n299 = NULL;
    assert_eq(0, vfs_lookup_at(AT_FDCWD, "/file_299", LOOKUP_FOLLOW, &n299));
    assert_not_null(n299);
    assert_str_eq("file_299", n299->name);
    assert_true(vfs_node_stable_ino(n299) != 0);
    vfs_node_put(n299);
}

static void test_devfs_and_tmpfs_metadata_and_getattr(void) {
    vfs_init();
    vfs_test_set_sched_ready(true);
    devfs_init();
    assert_eq(0, vfs_mount_fs("tmpfs", "/", NULL, NULL));

    /* Check /dev/null metadata populated by devfs_iop_lookup */
    vfs_node_t *nul = vfs_lookup("/dev/null");
    assert_not_null(nul);
    assert_not_null(nul->i_ops);
    assert_not_null(nul->i_ops->lookup);

    struct stat st;
    assert_eq(0, vfs_stat(nul, &st));
    assert_eq((uint32_t)(S_IFCHR | 0666), (uint32_t)st.st_mode);
    assert_true(st.st_rdev > 0);
    assert_eq(st.st_ino, st.st_rdev);
    assert_eq(1, st.st_nlink);
    vfs_node_put(nul);

    /* Verify vfs_generic_getattr preserves nlink == 0 for orphaned nodes */
    vfs_node_t orphan = {0};
    orphan.type = VFS_FILE;
    orphan.ino = 999;
    orphan.size = 4096;
    orphan.mode = S_IFREG | 0644;
    orphan.nlink = 0;
    orphan.node_flags = VFS_NODE_ORPHANED;
    assert_eq(0, vfs_generic_getattr(&orphan, &st));
    assert_eq(0, st.st_nlink);
    assert_eq(999, st.st_ino);
    assert_eq((uint32_t)(S_IFREG | 0644), (uint32_t)st.st_mode);
}

static void test_write_and_truncate_stat_consistency(void) {
    vfs_init();
    vfs_test_set_sched_ready(true);
    assert_eq(0, vfs_mount_fs("tmpfs", "/", NULL, NULL));

    vfs_node_t *created = NULL;
    assert_eq(0, vfs_create_file("/consistency.bin", "/", &created));
    assert_not_null(created);
    vfs_node_put(created);

    vfs_node_t *h1 = vfs_lookup("/consistency.bin");
    vfs_node_t *h2 = vfs_lookup("/consistency.bin");
    assert_not_null(h1);
    assert_not_null(h2);

    char payload[128];
    memset(payload, 'A', sizeof(payload));
    assert_eq(128, vfs_write(h1, 0, sizeof(payload), payload));

    struct stat st1, st2, st3;
    assert_eq(0, vfs_stat(h1, &st1));
    assert_eq(0, vfs_stat(h2, &st2));
    vfs_node_t *h3 = vfs_lookup("/consistency.bin");
    assert_not_null(h3);
    assert_eq(0, vfs_stat(h3, &st3));

    assert_eq(128, st1.st_size);
    assert_eq(128, st2.st_size);
    assert_eq(128, st3.st_size);
    vfs_node_put(h3);

    /* Truncate via h1 and verify h2 + fresh lookup see new size 32 */
    assert_eq(0, vfs_truncate(h1, 32));
    assert_eq(0, vfs_stat(h1, &st1));
    assert_eq(0, vfs_stat(h2, &st2));
    vfs_node_t *h4 = vfs_lookup("/consistency.bin");
    assert_not_null(h4);
    assert_eq(0, vfs_stat(h4, &st3));

    assert_eq(32, st1.st_size);
    assert_eq(32, st2.st_size);
    assert_eq(32, st3.st_size);

    vfs_node_put(h4);
    vfs_node_put(h2);
    vfs_node_put(h1);
}

static void test_erofs_eopnotsupp_and_exdev(void) {
    vfs_init();
    vfs_test_set_sched_ready(true);
    assert_eq(0, vfs_mount_fs("tmpfs", "/", NULL, NULL));
    assert_eq(0, vfs_mount_fs("procfs", "/proc", NULL, NULL));

    vfs_node_t *out = NULL;
    assert_eq(-EROFS, vfs_create_file("/proc/file", "/", &out));
    assert_null(out);
    assert_eq(-EROFS, vfs_mkdir("/proc/dir", "/"));
    assert_eq(-EROFS, vfs_unlink("/proc/meminfo", "/"));
    assert_eq(-EROFS, vfs_rmdir("/proc/dir", "/"));
    assert_eq(-EOPNOTSUPP, vfs_symlink("/target", "/proc/link", "/"));

    vfs_node_t *f = NULL;
    assert_eq(0, vfs_create_file("/a.txt", "/", &f));
    vfs_node_put(f);
    assert_eq(-EXDEV, vfs_rename("/a.txt", "/proc/a.txt", "/"));
}

static void format_mock_ext2_disk(void)
{
    memset(s_ram_disk, 0, sizeof(s_ram_disk));

    // Superblock at byte 1024 (sector 2)
    ext2_superblock_t *sb = (ext2_superblock_t *)(s_ram_disk + 1024);
    sb->s_inodes_count = 32;
    sb->s_blocks_count = 64;
    sb->s_r_blocks_count = 0;
    sb->s_free_blocks_count = 55;
    sb->s_free_inodes_count = 30;
    sb->s_first_data_block = 0;
    sb->s_log_block_size = 2; // 4096 bytes per block
    sb->s_log_frag_size = 2;
    sb->s_blocks_per_group = 64;
    sb->s_frags_per_group = 64;
    sb->s_inodes_per_group = 32;
    sb->s_magic = EXT2_MAGIC;
    sb->s_state = 1;
    sb->s_errors = 1;
    sb->s_rev_level = 1;
    sb->s_first_ino = 11;
    sb->s_inode_size = 128;

    // Block Group Descriptor at block 1 (byte 4096)
    ext2_bgdesc_t *bg = (ext2_bgdesc_t *)(s_ram_disk + 4096);
    bg->bg_block_bitmap = 2;
    bg->bg_inode_bitmap = 3;
    bg->bg_inode_table = 4;
    bg->bg_free_blocks_count = 55;
    bg->bg_free_inodes_count = 30;
    bg->bg_used_dirs_count = 1;

    // Block bitmap at block 2 (byte 2 * 4096 = 8192)
    uint8_t *bbitmap = s_ram_disk + 2 * 4096;
    bbitmap[0] = 0xFF; // bits 0..7
    bbitmap[1] = 0x01; // bit 8

    // Inode bitmap at block 3 (byte 3 * 4096 = 12288)
    uint8_t *ibitmap = s_ram_disk + 3 * 4096;
    ibitmap[0] = 0x03; // bits 0..1 (inodes 1 and 2)

    // Inode table starts at block 4 (byte 4 * 4096 = 16384)
    ext2_inode_t *root_ino = (ext2_inode_t *)(s_ram_disk + 4 * 4096 + 128);
    root_ino->i_mode = EXT2_S_IFDIR | 0755;
    root_ino->i_size = 4096;
    root_ino->i_links_count = 2;
    root_ino->i_blocks = 8; // 8 sectors = 4096 bytes
    root_ino->i_block[0] = 8; // data block 8

    // Root directory content at block 8 (byte 8 * 4096 = 32768)
    uint8_t *root_dir = s_ram_disk + 8 * 4096;
    ext2_dirent_t *dot = (ext2_dirent_t *)root_dir;
    dot->inode = 2;
    dot->rec_len = 12;
    dot->name_len = 1;
    dot->file_type = EXT2_FT_DIR;
    memcpy(dot->name, ".", 1);

    ext2_dirent_t *dotdot = (ext2_dirent_t *)(root_dir + 12);
    dotdot->inode = 2;
    dotdot->rec_len = 4096 - 12;
    dotdot->name_len = 2;
    dotdot->file_type = EXT2_FT_DIR;
    memcpy(dotdot->name, "..", 2);
}

void vfs_test_on_active_register(vfs_node_t *node)
{
    if (!s_check_active_register_lock) return;
    if (!node || !node->mount || !node->mount->fs_type) return;
    if (strcmp(node->mount->fs_type->name, "ext2") == 0) {
        ext2_fs_t *fs = (ext2_fs_t *)node->mount->fs_data;
        if (fs) {
            // mutex owner: 0=free, >0=holder — must be HELD during I/O
            assert_true(fs->lock.owner != 0);
        }
    } else if (strcmp(node->mount->fs_type->name, "vfat") == 0) {
        fat32_fs_t *fs = (fat32_fs_t *)node->mount->fs_data;
        if (fs) {
            // mutex owner: 0=free, >0=holder — must be HELD during I/O
            assert_true(fs->lock.owner != 0);
        }
    }
}

static fat32_fs_t *s_test_fat_fs = NULL;
static void on_fat_block_read(block_device_t *dev, uint64_t lba)
{
    (void)dev; (void)lba;
    if (s_test_fat_fs) {
        assert_true(s_test_fat_fs->lock.owner != 0);
    }
}

static void test_tmpfs_orphan_lifecycle_and_evict(void) {
    vfs_init();
    vfs_test_set_sched_ready(true);
    assert_eq(0, vfs_mount_fs("tmpfs", "/", NULL, NULL));

    vfs_node_t *created = NULL;
    assert_eq(0, vfs_create_file("/tmpfile", "/", &created));
    assert_not_null(created);
    vfs_node_put(created);

    vfs_node_t *h1 = vfs_lookup("/tmpfile");
    vfs_node_t *h2 = vfs_lookup("/tmpfile");
    assert_not_null(h1);
    assert_not_null(h2);

    char *buf4k = malloc(4096);
    memset(buf4k, 'Z', 4096);
    assert_eq(4096, vfs_write(h1, 0, 4096, buf4k));

    assert_eq(0, vfs_unlink("/tmpfile", "/"));

    /* Verify /tmpfile lookup now returns -ENOENT */
    vfs_node_t *n_gone = NULL;
    assert_eq(-ENOENT, vfs_lookup_at(AT_FDCWD, "/tmpfile", LOOKUP_FOLLOW, &n_gone));
    assert_null(n_gone);

    /* h1 and h2 are marked orphaned */
    assert_true(h1->node_flags & VFS_NODE_ORPHANED);
    assert_true(h2->node_flags & VFS_NODE_ORPHANED);

    struct stat st1, st2;
    assert_eq(0, vfs_stat(h1, &st1));
    assert_eq(0, vfs_stat(h2, &st2));
    assert_eq(0, st1.st_nlink);
    assert_eq(0, st2.st_nlink);
    assert_eq(4096, st1.st_size);
    assert_eq(4096, st2.st_size);

    /* Read via h2 */
    char *read_buf = malloc(4096);
    assert_eq(4096, vfs_read(h2, 0, 4096, read_buf));
    assert_eq(0, memcmp(buf4k, read_buf, 4096));

    /* Write extends orphan file */
    char extra[100];
    memset(extra, 'X', 100);
    assert_eq(100, vfs_write(h1, 4096, 100, extra));
    assert_eq(0, vfs_stat(h2, &st2));
    assert_eq(4196, st2.st_size);

    free(read_buf);
    free(buf4k);

    vfs_node_put(h1);
    vfs_node_put(h2);
}

static void test_ext2_orphan_deferred_reclaim_and_sole_reclaimer(void) {
    vfs_init();
    vfs_test_set_sched_ready(true);
    format_mock_ext2_disk();
    assert_eq(0, vfs_mount_fs("ext2", "/", &s_ram_block_dev, NULL));

    vfs_node_t *r = vfs_lookup("/");
    assert_not_null(r);
    vfs_mount_t *mp = r->mount;
    assert_not_null(mp);
    ext2_fs_t *fs = (ext2_fs_t *)mp->fs_data;
    assert_not_null(fs);
    vfs_node_put(r);
    assert_eq(0, fs->test_reclaim_count);

    /* Create /a.txt */
    vfs_node_t *h1 = NULL;
    assert_eq(0, vfs_create_file("/a.txt", "/", &h1));
    assert_not_null(h1);

    const char *data_old = "EXT2_OLD_DATA";
    assert_eq((int)strlen(data_old), vfs_write(h1, 0, strlen(data_old), (void *)data_old));

    vfs_node_t *h2 = vfs_lookup("/a.txt");
    assert_not_null(h2);
    assert_eq(h1->ino, h2->ino);

    /* Unlink /a.txt while h1 and h2 are open */
    assert_eq(0, vfs_unlink("/a.txt", "/"));
    assert_eq(0, fs->test_reclaim_count); // deferred!
    assert_true(h1->node_flags & VFS_NODE_ORPHANED);
    assert_true(h2->node_flags & VFS_NODE_ORPHANED);
    assert_eq(0, h1->nlink);
    assert_eq(0, h2->nlink);

    /* Create /b.txt - inode must NOT be reused */
    vfs_node_t *h_b = NULL;
    assert_eq(0, vfs_create_file("/b.txt", "/", &h_b));
    assert_not_null(h_b);
    assert_true(h_b->ino != h1->ino);

    const char *data_b = "EXT2_NEW_B";
    assert_eq((int)strlen(data_b), vfs_write(h_b, 0, strlen(data_b), (void *)data_b));

    const char *append = "_APPEND";
    assert_eq((int)strlen(append), vfs_write(h1, strlen(data_old), strlen(append), (void *)append));

    char r_buf[64] = {0};
    assert_eq((int)strlen(data_b), vfs_read(h_b, 0, sizeof(r_buf), r_buf));
    assert_str_eq("EXT2_NEW_B", r_buf);

    memset(r_buf, 0, sizeof(r_buf));
    assert_eq((int)(strlen(data_old) + strlen(append)), vfs_read(h2, 0, sizeof(r_buf), r_buf));
    assert_str_eq("EXT2_OLD_DATA_APPEND", r_buf);

    vfs_node_put(h_b);

    /* Drop h1: 1 handle left, reclaim_count remains 0 */
    vfs_node_put(h1);
    assert_eq(0, fs->test_reclaim_count);

    /* Drop h2: last handle, reclaim_count becomes 1 */
    vfs_node_put(h2);
    assert_eq(1, fs->test_reclaim_count);

    /* Zero-refcount pending-evict vs unlink race test */
    vfs_node_t *hc = NULL;
    assert_eq(0, vfs_create_file("/c.txt", "/", &hc));
    assert_not_null(hc);

    /* Simulate pending evict: refcount dropped to 0 before unlink */
    hc->refcount = 0;
    assert_eq(0, vfs_unlink("/c.txt", "/"));
    assert_eq(1, fs->test_reclaim_count); // unlink saw hc in active_nodes, did NOT reclaim!

    /* Now run evict_node on hc */
    hc->i_ops->evict_node(hc);
    assert_eq(2, fs->test_reclaim_count); // sole reclaimer executed!
    kfree(hc->name);
    kfree(hc);
}

static void test_fat32_shared_file_object_and_orphan_reclaim(void) {
    vfs_init();
    vfs_test_set_sched_ready(true);
    format_mock_fat32_disk();
    assert_eq(0, vfs_mount_fs("vfat", "/", &s_ram_block_dev, NULL));

    vfs_node_t *r = vfs_lookup("/");
    assert_not_null(r);
    vfs_mount_t *mp = r->mount;
    assert_not_null(mp);
    fat32_fs_t *fs = (fat32_fs_t *)mp->fs_data;
    assert_not_null(fs);
    vfs_node_put(r);
    s_test_fat_fs = fs;
    assert_eq(0, fs->test_reclaim_count);

    /* Create two empty files /e1.txt and /e2.txt */
    vfs_node_t *e1 = NULL;
    assert_eq(0, vfs_create_file("/e1.txt", "/", &e1));
    assert_not_null(e1);
    assert_true(e1->ino >= FAT_OBJECT_ID_BASE);

    vfs_node_t *e2 = NULL;
    assert_eq(0, vfs_create_file("/e2.txt", "/", &e2));
    assert_not_null(e2);
    assert_true(e2->ino >= FAT_OBJECT_ID_BASE);
    assert_true(e1->ino != e2->ino);

    /* Open second handle e1_dup */
    vfs_node_t *e1_dup = vfs_lookup("/e1.txt");
    assert_not_null(e1_dup);
    assert_eq(e1->ino, e1_dup->ino);
    assert_eq(e1->fs_data, e1_dup->fs_data);

    /* Write "HELLO_FAT" via e1 */
    const char *msg = "HELLO_FAT";
    assert_eq(9, vfs_write(e1, 0, 9, (void *)msg));

    struct stat st_dup;
    assert_eq(0, vfs_stat(e1_dup, &st_dup));
    assert_eq(9, st_dup.st_size);

    /* Read via e1_dup with s_on_block_read asserting fat_lifecycle_lock held */
    s_on_block_read = on_fat_block_read;
    char r_fat[32] = {0};
    assert_eq(9, vfs_read(e1_dup, 0, sizeof(r_fat), r_fat));
    assert_str_eq("HELLO_FAT", r_fat);
    s_on_block_read = NULL;

    /* Truncate e1 to 0 */
    assert_eq(0, vfs_truncate(e1, 0));
    fat_file_object_t *e1_obj = (fat_file_object_t *)e1->fs_data;
    assert_not_null(e1_obj);
    assert_eq(0, e1_obj->first_cluster);
    assert_eq(0, e1_obj->size);
    assert_eq(0, vfs_read(e1_dup, 0, sizeof(r_fat), r_fat));

    /* Unlink /e1.txt while e1 and e1_dup are open (0-byte empty orphan) */
    assert_eq(0, vfs_unlink("/e1.txt", "/"));
    assert_true(e1->node_flags & VFS_NODE_ORPHANED);
    assert_true(e1_dup->node_flags & VFS_NODE_ORPHANED);

    /* Create /reuse.txt which can reuse the deleted dirent slot */
    vfs_node_t *r_node = NULL;
    assert_eq(0, vfs_create_file("/reuse.txt", "/", &r_node));
    assert_not_null(r_node);
    assert_true(r_node->ino != e1->ino);

    /* Write "ORPHAN_WRITE" to unlinked empty e1 */
    const char *orph_data = "ORPHAN_WRITE";
    assert_eq(12, vfs_write(e1, 0, 12, (void *)orph_data));

    memset(r_fat, 0, sizeof(r_fat));
    assert_eq(12, vfs_read(e1_dup, 0, sizeof(r_fat), r_fat));
    assert_str_eq("ORPHAN_WRITE", r_fat);

    struct stat st_reuse;
    assert_eq(0, vfs_stat(r_node, &st_reuse));
    assert_eq(0, st_reuse.st_size);

    vfs_node_put(r_node);

    /* Drop e1 (reclaim_count still 0) */
    vfs_node_put(e1);
    assert_eq(0, fs->test_reclaim_count);

    /* Drop e1_dup (reclaims cluster chain) */
    vfs_node_put(e1_dup);
    assert_eq(1, fs->test_reclaim_count);

    /* Test rename /e2.txt -> /renamed.txt while e2 open */
    assert_eq(0, vfs_rename("/e2.txt", "/renamed.txt", "/"));
    const char *after_rename = "AFTER_RENAME";
    assert_eq(12, vfs_write(e2, 0, 12, (void *)after_rename));

    vfs_node_t *fresh_renamed = vfs_lookup("/renamed.txt");
    assert_not_null(fresh_renamed);
    struct stat st_ren;
    assert_eq(0, vfs_stat(fresh_renamed, &st_ren));
    assert_eq(12, st_ren.st_size);

    memset(r_fat, 0, sizeof(r_fat));
    assert_eq(12, vfs_read(fresh_renamed, 0, sizeof(r_fat), r_fat));
    assert_str_eq("AFTER_RENAME", r_fat);

    vfs_node_put(fresh_renamed);
    vfs_node_put(e2);

    s_test_fat_fs = NULL;
}

static void test_ext2_disk_inode_metadata_stat(void) {
    vfs_init();
    vfs_test_set_sched_ready(true);
    format_mock_ext2_disk();
    assert_eq(0, vfs_mount_fs("ext2", "/", &s_ram_block_dev, NULL));

    /* Create file /meta.txt */
    vfs_node_t *node = NULL;
    assert_eq(0, vfs_create_file("/meta.txt", "/", &node));
    assert_not_null(node);
    uint32_t ino = (uint32_t)node->ino;
    vfs_node_put(node);

    /* Modify on-disk inode metadata directly */
    ext2_inode_t *d_ino = (ext2_inode_t *)(s_ram_disk + 4 * 4096 + (ino - 1) * 128);
    d_ino->i_uid   = 1000;
    d_ino->i_gid   = 2000;
    d_ino->i_mode  = EXT2_S_IFREG | 0640;
    d_ino->i_atime = 111;
    d_ino->i_mtime = 222;
    d_ino->i_ctime = 333;

    /* Fresh lookup to populate from disk inode */
    vfs_node_t *target = vfs_lookup("/meta.txt");
    assert_not_null(target);

    struct stat st;
    assert_eq(0, vfs_stat(target, &st));
    assert_eq(1000, st.st_uid);
    assert_eq(2000, st.st_gid);
    assert_eq((uint32_t)(S_IFREG | 0640), (uint32_t)st.st_mode);
    assert_eq(111, st.st_atime);
    assert_eq(222, st.st_mtime);
    assert_eq(333, st.st_ctime);
    assert_eq(4096, st.st_blksize);
    assert_eq(d_ino->i_blocks, st.st_blocks);

    vfs_node_put(target);
}

static void test_fat32_rmdir_open_dir_deferred_reclaim(void) {
    vfs_init();
    vfs_test_set_sched_ready(true);
    format_mock_fat32_disk();
    assert_eq(0, vfs_mount_fs("vfat", "/", &s_ram_block_dev, NULL));

    vfs_node_t *r = vfs_lookup("/");
    assert_not_null(r);
    vfs_mount_t *mp = r->mount;
    assert_not_null(mp);
    fat32_fs_t *fs = (fat32_fs_t *)mp->fs_data;
    assert_not_null(fs);
    vfs_node_put(r);
    assert_eq(0, fs->test_reclaim_count);

    /* Create empty directory /sub */
    assert_eq(0, vfs_mkdir("/sub", "/"));

    /* Lookup and hold reference to /sub */
    vfs_node_t *sub = vfs_lookup("/sub");
    assert_not_null(sub);
    assert_eq(VFS_DIR, sub->type);
    assert_eq(0, fs->test_reclaim_count);

    /* Call vfs_rmdir on /sub while sub node is open */
    assert_eq(0, vfs_rmdir("/sub", "/"));
    /* Deferred: cluster chain NOT yet reclaimed because sub is active */
    assert_eq(0, fs->test_reclaim_count);
    assert_true(sub->node_flags & VFS_NODE_ORPHANED);
    assert_eq(0, sub->nlink);

    /* Dropping sub triggers evict_node which reclaims the cluster chain */
    vfs_node_put(sub);
    assert_eq(1, fs->test_reclaim_count);
}

static void test_tmpfs_read_truncate_holes(void) {
    vfs_init();
    vfs_test_set_sched_ready(true);
    assert_eq(0, vfs_mount_fs("tmpfs", "/", NULL, NULL));

    vfs_node_t *f = NULL;
    assert_eq(0, vfs_create_file("/holes.bin", "/", &f));
    assert_not_null(f);

    /* Only truncate-extend an empty file: size 8193, blocks stay
     * unallocated — every read below spans sparse holes. */
    assert_eq(0, vfs_truncate(f, 8193));

    static char zeros[8193];
    char *buf = malloc(8193);
    assert_not_null(buf);

    /* Full-file read covering three hole blocks (loop segmentation) */
    memset(buf, 0xA5, 8193);
    assert_eq(8193, vfs_read(f, 0, 8193, buf));
    assert_eq(0, memcmp(buf, zeros, 8193));

    /* Straddle the blk0 -> blk1 boundary */
    memset(buf, 0xA5, 64);
    assert_eq(6, vfs_read(f, 4094, 6, buf));
    assert_eq(0, memcmp(buf, zeros, 6));

    /* Straddle the blk2 boundary down to EOF */
    memset(buf, 0xA5, 64);
    assert_eq(13, vfs_read(f, 8180, 40, buf));
    assert_eq(0, memcmp(buf, zeros, 13));

    /* 4095 .. 8193: ends exactly at EOF */
    memset(buf, 0xA5, 8193);
    assert_eq(4098, vfs_read(f, 4095, 4098, buf));
    assert_eq(0, memcmp(buf, zeros, 4098));

    /* Short read clamped at the last byte: 1 of 2 requested */
    memset(buf, 0xA5, 64);
    assert_eq(1, vfs_read(f, 8192, 2, buf));
    assert_eq(0, memcmp(buf, zeros, 1));

    /* EOF reads */
    assert_eq(0, vfs_read(f, 8193, 4, buf));
    assert_eq(0, vfs_read(f, 16384, 4, buf));

    /* Write into the hole, then overwrite earlier blocks without growing.
     * Leave the lookup cursor on a block that truncation will free. */
    char marker = 'X';
    assert_eq(1, vfs_write(f, 8192, 1, &marker));
    assert_eq(1, vfs_write(f, 0, 1, &marker));
    assert_eq(1, vfs_write(f, 4096, 1, &marker));
    assert_eq(0, vfs_truncate(f, 4096));
    assert_eq(0, vfs_truncate(f, 8193));
    assert_eq(1, vfs_write(f, 8192, 1, &marker));
    assert_eq(8193, vfs_read(f, 0, 8193, buf));
    assert_eq('X', buf[0]);
    assert_eq(0, memcmp(buf + 1, zeros, 8191));
    assert_eq('X', buf[8192]);

    free(buf);
    vfs_node_put(f);
}

static void test_rename_same_file_keeps_identity(void) {
    static const char payload[2] = { 'O', 'K' };
    char rbuf[16];

    /* ── ext2: same-path rename keeps disk inode identity ── */
    vfs_init();
    vfs_test_set_sched_ready(true);
    format_mock_ext2_disk();
    assert_eq(0, vfs_mount_fs("ext2", "/", &s_ram_block_dev, NULL));
    vfs_node_t *r = vfs_lookup("/");
    assert_not_null(r);
    ext2_fs_t *efs = (ext2_fs_t *)r->mount->fs_data;
    vfs_node_put(r);
    assert_not_null(efs);

    vfs_node_t *h = NULL;
    assert_eq(0, vfs_create_file("/id.txt", "/", &h));
    assert_not_null(h);
    uint64_t ino_e = h->ino;
    assert_eq(2, vfs_write(h, 0, 2, (void *)payload));

    assert_eq(0, vfs_rename("/id.txt", "/id.txt", "/"));

    vfs_node_t *n2 = vfs_lookup("/id.txt");
    if (n2) {
        assert_eq(ino_e, n2->ino);
        assert_eq(1, n2->nlink);
        assert_true((n2->node_flags & VFS_NODE_ORPHANED) == 0);
        assert_eq(0, efs->test_reclaim_count);
        memset(rbuf, 0, sizeof(rbuf));
        assert_eq(2, vfs_read(n2, 0, sizeof(rbuf), rbuf));
        assert_eq(0, memcmp(rbuf, payload, 2));
        vfs_node_put(n2);
    } else {
        assert_not_null(n2);
    }
    vfs_node_put(h);

    /* Release all old handles, then lookup again: content survives */
    n2 = vfs_lookup("/id.txt");
    if (n2) {
        memset(rbuf, 0, sizeof(rbuf));
        assert_eq(2, vfs_read(n2, 0, sizeof(rbuf), rbuf));
        assert_eq(0, memcmp(rbuf, payload, 2));
        vfs_node_put(n2);
    } else {
        assert_not_null(n2);
    }

    /* ── vfat: 8.3 case-alias rename resolves to the same dirent slot ── */
    vfs_init();
    vfs_test_set_sched_ready(true);
    format_mock_fat32_disk();
    assert_eq(0, vfs_mount_fs("vfat", "/", &s_ram_block_dev, NULL));
    r = vfs_lookup("/");
    assert_not_null(r);
    fat32_fs_t *ffs = (fat32_fs_t *)r->mount->fs_data;
    vfs_node_put(r);
    assert_not_null(ffs);

    h = NULL;
    assert_eq(0, vfs_create_file("/mark.txt", "/", &h));
    assert_not_null(h);
    uint64_t ino_f = h->ino;
    assert_eq(2, vfs_write(h, 0, 2, (void *)payload));

    assert_eq(0, vfs_rename("/mark.txt", "/MARK.TXT", "/"));

    n2 = vfs_lookup("/MARK.TXT");
    if (n2) {
        assert_eq(ino_f, n2->ino);
        assert_eq(1, n2->nlink);
        assert_true((n2->node_flags & VFS_NODE_ORPHANED) == 0);
        assert_eq(0, ffs->test_reclaim_count);
        memset(rbuf, 0, sizeof(rbuf));
        assert_eq(2, vfs_read(n2, 0, sizeof(rbuf), rbuf));
        assert_eq(0, memcmp(rbuf, payload, 2));
        vfs_node_put(n2);
    } else {
        assert_not_null(n2);
    }
    vfs_node_put(h);

    n2 = vfs_lookup("/MARK.TXT");
    if (n2) {
        memset(rbuf, 0, sizeof(rbuf));
        assert_eq(2, vfs_read(n2, 0, sizeof(rbuf), rbuf));
        assert_eq(0, memcmp(rbuf, payload, 2));
        vfs_node_put(n2);
    } else {
        assert_not_null(n2);
    }

    /* ── tmpfs: same-path rename keeps the internal node ──
     * Ordered last: the pre-fix implementation treats the source as the
     * unlink target, drops it from the parent, then re-finds the name —
     * a process-level OOB/crash.  ext2/vfat failures print first. */
    vfs_init();
    vfs_test_set_sched_ready(true);
    assert_eq(0, vfs_mount_fs("tmpfs", "/", NULL, NULL));

    h = NULL;
    assert_eq(0, vfs_create_file("/id.bin", "/", &h));
    assert_not_null(h);
    uint64_t ino_t = h->ino;
    assert_eq(2, vfs_write(h, 0, 2, (void *)payload));

    assert_eq(0, vfs_rename("/id.bin", "/id.bin", "/"));

    n2 = vfs_lookup("/id.bin");
    if (n2) {
        assert_eq(ino_t, n2->ino);
        assert_eq(1, n2->nlink);
        assert_true((n2->node_flags & VFS_NODE_ORPHANED) == 0);
        memset(rbuf, 0, sizeof(rbuf));
        assert_eq(2, vfs_read(n2, 0, sizeof(rbuf), rbuf));
        assert_eq(0, memcmp(rbuf, payload, 2));
        vfs_node_put(n2);
    } else {
        assert_not_null(n2);
    }
    vfs_node_put(h);

    n2 = vfs_lookup("/id.bin");
    if (n2) {
        memset(rbuf, 0, sizeof(rbuf));
        assert_eq(2, vfs_read(n2, 0, sizeof(rbuf), rbuf));
        assert_eq(0, memcmp(rbuf, payload, 2));
        vfs_node_put(n2);
    } else {
        assert_not_null(n2);
    }
}



/* ══ Section: mount_tree (test_vfs_mount_tree.c, 5 cases) ══ */
static void test_submount_downward_and_dotdot_upward_crossing(void) {
    vfs_init();
    assert_eq(0, vfs_mount_fs("tmpfs", "/", NULL, NULL));
    assert_eq(0, vfs_mkdir("/mnt", "/"));

    /* Mount tmpfs at /mnt/usb without pre-creating /mnt/usb (stub mountpoint) */
    assert_eq(0, vfs_mount_fs("tmpfs", "/mnt/usb", NULL, NULL));

    vfs_node_t *root = vfs_lookup("/");
    vfs_node_t *usb_root = vfs_lookup("/mnt/usb");
    assert_not_null(root);
    assert_not_null(usb_root);
    assert_true(root->mount != usb_root->mount);
    assert_not_null(usb_root->mount->mountpoint);
    assert_true(usb_root->mount->mountpoint->node_flags & VFS_NODE_MOUNT_STUB);

    /* Create file inside submount and read it back via fresh path walk */
    vfs_node_t *f = NULL;
    assert_eq(0, vfs_create_file("/mnt/usb/hello.txt", "/", &f));
    assert_not_null(f);
    assert_eq(11, vfs_write(f, 0, 11, "SUBMOUNT_OK"));

    char resolved[128] = {0};
    assert_true(vfs_resolve_path(f, resolved, sizeof(resolved)) > 0);
    assert_str_eq("/mnt/usb/hello.txt", resolved);
    vfs_node_put(f);

    vfs_node_t *f2 = vfs_lookup("/mnt/usb/hello.txt");
    assert_not_null(f2);
    char buf[32] = {0};
    assert_eq(11, vfs_read(f2, 0, sizeof(buf), buf));
    assert_str_eq("SUBMOUNT_OK", buf);
    vfs_node_put(f2);

    /* Upward ".." crossing from submount root back to /mnt and / */
    vfs_node_t *up_mnt = vfs_lookup("/mnt/usb/..");
    assert_not_null(up_mnt);
    assert_true(up_mnt->mount == root->mount);
    assert_str_eq("mnt", up_mnt->name);
    vfs_node_put(up_mnt);

    vfs_node_t *up_root = vfs_lookup("/mnt/usb/../..");
    assert_not_null(up_root);
    assert_true(up_root == root);
    vfs_node_put(up_root);

    vfs_node_put(usb_root);
    vfs_node_put(root);
}

static void test_fresh_parent_lookup_and_case_insensitive_vfat_parent(void) {
    vfs_init();
    format_mock_fat32_disk();
    assert_eq(0, vfs_mount_fs("vfat", "/", &s_ram_block_dev, NULL));
    assert_eq(0, vfs_mkdir("/MNT", "/"));

    /* Mount tmpfs on /mnt/usb (parent is case-insensitive vfat) */
    assert_eq(0, vfs_mount_fs("tmpfs", "/mnt/usb", NULL, NULL));

    vfs_node_t *f = NULL;
    assert_eq(0, vfs_create_file("/mnt/usb/case.txt", "/", &f));
    assert_not_null(f);
    assert_eq(4, vfs_write(f, 0, 4, "VFAT"));
    vfs_node_put(f);

    /* Re-lookup with mixed case on both parent and submount name */
    vfs_node_t *l1 = vfs_lookup("/mnt/USB/case.txt");
    assert_not_null(l1);
    vfs_node_put(l1);

    vfs_node_t *l2 = vfs_lookup("/MNT/usb/case.txt");
    assert_not_null(l2);
    vfs_node_put(l2);

    vfs_node_t *l3 = vfs_lookup("/MNT/USB/..");
    assert_not_null(l3);
    assert_eq(0, strcasecmp(l3->name, "MNT"));
    vfs_node_put(l3);
}

static int count_dirent_name(vfs_node_t *dir, const char *target)
{
    uint8_t raw[2048];
    uint64_t pos = 0;
    int matches = 0;

    for (;;) {
        int n = vfs_getdents(dir, (struct linux_dirent64 *)raw, sizeof(raw), &pos);
        assert_true(n >= 0);
        if (n == 0) break;
        int off = 0;
        while (off < n) {
            struct linux_dirent64 *de = (struct linux_dirent64 *)(raw + off);
            if (strcmp(de->d_name, target) == 0) {
                matches++;
            }
            off += de->d_reclen;
        }
    }
    return matches;
}

static void test_getdents_submount_injection_and_deduplication(void) {
    vfs_init();
    assert_eq(0, vfs_mount_fs("tmpfs", "/", NULL, NULL));
    assert_eq(0, vfs_mkdir("/mnt", "/"));
    assert_eq(0, vfs_mkdir("/mnt/existing_dir", "/"));

    /* /mnt/usb is stub-backed; /mnt/existing_dir already exists in /mnt */
    assert_eq(0, vfs_mount_fs("tmpfs", "/mnt/usb", NULL, NULL));
    assert_eq(0, vfs_mount_fs("tmpfs", "/mnt/existing_dir", NULL, NULL));

    vfs_node_t *root = vfs_lookup("/");
    assert_not_null(root);
    assert_eq(1, count_dirent_name(root, "mnt"));
    assert_eq(0, count_dirent_name(root, "usb"));
    assert_eq(0, count_dirent_name(root, "existing_dir"));
    vfs_node_put(root);

    vfs_node_t *mnt = vfs_lookup("/mnt");
    assert_not_null(mnt);
    assert_eq(1, count_dirent_name(mnt, "usb"));
    assert_eq(1, count_dirent_name(mnt, "existing_dir"));
    vfs_node_put(mnt);
}

static void test_mount_protection_ebusy_and_mount_validation(void) {
    vfs_init();
    assert_eq(0, vfs_mount_fs("tmpfs", "/", NULL, NULL));
    assert_eq(0, vfs_mkdir("/a", "/"));
    assert_eq(0, vfs_mkdir("/a/d", "/"));
    assert_eq(0, vfs_mkdir("/b", "/"));

    vfs_node_t *reg = NULL;
    assert_eq(0, vfs_create_file("/regular.txt", "/", &reg));
    vfs_node_put(reg);

    /* Mount validation errors */
    assert_eq(-EBUSY, vfs_mount_fs("tmpfs", "/", NULL, NULL));
    assert_eq(-ENOENT, vfs_mount_fs("tmpfs", "/missing_parent/sub", NULL, NULL));
    assert_eq(-ENOTDIR, vfs_mount_fs("tmpfs", "/regular.txt/sub", NULL, NULL));
    assert_eq(-ENOTDIR, vfs_mount_fs("tmpfs", "/regular.txt", NULL, NULL));

    /* Mount at /a/d/usb and verify duplicate mount returns -EBUSY */
    assert_eq(0, vfs_mount_fs("tmpfs", "/a/d/usb", NULL, NULL));
    assert_eq(-EBUSY, vfs_mount_fs("tmpfs", "/a/d/usb", NULL, NULL));

    /* Renaming or removing mountpoint or any ancestor must return -EBUSY */
    assert_eq(-EBUSY, vfs_rename("/a/d", "/b/d", "/"));
    assert_eq(-EBUSY, vfs_rename("/a", "/b/a", "/"));
    assert_eq(-EBUSY, vfs_rename("/a/d/usb", "/a/d/usb2", "/"));
    assert_eq(-EBUSY, vfs_rmdir("/a/d", "/"));
    assert_eq(-EBUSY, vfs_rmdir("/a/d/usb", "/"));

    /* Ancestor chain must remain intact after rejected renames */
    vfs_node_t *anc_a = vfs_lookup("/a/d/usb/../..");
    assert_not_null(anc_a);
    assert_str_eq("a", anc_a->name);
    vfs_node_put(anc_a);
}

static int root_with_file_mount(struct vfs_mount *mp, block_device_t *dev, void *data)
{
    const vfs_fs_type_t *t = vfs_find_filesystem("tmpfs");
    if (!t || !t->mount) return -ENODEV;
    int rc = t->mount(mp, dev, data);
    if (rc < 0) return rc;
    vfs_node_t *f = NULL;
    int crc = mp->root->i_ops->create(mp->root, "conflict_file", 0644, &f);
    if (crc == 0 && f) {
        vfs_node_put(f);
    }
    return 0;
}

static vfs_fs_type_t s_root_conflict_fs = {
    .name = "root_conflict_tmpfs",
    .fs_flags = 0,
    .mount = root_with_file_mount,
};

static void test_pre_root_pending_submounts_depth_order_and_rollback(void) {
    vfs_init();

    /* Queue pending submounts out of depth order before "/" is mounted */
    devfs_init();
    assert_eq(0, vfs_mount_fs("tmpfs", "/mnt/deep/sub", NULL, NULL));
    assert_eq(0, vfs_mount_fs("tmpfs", "/mnt", NULL, NULL));
    assert_eq(0, vfs_mount_fs("tmpfs", "/mnt/deep", NULL, NULL));

    /* Early pre-root lookup on /dev works before "/" is mounted */
    vfs_node_t *early_null = vfs_lookup("/dev/null");
    assert_not_null(early_null);
    vfs_node_put(early_null);

    /* Mount "/" -> binds all pending submounts in depth order */
    assert_eq(0, vfs_mount_fs("tmpfs", "/", NULL, NULL));

    vfs_node_t *deep_parent = vfs_lookup("/mnt/deep/sub/..");
    assert_not_null(deep_parent);
    vfs_node_put(deep_parent);

    vfs_node_t *mnt_root = vfs_lookup("/mnt/deep/sub/../..");
    assert_not_null(mnt_root);
    vfs_node_put(mnt_root);

    vfs_node_t *global_root = vfs_lookup("/mnt/deep/sub/../../..");
    assert_not_null(global_root);
    vfs_node_t *expected_root = vfs_lookup("/");
    assert_true(global_root == expected_root);

    vfs_node_put(expected_root);
    vfs_node_put(global_root);

    /* Pending submount rollback when root contains a non-dir at pending mountpoint */
    vfs_init();
    assert_eq(0, vfs_register_filesystem(&s_root_conflict_fs));
    assert_eq(0, vfs_mount_fs("tmpfs", "/conflict_file", NULL, NULL));
    assert_eq(-ENOTDIR, vfs_mount_fs("root_conflict_tmpfs", "/", NULL, NULL));
    assert_null(vfs_lookup("/"));
}



/* ══ Section: dcache (test_vfs_dcache.c, 8 cases) ══ */
static void test_dcache_hit_miss_and_case_insensitive_vfat(void) {
    vfs_init();
    assert_eq(0, vfs_mount_fs("tmpfs", "/", NULL, NULL));

    vfs_node_t *f = NULL;
    assert_eq(0, vfs_create_file("/alpha.txt", "/", &f));
    vfs_node_put(f);

    uint64_t hits = 0, misses = 0, evictions = 0;
    dcache_get_stats(&hits, &misses, &evictions);
    assert_eq(0, hits);

    /* First lookup misses dcache and inserts /alpha.txt */
    vfs_node_t *n1 = vfs_lookup("/alpha.txt");
    assert_not_null(n1);
    dcache_get_stats(&hits, &misses, &evictions);
    assert_eq(0, hits);
    assert_true(misses >= 1);

    /* Second lookup hits dcache and returns the exact same cached vfs_node_t */
    uint64_t prev_misses = misses;
    vfs_node_t *n2 = vfs_lookup("/alpha.txt");
    assert_not_null(n2);
    assert_true(n1 == n2);
    dcache_get_stats(&hits, &misses, &evictions);
    assert_eq(1, hits);
    assert_eq(prev_misses, misses);
    vfs_node_put(n2);
    vfs_node_put(n1);

    /* Case-insensitive vfat mount must hit dcache across case variants */
    vfs_init();
    format_mock_fat32_disk();
    assert_eq(0, vfs_mount_fs("vfat", "/", &s_ram_block_dev, NULL));

    vfs_node_t *vf = NULL;
    assert_eq(0, vfs_create_file("/README.TXT", "/", &vf));
    vfs_node_put(vf);

    vfs_node_t *v1 = vfs_lookup("/README.TXT");
    assert_not_null(v1);
    dcache_get_stats(&hits, &misses, &evictions);
    uint64_t hits_after_v1 = hits;

    vfs_node_t *v2 = vfs_lookup("/readme.txt");
    assert_not_null(v2);
    assert_true(v1 == v2);
    dcache_get_stats(&hits, &misses, &evictions);
    assert_eq(hits_after_v1 + 1, hits);

    vfs_node_t *v3 = vfs_lookup("/ReAdMe.TxT");
    assert_not_null(v3);
    assert_true(v1 == v3);
    dcache_get_stats(&hits, &misses, &evictions);
    assert_eq(hits_after_v1 + 2, hits);

    vfs_node_put(v3);
    vfs_node_put(v2);
    vfs_node_put(v1);
}

static void test_dcache_lru_256_capacity_eviction_and_submount_parent_rebuild(void) {
    vfs_init();
    assert_eq(0, vfs_mount_fs("tmpfs", "/", NULL, NULL));
    assert_eq(0, vfs_mkdir("/mnt", "/"));
    assert_eq(0, vfs_mkdir("/mnt/usb", "/"));
    assert_eq(0, vfs_mount_fs("tmpfs", "/mnt/usb", NULL, NULL));

    vfs_node_t *sub_f = NULL;
    assert_eq(0, vfs_create_file("/mnt/usb/payload.txt", "/", &sub_f));
    assert_eq(7, vfs_write(sub_f, 0, 7, "USB_256"));
    vfs_node_put(sub_f);

    /* Create and lookup 300 files in "/" to overflow the 256-entry dcache */
    vfs_node_t *first_cached = NULL;
    for (int i = 0; i < 300; i++) {
        char path[64];
        snprintf(path, sizeof(path), "/lru_%03d", i);
        vfs_node_t *created = NULL;
        assert_eq(0, vfs_create_file(path, "/", &created));
        vfs_node_put(created);

        vfs_node_t *looked = vfs_lookup(path);
        assert_not_null(looked);
        if (i == 0) {
            /* Keep an extra ref on /lru_000 to verify refcount balance after LRU eviction */
            first_cached = vfs_node_get(looked);
            assert_eq(3u, first_cached->refcount); /* dcache(1) + looked(1) + first_cached(1) */
        }
        vfs_node_put(looked);
    }

    uint64_t hits = 0, misses = 0, evictions = 0;
    dcache_get_stats(&hits, &misses, &evictions);
    assert_true(evictions >= 44);

    /* /lru_000 was evicted from dcache, so only first_cached's ref (1) remains */
    assert_eq(1u, first_cached->refcount);
    vfs_node_put(first_cached);

    /* /mnt was also evicted from dcache; looking up /mnt/usb/payload.txt must rebuild /mnt and cross submount */
    vfs_node_t *re_usb = vfs_lookup("/mnt/usb/payload.txt");
    assert_not_null(re_usb);
    char buf[16] = {0};
    assert_eq(7, vfs_read(re_usb, 0, sizeof(buf), buf));
    assert_str_eq("USB_256", buf);
    vfs_node_put(re_usb);
}

static void test_dcache_concurrent_lookup_unlink_generation_barrier(void) {
    vfs_init();
    assert_eq(0, vfs_mount_fs("tmpfs", "/", NULL, NULL));

    vfs_node_t *created = NULL;
    assert_eq(0, vfs_create_file("/race.txt", "/", &created));
    assert_eq(9, vfs_write(created, 0, 9, "RACE_DATA"));
    vfs_node_put(created);

    vfs_node_t *root = vfs_lookup("/");
    assert_not_null(root);

    /* Step 1: CPU A starts lookup, misses dcache, and obtains lookup_gen */
    uint64_t lookup_gen = 0;
    vfs_node_t *cached = dcache_lookup_begin(root, "race.txt", &lookup_gen);
    assert_null(cached);
    assert_true(lookup_gen != 0);

    /* Step 2: CPU A completes backend i_ops->lookup and registers child */
    vfs_node_t *child_a = NULL;
    assert_eq(0, root->i_ops->lookup(root, "race.txt", &child_a));
    assert_not_null(child_a);
    vfs_active_node_register(child_a);

    /* Step 3: CPU B unlinks /race.txt before CPU A calls dcache_insert_validated */
    assert_eq(0, vfs_unlink("/race.txt", "/"));
    assert_true(child_a->node_flags & VFS_NODE_ORPHANED);

    /* Step 4: CPU A attempts dcache_insert_validated with stale lookup_gen -> MUST be rejected */
    dcache_insert_validated(root, "race.txt", child_a, lookup_gen);
    assert_eq(1u, child_a->refcount); /* dcache did NOT take a ref */

    /* Verify /race.txt is NOT in dcache and vfs_lookup returns NULL */
    assert_null(vfs_lookup("/race.txt"));

    /* Verify CPU A can still safely read its open orphan handle before final put */
    char buf[16] = {0};
    assert_eq(9, vfs_read(child_a, 0, sizeof(buf), buf));
    assert_str_eq("RACE_DATA", buf);

    vfs_node_put(child_a);
    vfs_node_put(root);
}

static void test_dcache_metadata_stat_consistency_across_write_and_truncate(void) {
    vfs_init();
    assert_eq(0, vfs_mount_fs("tmpfs", "/", NULL, NULL));

    vfs_node_t *f = NULL;
    assert_eq(0, vfs_create_file("/meta.bin", "/", &f));
    vfs_node_put(f);

    /* Populate dcache by looking up /meta.bin */
    vfs_node_t *cached_h = vfs_lookup("/meta.bin");
    vfs_node_t *open_h = vfs_lookup("/meta.bin");
    assert_not_null(cached_h);
    assert_true(cached_h == open_h);

    struct stat st;
    assert_eq(0, vfs_stat(cached_h, &st));
    assert_eq(0, st.st_size);

    /* Write 200 bytes via open_h */
    char data[200];
    memset(data, 'M', sizeof(data));
    assert_eq(200, vfs_write(open_h, 0, sizeof(data), data));

    struct stat st_cached, st_open, st_rebuilt;
    assert_eq(0, vfs_stat(cached_h, &st_cached));
    assert_eq(0, vfs_stat(open_h, &st_open));

    /* Evict from dcache and lookup a fresh node to verify rebuilt node matches too */
    dcache_flush_mount(cached_h->mount);
    vfs_node_t *rebuilt_h = vfs_lookup("/meta.bin");
    assert_not_null(rebuilt_h);
    assert_eq(0, vfs_stat(rebuilt_h, &st_rebuilt));

    assert_eq(200, st_cached.st_size);
    assert_eq(200, st_open.st_size);
    assert_eq(200, st_rebuilt.st_size);

    /* Truncate to 48 bytes and verify all three again */
    assert_eq(0, vfs_truncate(open_h, 48));
    assert_eq(0, vfs_stat(cached_h, &st_cached));
    assert_eq(0, vfs_stat(open_h, &st_open));
    dcache_flush_mount(cached_h->mount);
    vfs_node_put(rebuilt_h);
    rebuilt_h = vfs_lookup("/meta.bin");
    assert_not_null(rebuilt_h);
    assert_eq(0, vfs_stat(rebuilt_h, &st_rebuilt));

    assert_eq(48, st_cached.st_size);
    assert_eq(48, st_open.st_size);
    assert_eq(48, st_rebuilt.st_size);

    vfs_node_put(rebuilt_h);
    vfs_node_put(open_h);
    vfs_node_put(cached_h);
}

static void test_dcache_rename_directory_flushes_descendant_parent_chain(void) {
    vfs_init();
    assert_eq(0, vfs_mount_fs("tmpfs", "/", NULL, NULL));
    assert_eq(0, vfs_mkdir("/a", "/"));
    assert_eq(0, vfs_mkdir("/a/d", "/"));
    assert_eq(0, vfs_mkdir("/a/d/sub", "/"));
    assert_eq(0, vfs_mkdir("/b", "/"));

    /* Warm dcache with /a/d/sub */
    vfs_node_t *old_sub = vfs_lookup("/a/d/sub");
    assert_not_null(old_sub);
    char path_before[128] = {0};
    assert_true(vfs_resolve_path(old_sub, path_before, sizeof(path_before)) > 0);
    assert_str_eq("/a/d/sub", path_before);
    vfs_node_put(old_sub);

    /* Move /a/d -> /b/d */
    assert_eq(0, vfs_rename("/a/d", "/b/d", "/"));
    assert_null(vfs_lookup("/a/d/sub"));

    /* Lookup /b/d/sub: must NOT have stale parent pointing to /a/d */
    vfs_node_t *new_sub = vfs_lookup("/b/d/sub");
    assert_not_null(new_sub);
    char path_after[128] = {0};
    assert_true(vfs_resolve_path(new_sub, path_after, sizeof(path_after)) > 0);
    assert_str_eq("/b/d/sub", path_after);
    vfs_node_put(new_sub);

    vfs_node_t *up_two = vfs_lookup("/b/d/sub/../..");
    assert_not_null(up_two);
    assert_str_eq("b", up_two->name);
    vfs_node_put(up_two);
}

static void test_dcache_no_dcache_bypass_devfs_procfs_and_node_flag(void) {
    vfs_init();
    devfs_init();
    assert_eq(0, vfs_mount_fs("tmpfs", "/", NULL, NULL));
    assert_eq(0, vfs_mount_fs("procfs", "/proc", NULL, NULL));

    uint64_t h0 = 0, m0 = 0, e0 = 0;
    dcache_get_stats(&h0, &m0, &e0);

    s_proc_lookup_calls = 0;
    vfs_node_t *p1 = vfs_lookup("/proc/meminfo");
    assert_not_null(p1);
    vfs_node_t *p2 = vfs_lookup("/proc/meminfo");
    assert_not_null(p2);
    /* procfs has VFS_FS_NO_DCACHE, so host_proc_lookup must be called every time */
    assert_eq(2, s_proc_lookup_calls);
    assert_true(p1 != p2);
    vfs_node_put(p2);
    vfs_node_put(p1);

    /* devfs also has VFS_FS_NO_DCACHE */
    vfs_node_t *d1 = vfs_lookup("/dev/null");
    vfs_node_t *d2 = vfs_lookup("/dev/null");
    assert_not_null(d1);
    assert_not_null(d2);
    assert_true(d1 != d2);
    vfs_node_put(d2);
    vfs_node_put(d1);

    uint64_t h1 = 0, m1 = 0, e1 = 0;
    dcache_get_stats(&h1, &m1, &e1);
    assert_eq(h0, h1);
    assert_eq(m0, m1);

    /* Test single-node VFS_NODE_NO_DCACHE flag on tmpfs */
    vfs_node_t *dir = vfs_lookup("/");
    assert_not_null(dir);
    dir->node_flags |= VFS_NODE_NO_DCACHE;

    uint64_t gen = 0;
    vfs_node_t *hit = dcache_lookup_begin(dir, "nodcache_entry", &gen);
    assert_null(hit);
    assert_eq(0, gen); // must return 0 token when bypassed

    vfs_node_t *fake_child = (vfs_node_t *)calloc(1, sizeof(vfs_node_t));
    assert_not_null(fake_child);
    fake_child->mount = dir->mount;
    fake_child->parent = dir;
    fake_child->refcount = 1;

    dcache_insert_validated(dir, "nodcache_entry", fake_child, 1);

    hit = dcache_lookup_begin(dir, "nodcache_entry", &gen);
    assert_null(hit);

    uint64_t h2 = 0, m2 = 0, e2 = 0;
    dcache_get_stats(&h2, &m2, &e2);
    assert_eq(h0, h2); // hits did not increase!

    dir->node_flags &= ~VFS_NODE_NO_DCACHE;
    vfs_node_put(dir);
    free(fake_child);
}

static void test_dcache_stale_parent_pointer_self_healing(void) {
    vfs_init();
    assert_eq(0, vfs_mount_fs("tmpfs", "/", NULL, NULL));

    vfs_node_t *parent1 = vfs_lookup("/");
    assert_not_null(parent1);

    vfs_node_t *child1 = (vfs_node_t *)calloc(1, sizeof(vfs_node_t));
    assert_not_null(child1);
    child1->name = strdup("child");
    child1->mount = parent1->mount;
    child1->parent = vfs_node_get(parent1);
    child1->refcount = 1;

    uint64_t gen1 = 0;
    vfs_node_t *miss = dcache_lookup_begin(parent1, "child", &gen1);
    assert_null(miss);
    assert_true(gen1 > 0);

    dcache_insert_validated(parent1, "child", child1, gen1);

    /* Lookup with parent1 hits */
    uint64_t gen_hit = 0;
    vfs_node_t *hit1 = dcache_lookup_begin(parent1, "child", &gen_hit);
    assert_not_null(hit1);
    assert_eq(child1, hit1);
    vfs_node_put(hit1);

    /* Now create parent2 with same (mount, ino) simulating parent rebuild */
    vfs_node_t *parent2 = (vfs_node_t *)calloc(1, sizeof(vfs_node_t));
    assert_not_null(parent2);
    parent2->name = strdup("/");
    parent2->mount = parent1->mount;
    parent2->ino = parent1->ino;
    parent2->type = VFS_DIR;
    parent2->refcount = 1;

    /* Lookup on parent2 sees entry->node->parent != parent2!
     * It must self-heal: detach old entry, put child1, and return NULL miss! */
    uint64_t gen2 = 0;
    vfs_node_t *hit2 = dcache_lookup_begin(parent2, "child", &gen2);
    assert_null(hit2);
    assert_true(gen2 > 0);

    /* Now insert child2 bound to parent2 */
    vfs_node_t *child2 = (vfs_node_t *)calloc(1, sizeof(vfs_node_t));
    assert_not_null(child2);
    child2->name = strdup("child");
    child2->mount = parent2->mount;
    child2->parent = vfs_node_get(parent2);
    child2->refcount = 1;

    dcache_insert_validated(parent2, "child", child2, gen2);

    /* Subsequent lookup with parent2 now hits child2! */
    uint64_t gen3 = 0;
    vfs_node_t *hit3 = dcache_lookup_begin(parent2, "child", &gen3);
    assert_not_null(hit3);
    assert_eq(child2, hit3);
    vfs_node_put(hit3);

    dcache_invalidate(parent2, "child");
    vfs_node_put(parent1);
    vfs_node_put(parent2);
    vfs_node_put(child1);
    vfs_node_put(child2);
}

static void test_dcache_mut_gen_overflow_wrap_and_invalidation(void) {
    vfs_init();
    assert_eq(0, vfs_mount_fs("tmpfs", "/", NULL, NULL));

    vfs_node_t *root = vfs_lookup("/");
    assert_not_null(root);

    /* Insert an entry at initial generation */
    vfs_node_t *c1 = (vfs_node_t *)calloc(1, sizeof(vfs_node_t));
    assert_not_null(c1);
    c1->name = strdup("c1");
    c1->mount = root->mount;
    c1->parent = vfs_node_get(root);
    c1->refcount = 1;

    uint64_t gen_init = 0;
    assert_null(dcache_lookup_begin(root, "c1", &gen_init));
    assert_true(gen_init > 0);
    dcache_insert_validated(root, "c1", c1, gen_init);

    /* Verify c1 is cached */
    vfs_node_t *h1 = dcache_lookup_begin(root, "c1", NULL);
    assert_not_null(h1);
    vfs_node_put(h1);

    /* Start in-flight lookup for c2 to get token before overflow */
    uint64_t inflight_token = 0;
    assert_null(dcache_lookup_begin(root, "c2", &inflight_token));
    assert_true(inflight_token > 0);

    /* In-flight node for c2 */
    vfs_node_t *c2 = (vfs_node_t *)calloc(1, sizeof(vfs_node_t));
    assert_not_null(c2);
    c2->name = strdup("c2");
    c2->mount = root->mount;
    c2->parent = vfs_node_get(root);
    c2->refcount = 1;

    /* Simulate generation overflow right at UINT64_MAX */
    dcache_test_set_gen(UINT64_MAX);

    /* Trigger mutation which overflows mut_gen:
     * ++mut_gen wraps to 0 -> epoch bumps -> mut_gen becomes 1 -> cache is flushed! */
    dcache_mutation_begin();
    dcache_mutation_end_invalidate(NULL, NULL);

    /* 1) Verify cache was flushed: c1 is no longer in dcache */
    vfs_node_t *v1 = dcache_lookup_begin(root, "c1", NULL);
    assert_null(v1);

    /* 2) Verify inflight token issued before overflow CANNOT insert c2 */
    dcache_insert_validated(root, "c2", c2, inflight_token);
    vfs_node_t *h2 = dcache_lookup_begin(root, "c2", NULL);
    assert_null(h2); // rejected!

    vfs_node_put(root);
    vfs_node_put(c1);
    vfs_node_put(c2);
}



/* ══ Section: devfs_cap (test_devfs_capacity.c, 6 cases) ══ */
static void test_devfs_capacity_40_devices_and_id_stability(void) {
    vfs_init();
    devfs_init();

    // Register first 10 devices
    for (int i = 0; i < 10; i++) {
        char name[DEVFS_NAME_MAX];
        snprintf(name, sizeof(name), "cap_dev_%02d", i);
        int rc = devfs_register_chrdev(name, (void *)(uintptr_t)(100 + i), &s_test_cap_ops);
        assert_eq(0, rc);
    }

    // Lookup and open cap_dev_05
    vfs_node_t *node5 = vfs_lookup("/dev/cap_dev_05");
    assert_not_null(node5);

    file_t *file5 = NULL;
    assert_eq(0, devfs_open_node(node5, "/dev/cap_dev_05", O_RDONLY, &file5));
    assert_not_null(file5);

    uint64_t val = 0;
    assert_eq((int)sizeof(val), node5->f_ops->read(node5, 0, sizeof(val), &val));
    assert_eq(105, val);

    // Register 30 more devices (total 40 test devices + 5 builtins = 45 devices).
    // On legacy DEVFS_MAX_DEVICES=32, device 27 (the 33rd) fails here!
    for (int i = 10; i < 40; i++) {
        char name[DEVFS_NAME_MAX];
        snprintf(name, sizeof(name), "cap_dev_%02d", i);
        int rc = devfs_register_chrdev(name, (void *)(uintptr_t)(100 + i), &s_test_cap_ops);
        assert_eq(0, rc);
    }

    // Previously opened node and file must still point to cap_dev_05 and return 105
    val = 0;
    assert_eq((int)sizeof(val), node5->f_ops->read(node5, 0, sizeof(val), &val));
    assert_eq(105, val);

    val = 0;
    assert_eq((int)sizeof(val), file5->node->f_ops->read(file5->node, 0, sizeof(val), &val));
    assert_eq(105, val);

    // Verify the 40th device (cap_dev_39) is readable and returns 139
    vfs_node_t *node39 = vfs_lookup("/dev/cap_dev_39");
    assert_not_null(node39);
    if (node39) {
        val = 0;
        assert_eq((int)sizeof(val), node39->f_ops->read(node39, 0, sizeof(val), &val));
        assert_eq(139, val);
        vfs_node_put(node39);
    }
    file_free(file5);
    vfs_node_put(node5);
}

static void test_devfs_lookup_future_and_open(void) {
    vfs_init();
    devfs_init();

    // 1. Lookup a device name that has not been registered yet
    vfs_node_t *future_node = NULL;
    int rc = vfs_lookup_at(AT_FDCWD, "/dev/future_sensor", LOOKUP_FOLLOW, &future_node);
    assert_eq(-ENOENT, rc);
    assert_null(future_node);

    // 2. Register it at runtime
    assert_eq(0, devfs_register_chrdev("future_sensor", (void *)0x5555, &s_test_cap_ops));

    // 3. Subsequent lookup must succeed
    future_node = vfs_lookup("/dev/future_sensor");
    assert_not_null(future_node);

    // 4. Open it
    file_t *future_file = NULL;
    assert_eq(0, devfs_open_node(future_node, "/dev/future_sensor", O_RDWR, &future_file));
    assert_not_null(future_file);

    uint64_t val = 0;
    assert_eq((int)sizeof(val), future_node->f_ops->read(future_node, 0, sizeof(val), &val));
    assert_eq(0x5555, val);

    file_free(future_file);
    vfs_node_put(future_node);
}

static void test_devfs_readdir_matches_lookup_ino_rdev(void) {
    vfs_init();
    devfs_init();

    // Register 10 test devices
    for (int i = 0; i < 10; i++) {
        char name[DEVFS_NAME_MAX];
        snprintf(name, sizeof(name), "enum_dev_%02d", i);
        assert_eq(0, devfs_register_chrdev(name, (void *)(uintptr_t)(200 + i), &s_test_cap_ops));
    }

    vfs_node_t *dev_dir = vfs_lookup("/dev");
    assert_not_null(dev_dir);

    char name_buf[VFS_NAME_MAX];
    vfs_dirent_t entry;
    uint64_t idx = 0;
    int count = 0;
    while (1) {
        memset(&entry, 0, sizeof(entry));
        entry.name = name_buf;
        assert_eq(0, dev_dir->f_ops->readdir(dev_dir, idx++, &entry));
        if (entry.name[0] == '\0') break;

        count++;
        assert_true(entry.ino != 0);

        char path[64];
        snprintf(path, sizeof(path), "/dev/%s", entry.name);
        vfs_node_t *child = vfs_lookup(path);
        assert_not_null(child);

        // ino matches readdir; rdev matches ino for device leaves (dirs have rdev=0)
        assert_eq(entry.ino, child->ino);
        if (child->type != VFS_DIR) {
            assert_eq(entry.ino, child->rdev);
        }

        vfs_node_put(child);
    }

    assert_true(count >= 15); // 5 builtins + 10 enum_dev
    vfs_node_put(dev_dir);
}

static void test_devfs_lookup_oom_retry(void) {
    vfs_init();
    devfs_init();

    assert_eq(0, devfs_register_chrdev("oom_test_dev", (void *)0x8888, &s_test_cap_ops));

    // Inject allocation failure during lookup
    s_inject_kmalloc_fail = true;
    vfs_node_t *node = NULL;
    int rc = vfs_lookup_at(AT_FDCWD, "/dev/oom_test_dev", LOOKUP_FOLLOW, &node);
    assert_eq(-ENOMEM, rc);
    assert_null(node);

    // Restore allocator and retry lookup: registration was not corrupted/unregistered
    s_inject_kmalloc_fail = false;
    node = vfs_lookup("/dev/oom_test_dev");
    assert_not_null(node);

    uint64_t val = 0;
    assert_eq((int)sizeof(val), node->f_ops->read(node, 0, sizeof(val), &val));
    assert_eq(0x8888, val);

    vfs_node_put(node);
}

static void test_devfs_remount_and_busy_rules(void) {
    vfs_init();
    devfs_init();

    assert_eq(0, devfs_register_chrdev("remount_dev", (void *)0x7777, &s_test_cap_ops));

    vfs_node_t *held_node = vfs_lookup("/dev/remount_dev");
    assert_not_null(held_node);

    // VFS mount busy check: active_nodes list on the mount has held_node registered
    assert_not_null(held_node->mount);
    assert_not_null(held_node->mount->active_nodes);

    // Releasing held_node unregisters it from active_nodes when refcount drops to 0
    vfs_node_put(held_node);

    // Reinitializing VFS mount table and remounting devfs:
    vfs_init();
    devfs_init();

    // Global device records must still exist and be discoverable on remounted devfs
    vfs_node_t *new_node = vfs_lookup("/dev/remount_dev");
    assert_not_null(new_node);
    if (new_node) {
        uint64_t val = 0;
        assert_eq((int)sizeof(val), new_node->f_ops->read(new_node, 0, sizeof(val), &val));
        assert_eq(0x7777, val);
        vfs_node_put(new_node);
    }
}

static void test_devfs_name_validation(void) {
    vfs_init();
    devfs_init();

    // Empty or NULL name
    assert_eq(-EINVAL, devfs_register_chrdev(NULL, NULL, &s_test_cap_ops));
    assert_eq(-EINVAL, devfs_register_chrdev("", NULL, &s_test_cap_ops));

    // A '/' now separates path components: the name is registered as
    // the multi-component path "sub/dev" and "sub" becomes a directory.
    assert_eq(0, devfs_register_chrdev("sub/dev", NULL, &s_test_cap_ops));
    vfs_node_t *sub_dir = vfs_lookup("/dev/sub");
    assert_not_null(sub_dir);
    assert_eq(VFS_DIR, sub_dir->type);
    vfs_node_put(sub_dir);

    // Absolute paths, trailing separators and empty components stay
    // invalid.
    assert_eq(-EINVAL, devfs_register_chrdev("/leading", NULL, &s_test_cap_ops));
    assert_eq(-EINVAL, devfs_register_chrdev("trailing/", NULL, &s_test_cap_ops));
    assert_eq(-EINVAL, devfs_register_chrdev("a//b", NULL, &s_test_cap_ops));

    // Name length >= DEVFS_NAME_MAX (32 characters)
    assert_eq(-EINVAL, devfs_register_chrdev("01234567890123456789012345678901", NULL, &s_test_cap_ops));

    // Valid registration
    assert_eq(0, devfs_register_chrdev("valid_name", NULL, &s_test_cap_ops));

    // Duplicate name rejected with -EEXIST
    assert_eq(-EEXIST, devfs_register_chrdev("valid_name", NULL, &s_test_cap_ops));
}



/* ══ Section: devfs_hier (test_devfs_hierarchy.c, 13 cases) ══ */
static void test_devfs_hierarchy_register_and_lookup(void) {
    vfs_init();
    devfs_init();

    assert_eq(0, devfs_register_path("pci/0000:00:1f.2/vendor",
                                     (void *)(uintptr_t)0x1111, &s_hier_ops));

    vfs_node_t *d1 = vfs_lookup("/dev/pci");
    assert_not_null(d1);
    assert_eq(VFS_DIR, d1->type);

    vfs_node_t *d2 = vfs_lookup("/dev/pci/0000:00:1f.2");
    assert_not_null(d2);
    assert_eq(VFS_DIR, d2->type);

    vfs_node_t *leaf = vfs_lookup("/dev/pci/0000:00:1f.2/vendor");
    assert_not_null(leaf);
    assert_eq(VFS_CHRDEV, leaf->type);
    assert_true(leaf->ino != 0);
    assert_eq(leaf->ino, leaf->rdev);

    vfs_node_put(leaf);
    vfs_node_put(d2);
    vfs_node_put(d1);
}

static void test_devfs_hierarchy_readdir_per_level(void) {
    vfs_init();
    devfs_init();

    assert_eq(0, devfs_register_path("tree2/0000:00:1f.2/vendor",
                                     (void *)(uintptr_t)0x2222, &s_hier_ops));

    vfs_node_t *root = vfs_lookup("/dev");
    assert_not_null(root);
    assert_true(readdir_has(root, "tree2", VFS_DIR));

    vfs_node_t *d1 = vfs_lookup("/dev/tree2");
    assert_not_null(d1);
    assert_true(readdir_has(d1, "0000:00:1f.2", VFS_DIR));

    vfs_node_t *d2 = vfs_lookup("/dev/tree2/0000:00:1f.2");
    assert_not_null(d2);
    assert_true(readdir_has(d2, "vendor", VFS_CHRDEV));

    vfs_node_put(d2);
    vfs_node_put(d1);
    vfs_node_put(root);
}

static void test_devfs_hierarchy_read_data(void) {
    vfs_init();
    devfs_init();

    assert_eq(0, devfs_register_path("tree3/0000:00:1f.2/vendor",
                                     (void *)(uintptr_t)0x3333, &s_hier_ops));

    vfs_node_t *leaf = vfs_lookup("/dev/tree3/0000:00:1f.2/vendor");
    assert_not_null(leaf);
    if (leaf) {
        uint64_t val = 0;
        assert_eq((int)sizeof(val), leaf->f_ops->read(leaf, 0, sizeof(val), &val));
        assert_eq(0x3333, val);
        vfs_node_put(leaf);
    }
}

static void test_devfs_hierarchy_legacy_single_segment(void) {
    vfs_init();
    devfs_init();

    assert_eq(0, devfs_register_chrdev("plain_dev", (void *)(uintptr_t)0x4444,
                                       &s_hier_ops));

    vfs_node_t *node = vfs_lookup("/dev/plain_dev");
    assert_not_null(node);
    if (node) {
        assert_eq(VFS_CHRDEV, node->type);
        uint64_t val = 0;
        assert_eq((int)sizeof(val), node->f_ops->read(node, 0, sizeof(val), &val));
        assert_eq(0x4444, val);
        vfs_node_put(node);
    }
}

static void test_devfs_hierarchy_conflicts(void) {
    vfs_init();
    devfs_init();

    assert_eq(0, devfs_register_path("tree4/0000:00:1f.2/vendor",
                                     (void *)(uintptr_t)0x5555, &s_hier_ops));

    // Exact duplicate path
    assert_eq(-EEXIST, devfs_register_path("tree4/0000:00:1f.2/vendor",
                                           (void *)(uintptr_t)0x6666, &s_hier_ops));

    // "null" is a built-in character device, not a directory
    assert_eq(-ENOTDIR, devfs_register_path("null/foo",
                                             (void *)(uintptr_t)0x7777, &s_hier_ops));

    // "tree4" is now a directory — the name is taken
    assert_eq(-EEXIST, devfs_register_path("tree4",
                                           (void *)(uintptr_t)0x8888, &s_hier_ops));
}

static void test_devfs_hierarchy_invalid_paths(void) {
    vfs_init();
    devfs_init();

    assert_eq(-EINVAL, devfs_register_path(NULL, NULL, &s_hier_ops));
    assert_eq(-EINVAL, devfs_register_path("", NULL, &s_hier_ops));
    assert_eq(-EINVAL, devfs_register_path("/leading", NULL, &s_hier_ops));
    assert_eq(-EINVAL, devfs_register_path("trailing/", NULL, &s_hier_ops));
    assert_eq(-EINVAL, devfs_register_path("a//b", NULL, &s_hier_ops));
    assert_eq(-EINVAL, devfs_register_path("./x", NULL, &s_hier_ops));
    assert_eq(-EINVAL, devfs_register_path("../x", NULL, &s_hier_ops));
    assert_eq(-EINVAL, devfs_register_path("a/./b", NULL, &s_hier_ops));
    assert_eq(-EINVAL, devfs_register_path("01234567890123456789012345678901",
                                           NULL, &s_hier_ops));
}

static void test_devfs_hierarchy_deep_and_long_paths(void) {
    vfs_init();
    devfs_init();

    // 16 components is the maximum depth
    char deep[DEVFS_MAX_DEPTH * 16];
    int n = 0;
    for (int i = 0; i < DEVFS_MAX_DEPTH; i++)
        n += snprintf(deep + n, sizeof(deep) - n, "%sd%d", i ? "/" : "", i);
    assert_eq(0, devfs_register_path(deep, (void *)(uintptr_t)0x9999, &s_hier_ops));

    // 17 components exceeds DEVFS_MAX_DEPTH
    char too_deep[DEVFS_MAX_DEPTH * 16];
    n = 0;
    for (int i = 0; i < DEVFS_MAX_DEPTH + 1; i++)
        n += snprintf(too_deep + n, sizeof(too_deep) - n, "%sd%d", i ? "/" : "", i);
    assert_eq(-EINVAL, devfs_register_path(too_deep, NULL, &s_hier_ops));

    // A path whose absolute form would not fit in VFS_NAME_MAX
    char toolong[VFS_NAME_MAX * 2];
    memset(toolong, 'x', sizeof(toolong));
    toolong[0] = 'l';
    toolong[sizeof(toolong) - 1] = '\0';
    assert_eq(-ENAMETOOLONG, devfs_register_path(toolong, NULL, &s_hier_ops));
}

static void test_devfs_hierarchy_vfs_walk_through_mount(void) {
    vfs_init();
    devfs_init();

    // The /dev mount root must carry the devfs root record so that
    // the first lookup() below resolves against the tree.
    assert_eq(0, devfs_register_path("usb/xhci/1-1/vendor",
                                     (void *)(uintptr_t)0xAAAA, &s_hier_ops));

    // Walk all three levels through the VFS path resolver.
    vfs_node_t *leaf = vfs_lookup("/dev/usb/xhci/1-1/vendor");
    assert_not_null(leaf);
    if (leaf) {
        assert_eq(VFS_CHRDEV, leaf->type);
        uint64_t val = 0;
        assert_eq((int)sizeof(val), leaf->f_ops->read(leaf, 0, sizeof(val), &val));
        assert_eq(0xAAAA, val);
        vfs_node_put(leaf);
    }

    // The intermediate directory must be reachable as a directory too.
    vfs_node_t *mid = vfs_lookup("/dev/usb/xhci");
    assert_not_null(mid);
    assert_eq(VFS_DIR, mid->type);
    vfs_node_put(mid);

    // A path that continues past a device must fail.
    vfs_node_t *bad = vfs_lookup("/dev/usb/xhci/1-1/vendor/extra");
    assert_null(bad);
}

static void test_devfs_hierarchy_remount(void) {
    vfs_init();
    devfs_init();

    assert_eq(0, devfs_register_path("tree5/0000:00:1f.2/vendor",
                                     (void *)(uintptr_t)0xCCCC, &s_hier_ops));

    // Reinitialise VFS + devfs: this remounts devfs at /dev.
    vfs_init();
    devfs_init();

    // The global device records survive the remount (ARCH-10 §7.3), so
    // the whole hierarchy must still be reachable and enumerable.
    vfs_node_t *leaf = vfs_lookup("/dev/tree5/0000:00:1f.2/vendor");
    assert_not_null(leaf);
    if (leaf) {
        uint64_t val = 0;
        assert_eq((int)sizeof(val), leaf->f_ops->read(leaf, 0, sizeof(val), &val));
        assert_eq(0xCCCC, val);
        vfs_node_put(leaf);
    }

    vfs_node_t *d1 = vfs_lookup("/dev/tree5");
    assert_not_null(d1);
    if (d1) {
        assert_true(readdir_has(d1, "0000:00:1f.2", VFS_DIR));
        vfs_node_put(d1);
    }
}

static void test_devfs_hierarchy_lookup_node_multi_segment(void) {
    vfs_init();
    devfs_init();

    assert_eq(0, devfs_register_path("pts/0",
                                     (void *)(uintptr_t)0xBBBB, &s_hier_ops));

    // Single component still resolves.
    vfs_node_t *plain = NULL;
    assert_eq(0, devfs_lookup_node("pts", &plain));
    assert_not_null(plain);
    if (plain) {
        assert_eq(VFS_DIR, plain->type);
        vfs_node_put(plain);
    }

    // Multi component resolves to the device.
    vfs_node_t *dev = NULL;
    assert_eq(0, devfs_lookup_node("pts/0", &dev));
    assert_not_null(dev);
    if (dev) {
        assert_eq(VFS_CHRDEV, dev->type);
        uint64_t val = 0;
        assert_eq((int)sizeof(val), dev->f_ops->read(dev, 0, sizeof(val), &val));
        assert_eq(0xBBBB, val);
        vfs_node_put(dev);
    }

    // Unknown component → -ENOENT
    vfs_node_t *missing = NULL;
    assert_eq(-ENOENT, devfs_lookup_node("pts/9", &missing));
    assert_null(missing);
}

/* ── Deferred devfs publisher registry tests (ABS-S10) ─────── */
static int s_pub_order[8];
static int s_pub_order_len = 0;
static int s_pub_a_calls = 0;
static int s_pub_b_calls = 0;
static int s_pub_c_calls = 0;
static int s_pub_fail_calls = 0;
static int s_pub_late_calls = 0;

static void pub_test_reset_counters(void) {
    memset(s_pub_order, 0, sizeof(s_pub_order));
    s_pub_order_len = 0;
    s_pub_a_calls = 0;
    s_pub_b_calls = 0;
    s_pub_c_calls = 0;
    s_pub_fail_calls = 0;
    s_pub_late_calls = 0;
}

static int pub_fn_a(void) {
    s_pub_a_calls++;
    if (s_pub_order_len < 8) s_pub_order[s_pub_order_len++] = 1;
    return devfs_register_path("pub_test/a", (void *)(uintptr_t)0x1111, &s_hier_ops);
}

static int pub_fn_b(void) {
    s_pub_b_calls++;
    if (s_pub_order_len < 8) s_pub_order[s_pub_order_len++] = 2;
    return devfs_register_path("pub_test/b", (void *)(uintptr_t)0x2222, &s_hier_ops);
}

static int pub_fn_c(void) {
    s_pub_c_calls++;
    if (s_pub_order_len < 8) s_pub_order[s_pub_order_len++] = 3;
    return 0;
}

static int pub_fn_fail(void) {
    s_pub_fail_calls++;
    if (s_pub_order_len < 8) s_pub_order[s_pub_order_len++] = -1;
    return -EIO;
}

static int pub_fn_late(void) {
    s_pub_late_calls++;
    return devfs_register_path("pub_test/late", (void *)(uintptr_t)0x3333, &s_hier_ops);
}

static int pub_fn_noop(void) { return 0; }

static void test_devfs_publisher_deferred_and_idempotent(void) {
    vfs_init();
    devfs_publishers_reset_for_test();
    pub_test_reset_counters();

    assert_false(devfs_publishers_ready());
    assert_eq(0, devfs_register_publisher("pub-a", pub_fn_a));
    assert_eq(0, devfs_register_publisher("pub-b", pub_fn_b));
    /* Before devfs_publish_deferred(), neither callback has run. */
    assert_eq(0, s_pub_a_calls);
    assert_eq(0, s_pub_b_calls);

    /* Bring /dev online and flush deferred publishers. */
    assert_eq(0, devfs_init());
    assert_eq(2, devfs_publish_deferred());
    assert_true(devfs_publishers_ready());
    assert_eq(1, s_pub_a_calls);
    assert_eq(1, s_pub_b_calls);
    assert_eq(2, s_pub_order_len);
    assert_eq(1, s_pub_order[0]);
    assert_eq(2, s_pub_order[1]);

    /* Nodes published by deferred callbacks are reachable through devfs. */
    vfs_node_t *na = NULL;
    assert_eq(0, devfs_lookup_node("pub_test/a", &na));
    assert_not_null(na);
    if (na) vfs_node_put(na);

    vfs_node_t *nb = NULL;
    assert_eq(0, devfs_lookup_node("pub_test/b", &nb));
    assert_not_null(nb);
    if (nb) vfs_node_put(nb);

    /* Second flush is idempotent. */
    assert_eq(0, devfs_publish_deferred());
    assert_eq(1, s_pub_a_calls);
    assert_eq(1, s_pub_b_calls);
}

static void test_devfs_publisher_immediate_after_ready(void) {
    vfs_init();
    devfs_publishers_reset_for_test();
    pub_test_reset_counters();

    assert_eq(0, devfs_init());
    assert_eq(0, devfs_publish_deferred());
    assert_true(devfs_publishers_ready());

    /* Registering after ready executes immediately. */
    assert_eq(0, devfs_register_publisher("pub-late", pub_fn_late));
    assert_eq(1, s_pub_late_calls);

    vfs_node_t *nl = NULL;
    assert_eq(0, devfs_lookup_node("pub_test/late", &nl));
    assert_not_null(nl);
    if (nl) vfs_node_put(nl);

    /* Duplicate registration after ready is a no-op. */
    assert_eq(0, devfs_register_publisher("pub-late", pub_fn_late));
    assert_eq(1, s_pub_late_calls);
}

static void test_devfs_publisher_validation_dedup_and_error_isolation(void) {
    devfs_publishers_reset_for_test();
    pub_test_reset_counters();

    /* Invalid inputs */
    assert_eq(-EINVAL, devfs_register_publisher(NULL, pub_fn_c));
    assert_eq(-EINVAL, devfs_register_publisher("", pub_fn_c));
    assert_eq(-EINVAL, devfs_register_publisher("no-fn", NULL));

    /* Dedup by name and by function pointer before flush */
    assert_eq(0, devfs_register_publisher("fail-first", pub_fn_fail));
    assert_eq(0, devfs_register_publisher("pub-c", pub_fn_c));
    assert_eq(0, devfs_register_publisher("pub-c", pub_fn_c));
    assert_eq(0, devfs_register_publisher("pub-c-alias", pub_fn_c));

    /* Failing publisher does not block subsequent publishers, and returns first errno */
    assert_eq(-EIO, devfs_publish_deferred());
    assert_eq(1, s_pub_fail_calls);
    assert_eq(1, s_pub_c_calls);

    /* Capacity limit enforcement */
    devfs_publishers_reset_for_test();
    static char names[DEVFS_MAX_PUBLISHERS + 1][16];
    for (int i = 0; i < DEVFS_MAX_PUBLISHERS; i++) {
        snprintf(names[i], sizeof(names[i]), "cap-%d", i);
        /* Use distinct names + dummy fn? Note fn dedup triggers if same fn,
         * so test same-fn dedup succeeds without consuming extra slots. */
        assert_eq(0, devfs_register_publisher(names[i], pub_fn_noop));
    }
    /* All 32 registrations deduplicated onto 1 slot because fn == pub_fn_noop. */
    assert_eq(1, devfs_publish_deferred());
}




static int s_unreg_release_count = 0;
static void *s_unreg_last_released = NULL;

static void unreg_test_release_node(void *dev) {
    s_unreg_release_count++;
    s_unreg_last_released = dev;
}

static int unreg_test_read(vfs_node_t *node, uint64_t off, uint64_t size, void *buf) {
    (void)off;
    void *priv = devfs_get_private(node);
    if (!priv)
        return -ENODEV;
    if (size < sizeof(uint64_t))
        return -EINVAL;
    uint64_t v = (uintptr_t)priv;
    memcpy(buf, &v, sizeof(v));
    return (int)sizeof(v);
}

static int unreg_test_write(vfs_node_t *node, uint64_t off, uint64_t size, void *buf) {
    (void)node; (void)off; (void)buf;
    return (int)size;
}

static int unreg_test_ioctl(vfs_node_t *node, int cmd, void *arg) {
    (void)node; (void)cmd; (void)arg;
    return 0;
}

static const struct devfs_ops s_unreg_ops = {
    .read = unreg_test_read,
    .write = unreg_test_write,
    .ioctl = unreg_test_ioctl,
    .release_node = unreg_test_release_node,
};

static int unreg_inflight_read(vfs_node_t *node, uint64_t off, uint64_t size, void *buf) {
    (void)off;
    void *priv = devfs_get_private(node);
    if (!priv)
        return -ENODEV;
    /* Unregister this very path while read is in flight. */
    assert_eq(0, devfs_unregister_path("usb_hp/1-9/inflight"));
    /* Release callback must NOT have fired yet while our read holds a ref. */
    assert_eq(0, s_unreg_release_count);
    if (size >= sizeof(uint64_t)) {
        uint64_t v = (uintptr_t)priv;
        memcpy(buf, &v, sizeof(v));
        return (int)sizeof(v);
    }
    return 0;
}

static const struct devfs_ops s_unreg_inflight_ops = {
    .read = unreg_inflight_read,
    .release_node = unreg_test_release_node,
};

static void test_devfs_unregister_path_and_parent_pruning(void) {
    vfs_init();
    devfs_init();
    s_unreg_release_count = 0;
    s_unreg_last_released = NULL;

    assert_eq(0, devfs_register_path("usb_hp/1-2/vendor",
                                     (void *)(uintptr_t)0xAA11, &s_unreg_ops));
    assert_eq(0, devfs_register_path("usb_hp/1-2/product",
                                     (void *)(uintptr_t)0xBB22, &s_unreg_ops));

    vfs_node_t *open_vendor = vfs_lookup("/dev/usb_hp/1-2/vendor");
    assert_not_null(open_vendor);
    uint64_t val = 0;
    assert_eq((int)sizeof(val), open_vendor->f_ops->read(open_vendor, 0, sizeof(val), &val));
    assert_eq(0xAA11, val);

    /* Unregister while handle is still open. */
    assert_eq(0, devfs_unregister_path("usb_hp/1-2/vendor"));
    /* Note: devfs_unregister_path removes the tree's reference. Because
     * devfs_vfs_node doesn't pin a ref on devfs_node_t across open handles
     * (only during in-flight ops), release_node fires once no in-flight ops remain. */
    assert_eq(1, s_unreg_release_count);
    assert_true(s_unreg_last_released == (void *)(uintptr_t)0xAA11);
    assert_null(vfs_lookup("/dev/usb_hp/1-2/vendor"));

    /* Subsequent ops on the stale handle fail cleanly with -ENODEV. */
    assert_eq(-ENODEV, open_vendor->f_ops->read(open_vendor, 0, sizeof(val), &val));
    assert_eq(-ENODEV, open_vendor->f_ops->write(open_vendor, 0, sizeof(val), &val));
    assert_eq(-ENODEV, devfs_ioctl_node(open_vendor, 0, NULL));
    assert_null(devfs_get_private(open_vendor));
    vfs_node_put(open_vendor);

    /* Unregistering the remaining sibling fires release_node and prunes empty parents. */
    assert_eq(0, devfs_unregister_path("usb_hp/1-2/product"));
    assert_eq(2, s_unreg_release_count);
    assert_true(s_unreg_last_released == (void *)(uintptr_t)0xBB22);
    assert_null(vfs_lookup("/dev/usb_hp/1-2"));
    assert_null(vfs_lookup("/dev/usb_hp"));

    /* Re-registering the same path after unregister + prune succeeds cleanly. */
    assert_eq(0, devfs_register_path("usb_hp/1-2/vendor",
                                     (void *)(uintptr_t)0xCC33, &s_unreg_ops));
    vfs_node_t *reborn = vfs_lookup("/dev/usb_hp/1-2/vendor");
    assert_not_null(reborn);
    val = 0;
    assert_eq((int)sizeof(val), reborn->f_ops->read(reborn, 0, sizeof(val), &val));
    assert_eq(0xCC33, val);
    vfs_node_put(reborn);
    assert_eq(0, devfs_unregister_path("usb_hp/1-2/vendor"));
    assert_eq(3, s_unreg_release_count);
}

static void test_devfs_unregister_during_inflight_read(void) {
    vfs_init();
    devfs_init();
    s_unreg_release_count = 0;
    s_unreg_last_released = NULL;

    assert_eq(0, devfs_register_path("usb_hp/1-9/inflight",
                                     (void *)(uintptr_t)0xDD44, &s_unreg_inflight_ops));
    vfs_node_t *node = vfs_lookup("/dev/usb_hp/1-9/inflight");
    assert_not_null(node);

    uint64_t val = 0;
    assert_eq((int)sizeof(val), node->f_ops->read(node, 0, sizeof(val), &val));
    assert_eq(0xDD44, val);
    /* release_node must have fired right after the in-flight read dropped its ref. */
    assert_eq(1, s_unreg_release_count);
    assert_true(s_unreg_last_released == (void *)(uintptr_t)0xDD44);
    assert_null(vfs_lookup("/dev/usb_hp/1-9/inflight"));

    /* Subsequent read on the stale handle returns -ENODEV. */
    assert_eq(-ENODEV, node->f_ops->read(node, 0, sizeof(val), &val));
    vfs_node_put(node);
}

HOST_CASE(HOSTTEST_SUITE_ID, fs_registry_test_fs_register_and_find, reset_suite_hooks, test_fs_register_and_find, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, fs_registry_test_fs_register_invalid_and_duplicate, reset_suite_hooks, test_fs_register_invalid_and_duplicate, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, fs_registry_test_fs_mount_validation_and_rollback, reset_suite_hooks, test_fs_mount_validation_and_rollback, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, fs_registry_test_fs_unregister_busy_and_in_progress, reset_suite_hooks, test_fs_unregister_busy_and_in_progress, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, fs_registry_test_builtin_filesystems_registered_on_init, reset_suite_hooks, test_builtin_filesystems_registered_on_init, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, iops_fops_test_lookup_300_entries_tmpfs, setup_iops_fops_case, test_lookup_300_entries_tmpfs, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, iops_fops_test_devfs_and_tmpfs_metadata_and_getattr, setup_iops_fops_case, test_devfs_and_tmpfs_metadata_and_getattr, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, iops_fops_test_write_and_truncate_stat_consistency, setup_iops_fops_case, test_write_and_truncate_stat_consistency, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, iops_fops_test_erofs_eopnotsupp_and_exdev, setup_iops_fops_case, test_erofs_eopnotsupp_and_exdev, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, iops_fops_test_tmpfs_orphan_lifecycle_and_evict, setup_iops_fops_case, test_tmpfs_orphan_lifecycle_and_evict, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, iops_fops_test_ext2_orphan_deferred_reclaim_and_sole_reclaimer, setup_iops_fops_case, test_ext2_orphan_deferred_reclaim_and_sole_reclaimer, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, iops_fops_test_fat32_shared_file_object_and_orphan_reclaim, setup_iops_fops_case, test_fat32_shared_file_object_and_orphan_reclaim, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, iops_fops_test_ext2_disk_inode_metadata_stat, setup_iops_fops_case, test_ext2_disk_inode_metadata_stat, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, iops_fops_test_fat32_rmdir_open_dir_deferred_reclaim, setup_iops_fops_case, test_fat32_rmdir_open_dir_deferred_reclaim, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, iops_fops_test_tmpfs_read_truncate_holes, setup_iops_fops_case, test_tmpfs_read_truncate_holes, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, iops_fops_test_rename_same_file_keeps_identity, setup_iops_fops_case, test_rename_same_file_keeps_identity, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, mount_tree_test_submount_downward_and_dotdot_upward_crossing, reset_suite_hooks, test_submount_downward_and_dotdot_upward_crossing, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, mount_tree_test_fresh_parent_lookup_and_case_insensitive_vfat_parent, reset_suite_hooks, test_fresh_parent_lookup_and_case_insensitive_vfat_parent, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, mount_tree_test_getdents_submount_injection_and_deduplication, reset_suite_hooks, test_getdents_submount_injection_and_deduplication, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, mount_tree_test_mount_protection_ebusy_and_mount_validation, reset_suite_hooks, test_mount_protection_ebusy_and_mount_validation, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, mount_tree_test_pre_root_pending_submounts_depth_order_and_rollback, reset_suite_hooks, test_pre_root_pending_submounts_depth_order_and_rollback, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, dcache_test_dcache_hit_miss_and_case_insensitive_vfat, reset_suite_hooks, test_dcache_hit_miss_and_case_insensitive_vfat, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, dcache_test_dcache_lru_256_capacity_eviction_and_submount_parent_rebuild, reset_suite_hooks, test_dcache_lru_256_capacity_eviction_and_submount_parent_rebuild, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, dcache_test_dcache_concurrent_lookup_unlink_generation_barrier, reset_suite_hooks, test_dcache_concurrent_lookup_unlink_generation_barrier, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, dcache_test_dcache_metadata_stat_consistency_across_write_and_truncate, reset_suite_hooks, test_dcache_metadata_stat_consistency_across_write_and_truncate, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, dcache_test_dcache_rename_directory_flushes_descendant_parent_chain, reset_suite_hooks, test_dcache_rename_directory_flushes_descendant_parent_chain, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, dcache_test_dcache_no_dcache_bypass_devfs_procfs_and_node_flag, reset_suite_hooks, test_dcache_no_dcache_bypass_devfs_procfs_and_node_flag, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, dcache_test_dcache_stale_parent_pointer_self_healing, reset_suite_hooks, test_dcache_stale_parent_pointer_self_healing, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, dcache_test_dcache_mut_gen_overflow_wrap_and_invalidation, reset_suite_hooks, test_dcache_mut_gen_overflow_wrap_and_invalidation, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, devfs_cap_test_devfs_capacity_40_devices_and_id_stability, reset_suite_hooks, test_devfs_capacity_40_devices_and_id_stability, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, devfs_cap_test_devfs_lookup_future_and_open, reset_suite_hooks, test_devfs_lookup_future_and_open, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, devfs_cap_test_devfs_readdir_matches_lookup_ino_rdev, reset_suite_hooks, test_devfs_readdir_matches_lookup_ino_rdev, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, devfs_cap_test_devfs_lookup_oom_retry, reset_suite_hooks, test_devfs_lookup_oom_retry, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, devfs_cap_test_devfs_remount_and_busy_rules, reset_suite_hooks, test_devfs_remount_and_busy_rules, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, devfs_cap_test_devfs_name_validation, reset_suite_hooks, test_devfs_name_validation, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, devfs_hier_test_devfs_hierarchy_register_and_lookup, reset_suite_hooks, test_devfs_hierarchy_register_and_lookup, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, devfs_hier_test_devfs_hierarchy_readdir_per_level, reset_suite_hooks, test_devfs_hierarchy_readdir_per_level, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, devfs_hier_test_devfs_hierarchy_read_data, reset_suite_hooks, test_devfs_hierarchy_read_data, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, devfs_hier_test_devfs_hierarchy_legacy_single_segment, reset_suite_hooks, test_devfs_hierarchy_legacy_single_segment, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, devfs_hier_test_devfs_hierarchy_conflicts, reset_suite_hooks, test_devfs_hierarchy_conflicts, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, devfs_hier_test_devfs_hierarchy_invalid_paths, reset_suite_hooks, test_devfs_hierarchy_invalid_paths, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, devfs_hier_test_devfs_hierarchy_deep_and_long_paths, reset_suite_hooks, test_devfs_hierarchy_deep_and_long_paths, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, devfs_hier_test_devfs_hierarchy_vfs_walk_through_mount, reset_suite_hooks, test_devfs_hierarchy_vfs_walk_through_mount, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, devfs_hier_test_devfs_hierarchy_remount, reset_suite_hooks, test_devfs_hierarchy_remount, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, devfs_hier_test_devfs_hierarchy_lookup_node_multi_segment, reset_suite_hooks, test_devfs_hierarchy_lookup_node_multi_segment, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, devfs_hier_test_devfs_publisher_deferred_and_idempotent, reset_suite_hooks, test_devfs_publisher_deferred_and_idempotent, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, devfs_hier_test_devfs_publisher_immediate_after_ready, reset_suite_hooks, test_devfs_publisher_immediate_after_ready, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, devfs_hier_test_devfs_publisher_validation_dedup_and_error_isolation, reset_suite_hooks, test_devfs_publisher_validation_dedup_and_error_isolation, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, devfs_hier_test_devfs_unregister_path_and_parent_pruning, reset_suite_hooks, test_devfs_unregister_path_and_parent_pruning, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, devfs_hier_test_devfs_unregister_during_inflight_read, reset_suite_hooks, test_devfs_unregister_during_inflight_read, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
