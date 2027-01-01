/* @os01-test
 * id: test_diskfmt
 * layer: host
 * subsystem: fs
 * timing: strict
 * tier: pr
 * link: diskfmt
 * scenarios: [fs.diskfmt.gpt_fat32_ext2]
 */
#define HOSTTEST_SUITE_ID diskfmt

#include "test_framework.h"
#include "diskfmt_host_io.h"

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <block/blockdev.h>
#include <fs/devfs.h>
#include <fs/ext2.h>
#include <fs/fat.h>
#include <fs/gpt.h>
#include <fs/vfs.h>

#include "diskfmt_io.h"
#include "ext2_fmt.h"
#include "fat32_fmt.h"
#include "gpt_fmt.h"


static task_t s_test_task = {
    .pid = 1,
    .addr_limit = 0x00007fffffffffffULL,
};
task_t *vfs_test_current = &s_test_task;

int g_log_level = 0;
void _log_write(int level, const char *fmt, ...) { (void)level; (void)fmt; }
void _log_err_impl(const char *fmt, ...) { (void)fmt; }
void _log_warn_impl(const char *fmt, ...) { (void)fmt; }

uint64_t alloc_4k_page(void) { return (uint64_t)(uintptr_t)calloc(1, 4096); }
void free_4k_page(uint64_t addr) { free((void *)(uintptr_t)addr); }

void get_random_bytes(void *b, size_t n) { if (b && n) memset(b, 0x5A, n); }
void random_add_entropy(const void *d, size_t n) { (void)d; (void)n; }
bool uaccess_addr_is_user(uint64_t a) { return a != 0; }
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

int bcache_init(void) { return 0; }
void bcache_reset_for_test(void) {}
int bcache_flush_device(block_device_t *dev) { (void)dev; return 0; }
void bcache_drop_device(block_device_t *dev) { (void)dev; }
int bcache_read_sectors(block_device_t *dev, uint64_t lba, uint32_t count, void *buf)
{
    return (dev && dev->ops && dev->ops->read) ? dev->ops->read(dev, lba, count, buf) : -EIO;
}
int bcache_write_sectors(block_device_t *dev, uint64_t lba, uint32_t count, const void *buf)
{
    return (dev && dev->ops && dev->ops->write) ? dev->ops->write(dev, lba, count, buf) : -EIO;
}

typedef struct file_disk {
    int      fd;
    uint64_t total_bytes;
    uint32_t rng_state;
    char     path[128];
} file_disk_t;

static int file_disk_create(file_disk_t *d, const char *tag, uint64_t size_bytes)
{
    memset(d, 0, sizeof(*d));
    d->total_bytes = size_bytes;
    d->rng_state = 0x13572468u;
    d->fd = host_img_create(tag, size_bytes, d->path, sizeof(d->path));
    return d->fd >= 0 ? 0 : -1;
}

static void file_disk_destroy(file_disk_t *d)
{
    host_img_destroy(d->fd, d->path);
    d->fd = -1;
    d->path[0] = '\0';
}

static int fd_io_read(void *ctx, uint64_t off, void *buf, size_t len)
{
    file_disk_t *d = (file_disk_t *)ctx;
    return host_img_pread(d->fd, off, buf, len);
}

static int fd_io_write(void *ctx, uint64_t off, const void *buf, size_t len)
{
    file_disk_t *d = (file_disk_t *)ctx;
    return host_img_pwrite(d->fd, off, buf, len);
}

static int fd_io_sync(void *ctx)
{
    file_disk_t *d = (file_disk_t *)ctx;
    return host_img_fsync(d->fd);
}

static int fd_io_random(void *ctx, void *buf, size_t len)
{
    file_disk_t *d = (file_disk_t *)ctx;
    uint8_t *p = (uint8_t *)buf;
    for (size_t i = 0; i < len; i++) {
        d->rng_state = d->rng_state * 1664525u + 1013904223u;
        p[i] = (uint8_t)(d->rng_state >> 24);
    }
    return 0;
}

static void file_disk_make_io(file_disk_t *d, diskfmt_io_t *io)
{
    io->ctx         = d;
    io->total_bytes = d->total_bytes;
    io->sector_size = 512u;
    io->read_at     = fd_io_read;
    io->write_at    = fd_io_write;
    io->sync        = fd_io_sync;
    io->get_random  = fd_io_random;
}

typedef struct part_slice_ctx {
    file_disk_t *disk;
    uint64_t     base_bytes;
    uint64_t     size_bytes;
} part_slice_ctx_t;

static int slice_read(void *ctx, uint64_t off, void *buf, size_t len)
{
    part_slice_ctx_t *s = (part_slice_ctx_t *)ctx;
    if (off + len > s->size_bytes) return -EINVAL;
    return fd_io_read(s->disk, s->base_bytes + off, buf, len);
}

static int slice_write(void *ctx, uint64_t off, const void *buf, size_t len)
{
    part_slice_ctx_t *s = (part_slice_ctx_t *)ctx;
    if (off + len > s->size_bytes) return -EINVAL;
    return fd_io_write(s->disk, s->base_bytes + off, buf, len);
}

static int slice_sync(void *ctx)
{
    part_slice_ctx_t *s = (part_slice_ctx_t *)ctx;
    return fd_io_sync(s->disk);
}

static int slice_random(void *ctx, void *buf, size_t len)
{
    part_slice_ctx_t *s = (part_slice_ctx_t *)ctx;
    return fd_io_random(s->disk, buf, len);
}

static int bdev_file_read(block_device_t *dev, uint64_t lba, uint32_t count, void *buf)
{
    file_disk_t *d = (file_disk_t *)dev->private_data;
    return fd_io_read(d, lba * 512ULL, buf, (size_t)count * 512u);
}

static int bdev_file_write(block_device_t *dev, uint64_t lba, uint32_t count, const void *buf)
{
    file_disk_t *d = (file_disk_t *)dev->private_data;
    return fd_io_write(d, lba * 512ULL, buf, (size_t)count * 512u);
}

static int bdev_file_flush(block_device_t *dev)
{
    file_disk_t *d = (file_disk_t *)dev->private_data;
    return fd_io_sync(d);
}

static const struct block_device_ops kFileBdevOps = {
    .read  = bdev_file_read,
    .write = bdev_file_write,
    .flush = bdev_file_flush,
};

static block_device_t *register_file_bdev(const char *name, file_disk_t *d)
{
    struct block_device_desc desc;
    memset(&desc, 0, sizeof(desc));
    desc.name         = name;
    desc.kind         = BLOCK_DISK;
    desc.sector_size  = 512u;
    desc.sector_count = d->total_bytes / 512ULL;
    desc.ops          = &kFileBdevOps;
    desc.private_data = d;
    block_device_t *out = NULL;
    assert_eq(0, block_device_register(&desc, &out));
    assert_true(out != NULL);
    return out;
}

static void init_standalone_bdev(block_device_t *bdev, const char *name, file_disk_t *d)
{
    memset(bdev, 0, sizeof(*bdev));
    snprintf(bdev->name, sizeof(bdev->name), "%s", name);
    bdev->kind         = BLOCK_DISK;
    bdev->sector_size  = 512u;
    bdev->sector_count = d->total_bytes / 512ULL;
    bdev->present      = 1;
    bdev->ops          = &kFileBdevOps;
    bdev->private_data = d;
}

static void test_gpt_esp_ext2_basic(void)
{
    file_disk_t d;
    assert_eq(0, file_disk_create(&d, "gpt", 160ULL * 1024ULL * 1024ULL));

    uint8_t dirty[512];
    memset(dirty, 0xA5, sizeof(dirty));
    assert_eq(0, fd_io_write(&d, 2048ULL * 512ULL, dirty, sizeof(dirty)));

    diskfmt_io_t io;
    file_disk_make_io(&d, &io);
    gpt_esp_ext2_opts_t opts = { .esp_mb = 64u };
    gpt_esp_ext2_result_t res;
    assert_eq(0, gpt_fmt_esp_ext2(&io, &opts, &res));

    assert_eq(160ULL * 2048ULL, res.total_sectors);
    assert_eq(2048ULL, res.esp_start_lba);
    assert_eq(2048ULL + 64ULL * 2048ULL - 1ULL, res.esp_end_lba);
    assert_eq(0ULL, res.root_start_lba % 2048ULL);
    assert_eq(res.total_sectors - 34ULL, res.root_end_lba);

    assert_eq(0x40u, res.disk_guid[7] & 0xF0u);
    assert_eq(0x80u, res.disk_guid[8] & 0xC0u);
    assert_eq(0x40u, res.esp_guid[7] & 0xF0u);
    assert_eq(0x40u, res.root_guid[7] & 0xF0u);

    uint8_t check[512];
    assert_eq(0, fd_io_read(&d, res.esp_start_lba * 512ULL, check, sizeof(check)));
    for (size_t i = 0; i < sizeof(check); i++)
        assert_eq(0u, check[i]);

    block_device_reset_for_test();
    devfs_init();
    block_device_t *bdev = register_file_bdev("disk0", &d);

    gpt_info_t *gpt = gpt_scan(bdev);
    assert_true(gpt != NULL);
    assert_eq(2, gpt->count);
    assert_eq(res.esp_start_lba, gpt->partitions[0].start_lba);
    assert_eq(res.esp_end_lba,   gpt->partitions[0].end_lba);
    assert_eq(res.root_start_lba, gpt->partitions[1].start_lba);
    assert_eq(res.root_end_lba,   gpt->partitions[1].end_lba);
    free(gpt);

    assert_true(block_device_find_by_name("disk0p1") != NULL ||
                block_device_find_by_name("disk01") != NULL);
    file_disk_destroy(&d);
}

static void test_fat32_small_and_large_mount_and_fsck(void)
{
    file_disk_t d64;
    assert_eq(0, file_disk_create(&d64, "fat64", 64ULL * 1024ULL * 1024ULL));
    diskfmt_io_t io64;
    file_disk_make_io(&d64, &io64);
    fat32_fmt_opts_t opts = { .label = "OS01_ESP" };
    fat32_fmt_result_t res64;
    assert_eq(0, fat32_fmt_format(&io64, &opts, &res64));
    assert_eq(1u, res64.sectors_per_cluster);
    assert_true(res64.cluster_count >= 65525u);
    assert_eq(0, host_img_fsync(d64.fd));

    assert_eq(0, host_img_run_fsck("/usr/sbin/fsck.vfat", "-n", d64.path));

    block_device_t bdev;
    init_standalone_bdev(&bdev, "fat0", &d64);
    fat32_fs_t *fs = NULL;
    assert_eq(0, fat32_init(&bdev, &fs));
    assert_true(fs != NULL);

    vfs_mount_t mnt;
    memset(&mnt, 0, sizeof(mnt));
    mnt.fs_data = fs;

    vfs_node_t root_node;
    memset(&root_node, 0, sizeof(root_node));
    root_node.type = VFS_DIR;
    root_node.mount = &mnt;
    root_node.i_ops = &fat_iops;
    root_node.f_ops = &fat_fops;
    root_node.refcount = 1;

    vfs_node_t *fnode = NULL;
    assert_eq(0, fat_create(&root_node, "HELLO.TXT", 0644, &fnode));
    assert_true(fnode != NULL);
    char msg[] = "OS01 FAT32 OK";
    assert_eq((int)strlen(msg), fat_fops.write(fnode, 0, strlen(msg), msg));

    char rbuf[32];
    memset(rbuf, 0, sizeof(rbuf));
    assert_eq((int)strlen(msg), fat_fops.read(fnode, 0, strlen(msg), rbuf));
    assert_eq(0, strcmp(rbuf, msg));
    free(fnode);
    free(fs);
    file_disk_destroy(&d64);

    file_disk_t d300;
    assert_eq(0, file_disk_create(&d300, "fat300", 300ULL * 1024ULL * 1024ULL));
    diskfmt_io_t io300;
    file_disk_make_io(&d300, &io300);
    fat32_fmt_result_t res300;
    assert_eq(0, fat32_fmt_format(&io300, &opts, &res300));
    assert_eq(8u, res300.sectors_per_cluster);
    assert_true(res300.cluster_count >= 65525u);
    assert_eq(0, host_img_fsync(d300.fd));
    assert_eq(0, host_img_run_fsck("/usr/sbin/fsck.vfat", "-n", d300.path));
    file_disk_destroy(&d300);
}

static void test_ext2_single_and_multi_group_mount_and_fsck(void)
{
    file_disk_t d32;
    assert_eq(0, file_disk_create(&d32, "ext32", 32ULL * 1024ULL * 1024ULL));
    diskfmt_io_t io32;
    file_disk_make_io(&d32, &io32);
    ext2_fmt_opts_t opts = { .label = "OS01_ROOT", .now_epoch = 1767225600u };
    ext2_fmt_result_t res32;
    assert_eq(0, ext2_fmt_format(&io32, &opts, &res32));
    assert_eq(4096u, res32.block_size);
    assert_eq(1u, res32.num_groups);
    assert_eq(0, host_img_fsync(d32.fd));

    assert_eq(0, host_img_run_fsck("/usr/sbin/e2fsck", "-fn", d32.path));

    block_device_t bdev;
    init_standalone_bdev(&bdev, "ext0", &d32);
    ext2_fs_t *fs = NULL;
    assert_eq(0, ext2_init(&bdev, &fs));
    assert_true(fs != NULL);

    vfs_mount_t mnt;
    memset(&mnt, 0, sizeof(mnt));
    mnt.fs_data = fs;

    vfs_node_t root_node;
    memset(&root_node, 0, sizeof(root_node));
    root_node.type = VFS_DIR;
    root_node.mount = &mnt;
    root_node.i_ops = &ext2_iops;
    root_node.f_ops = &ext2_fops;
    root_node.refcount = 1;

    vfs_node_t *lnf = NULL;
    assert_eq(0, ext2_iops.lookup(&root_node, "lost+found", &lnf));
    assert_true(lnf != NULL);
    free(lnf);

    vfs_node_t *fnode = NULL;
    assert_eq(0, ext2_iops.create(&root_node, "probe.txt", 0644, &fnode));
    assert_true(fnode != NULL);
    char msg[] = "OS01 EXT2 OK";
    assert_eq((int)strlen(msg), ext2_fops.write(fnode, 0, strlen(msg), msg));

    char rbuf[32];
    memset(rbuf, 0, sizeof(rbuf));
    assert_eq((int)strlen(msg), ext2_fops.read(fnode, 0, strlen(msg), rbuf));
    assert_eq(0, strcmp(rbuf, msg));
    free(fnode);
    free(fs);
    assert_eq(0, host_img_fsync(d32.fd));
    assert_eq(0, host_img_run_fsck("/usr/sbin/e2fsck", "-fn", d32.path));
    file_disk_destroy(&d32);

    file_disk_t d256;
    assert_eq(0, file_disk_create(&d256, "ext256", 256ULL * 1024ULL * 1024ULL));
    diskfmt_io_t io256;
    file_disk_make_io(&d256, &io256);
    ext2_fmt_result_t res256;
    assert_eq(0, ext2_fmt_format(&io256, &opts, &res256));
    assert_eq(2u, res256.num_groups);
    assert_eq(0, host_img_fsync(d256.fd));
    assert_eq(0, host_img_run_fsck("/usr/sbin/e2fsck", "-fn", d256.path));
    file_disk_destroy(&d256);
}

static void test_gpt_and_mkfs_end_to_end_pipeline(void)
{
    file_disk_t d;
    assert_eq(0, file_disk_create(&d, "e2e", 160ULL * 1024ULL * 1024ULL));
    diskfmt_io_t disk_io;
    file_disk_make_io(&d, &disk_io);

    gpt_esp_ext2_opts_t gopts = { .esp_mb = 64u };
    gpt_esp_ext2_result_t gres;
    assert_eq(0, gpt_fmt_esp_ext2(&disk_io, &gopts, &gres));

    part_slice_ctx_t p1_ctx = {
        .disk       = &d,
        .base_bytes = gres.esp_start_lba * 512ULL,
        .size_bytes = (gres.esp_end_lba - gres.esp_start_lba + 1ULL) * 512ULL,
    };
    diskfmt_io_t p1_io = {
        .ctx         = &p1_ctx,
        .total_bytes = p1_ctx.size_bytes,
        .sector_size = 512u,
        .read_at     = slice_read,
        .write_at    = slice_write,
        .sync        = slice_sync,
        .get_random  = slice_random,
    };
    fat32_fmt_opts_t fopts = { .label = "OS01_ESP" };
    assert_eq(0, fat32_fmt_format(&p1_io, &fopts, NULL));

    part_slice_ctx_t p2_ctx = {
        .disk       = &d,
        .base_bytes = gres.root_start_lba * 512ULL,
        .size_bytes = (gres.root_end_lba - gres.root_start_lba + 1ULL) * 512ULL,
    };
    diskfmt_io_t p2_io = {
        .ctx         = &p2_ctx,
        .total_bytes = p2_ctx.size_bytes,
        .sector_size = 512u,
        .read_at     = slice_read,
        .write_at    = slice_write,
        .sync        = slice_sync,
        .get_random  = slice_random,
    };
    ext2_fmt_opts_t eopts = { .label = "OS01_ROOT", .now_epoch = 1767225600u };
    assert_eq(0, ext2_fmt_format(&p2_io, &eopts, NULL));

    block_device_reset_for_test();
    devfs_init();
    block_device_t *bdev = register_file_bdev("usbb", &d);

    gpt_info_t *gpt = gpt_scan(bdev);
    assert_true(gpt != NULL);
    assert_eq(2, gpt->count);
    free(gpt);

    block_device_t *p1 = block_device_find_by_name("usbb1");
    block_device_t *p2 = block_device_find_by_name("usbb2");
    assert_true(p1 != NULL);
    assert_true(p2 != NULL);

    fat32_fs_t *fat_fs = NULL;
    assert_eq(0, fat32_init(p1, &fat_fs));
    assert_true(fat_fs != NULL);
    free(fat_fs);

    ext2_fs_t *ext_fs = NULL;
    assert_eq(0, ext2_init(p2, &ext_fs));
    assert_true(ext_fs != NULL);
    free(ext_fs);

    file_disk_destroy(&d);
}

HOST_CASE(diskfmt, gpt_esp_ext2_basic, NULL, test_gpt_esp_ext2_basic, NULL);
HOST_CASE(diskfmt, fat32_small_and_large_mount_and_fsck, NULL, test_fat32_small_and_large_mount_and_fsck, NULL);
HOST_CASE(diskfmt, ext2_single_and_multi_group_mount_and_fsck, NULL, test_ext2_single_and_multi_group_mount_and_fsck, NULL);
HOST_CASE(diskfmt, gpt_and_mkfs_end_to_end_pipeline, NULL, test_gpt_and_mkfs_end_to_end_pipeline, NULL);
HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
