/* @os01-test
 * id: test_blk_ioctl
 * layer: host
 * subsystem: fs
 * timing: strict
 * tier: pr
 * link: blk-ioctl
 * scenarios: [fs.blk_ioctl.control_plane]
 */
#define HOSTTEST_SUITE_ID blk_ioctl

#include "test_framework.h"
#include <block/blockdev.h>
#include <errno.h>
#include <fs/devfs.h>
#include <fs/file.h>
#include <fs/gpt.h>
#include <fs/tmpfs.h>
#include <fs/vfs.h>
#include <stdbool.h>
#include <stdint.h>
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

int ext2_register_fs(void) { return 0; }
int fat_register_fs(void) { return 0; }
int procfs_register_fs(void) { return 0; }


static uint32_t s_bcache_drop_calls = 0;
int bcache_init(void) { return 0; }
void bcache_reset_for_test(void) {}
int bcache_flush_device(block_device_t *dev) { (void)dev; return 0; }
void bcache_drop_device(block_device_t *dev) { (void)dev; s_bcache_drop_calls++; }
int bcache_read_sectors(block_device_t *dev, uint64_t lba, uint32_t count, void *buf)
{
    return (dev && dev->ops && dev->ops->read) ? dev->ops->read(dev, lba, count, buf) : -EIO;
}
int bcache_write_sectors(block_device_t *dev, uint64_t lba, uint32_t count, const void *buf)
{
    return (dev && dev->ops && dev->ops->write) ? dev->ops->write(dev, lba, count, buf) : -EIO;
}

/* ── In-memory RAM disk backend ─────────────────────────────── */
#define RAMDISK_SECTORS 4096u
#define RAMDISK_BYTES   (RAMDISK_SECTORS * 512u)

struct ramdisk_ctx {
    uint8_t *data;
    uint32_t flush_calls;
};

static int ramdisk_read(block_device_t *dev, uint64_t lba, uint32_t count, void *buf)
{
    struct ramdisk_ctx *c = (struct ramdisk_ctx *)dev->private_data;
    if (!c || lba + count > RAMDISK_SECTORS)
        return -EIO;
    memcpy(buf, c->data + lba * 512u, (size_t)count * 512u);
    return 0;
}

static int ramdisk_write(block_device_t *dev, uint64_t lba, uint32_t count, const void *buf)
{
    struct ramdisk_ctx *c = (struct ramdisk_ctx *)dev->private_data;
    if (!c || lba + count > RAMDISK_SECTORS)
        return -EIO;
    memcpy(c->data + lba * 512u, buf, (size_t)count * 512u);
    return 0;
}

static int ramdisk_flush(block_device_t *dev)
{
    struct ramdisk_ctx *c = (struct ramdisk_ctx *)dev->private_data;
    if (!c)
        return -EIO;
    c->flush_calls++;
    return 0;
}

static const struct block_device_ops s_ramdisk_rw_ops = {
    .read = ramdisk_read,
    .write = ramdisk_write,
    .flush = ramdisk_flush,
};

static const struct block_device_ops s_ramdisk_ro_ops = {
    .read = ramdisk_read,
    .write = NULL,
    .flush = ramdisk_flush,
};

/* ── Minimal valid GPT writer helper ────────────────────────── */
static uint32_t crc32_ieee(const uint8_t *data, size_t len)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++)
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)(-(int32_t)(crc & 1u)));
    }
    return ~crc;
}

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void put_le64(uint8_t *p, uint64_t v)
{
    put_le32(p, (uint32_t)(v & 0xFFFFFFFFu));
    put_le32(p + 4, (uint32_t)(v >> 32));
}

static void write_two_part_gpt(uint8_t *img, uint64_t total_sectors)
{
    memset(img, 0, 34u * 512u);

    /* Protective MBR at LBA 0 */
    img[446 + 4] = 0xEEu;
    put_le32(img + 446 + 8, 1u);
    put_le32(img + 446 + 12, (uint32_t)(total_sectors - 1u));
    img[510] = 0x55u;
    img[511] = 0xAAu;

    /* Two GPT entries at LBA 2 */
    uint8_t *entries = img + 2u * 512u;
    static const uint8_t esp_type[16] = {
        0x28, 0x73, 0x2A, 0xC1, 0x1F, 0xF8, 0xD2, 0x11,
        0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B
    };
    static const uint8_t linux_type[16] = {
        0xAF, 0x3D, 0xC6, 0x0F, 0x83, 0x84, 0x72, 0x47,
        0x8E, 0x79, 0x3D, 0x69, 0xD8, 0x47, 0x7D, 0xE4
    };
    memcpy(entries + 0, esp_type, 16);
    entries[16] = 0x11;
    put_le64(entries + 32, 64u);
    put_le64(entries + 40, 1023u);

    uint8_t *e2 = entries + 128;
    memcpy(e2 + 0, linux_type, 16);
    e2[16] = 0x22;
    put_le64(e2 + 32, 1024u);
    put_le64(e2 + 40, total_sectors - 34u);

    uint32_t entries_crc = crc32_ieee(entries, 128u * 128u);

    /* Primary GPT Header at LBA 1 */
    uint8_t *hdr = img + 512u;
    memcpy(hdr + 0, "EFI PART", 8);
    put_le32(hdr + 8, 0x00010000u);
    put_le32(hdr + 12, 92u);
    put_le64(hdr + 24, 1u);
    put_le64(hdr + 32, total_sectors - 1u);
    put_le64(hdr + 40, 34u);
    put_le64(hdr + 48, total_sectors - 34u);
    hdr[56] = 0xAAu;
    put_le64(hdr + 72, 2u);
    put_le32(hdr + 80, 128u);
    put_le32(hdr + 84, 128u);
    put_le32(hdr + 88, entries_crc);
    uint32_t hdr_crc = crc32_ieee(hdr, 92u);
    put_le32(hdr + 16, hdr_crc);
}

static void init_stub_root_mount(void)
{
    vfs_init();
    tmpfs_init();
    assert_eq(0, vfs_mount_fs_flags("tmpfs", "/", NULL, 0, NULL));
    assert_eq(0, vfs_mkdir("/dev", "/"));
    assert_eq(0, vfs_mkdir("/mnt", "/"));
    assert_eq(0, devfs_init());
}

static void test_blk_ioctl_queries_and_errors(void)
{
    TEST_SUITE("test_blk_ioctl_queries_and_errors");
    block_device_reset_for_test();
    init_stub_root_mount();

    uint8_t *buf = calloc(1, RAMDISK_BYTES);
    assert_true(buf != NULL);
    struct ramdisk_ctx ctx = { .data = buf, .flush_calls = 0 };

    struct block_device_desc rw_desc = {
        .name = "ram0",
        .sector_count = RAMDISK_SECTORS,
        .sector_size = 512u,
        .ops = &s_ramdisk_rw_ops,
        .private_data = &ctx,
        .kind = BLOCK_DISK,
    };
    block_device_t *rw_dev = NULL;
    assert_eq(0, block_device_register(&rw_desc, &rw_dev));
    assert_eq(0, devfs_register_blkdev("ram0", rw_dev));

    struct block_device_desc ro_desc = {
        .name = "ram1",
        .sector_count = RAMDISK_SECTORS,
        .sector_size = 512u,
        .ops = &s_ramdisk_ro_ops,
        .private_data = &ctx,
        .kind = BLOCK_DISK,
        .read_only = true,
    };
    block_device_t *ro_dev = NULL;
    assert_eq(0, block_device_register(&ro_desc, &ro_dev));
    assert_eq(0, devfs_register_blkdev("ram1", ro_dev));

    vfs_node_t *rw_node = vfs_lookup("/dev/ram0");
    assert_true(rw_node != NULL);
    file_t rw_file;
    memset(&rw_file, 0, sizeof(rw_file));
    rw_file.type = FD_DEV;
    rw_file.node = rw_node;

    uint64_t bytes = 0;
    int ssz = 0;
    int ro = -1;
    assert_eq(0, devfs_ioctl_file(&rw_file, (int)BLKGETSIZE64, &bytes));
    assert_eq((long)RAMDISK_BYTES, (long)bytes);
    assert_eq(0, devfs_ioctl_file(&rw_file, (int)BLKSSZGET, &ssz));
    assert_eq(512, ssz);
    assert_eq(0, devfs_ioctl_file(&rw_file, (int)BLKROGET, &ro));
    assert_eq(0, ro);

    /* Kernel caller path via devfs_ioctl_node */
    bytes = 0;
    assert_eq(0, devfs_ioctl_node(rw_node, (int)BLKGETSIZE64, &bytes));
    assert_eq((long)RAMDISK_BYTES, (long)bytes);

    /* NULL arg -> -EFAULT, unknown cmd -> -ENOTTY */
    assert_eq(-EFAULT, devfs_ioctl_file(&rw_file, (int)BLKGETSIZE64, NULL));
    assert_eq(-EFAULT, devfs_ioctl_file(&rw_file, (int)BLKSSZGET, NULL));
    assert_eq(-EFAULT, devfs_ioctl_file(&rw_file, (int)BLKROGET, NULL));
    assert_eq(-ENOTTY, devfs_ioctl_file(&rw_file, 0x1299, NULL));

    /* BLKFLSBUF and devfs_fsync_file trigger flush */
    uint32_t before = ctx.flush_calls;
    assert_eq(0, devfs_ioctl_file(&rw_file, (int)BLKFLSBUF, NULL));
    assert_eq((long)(before + 1u), (long)ctx.flush_calls);
    assert_eq(0, devfs_fsync_file(&rw_file));
    assert_eq((long)(before + 2u), (long)ctx.flush_calls);

    /* RO disk reports ro == 1 */
    vfs_node_t *ro_node = vfs_lookup("/dev/ram1");
    assert_true(ro_node != NULL);
    file_t ro_file;
    memset(&ro_file, 0, sizeof(ro_file));
    ro_file.type = FD_DEV;
    ro_file.node = ro_node;
    ro = 0;
    assert_eq(0, devfs_ioctl_file(&ro_file, (int)BLKROGET, &ro));
    assert_eq(1, ro);

    /* Character device fsync returns -EINVAL */
    vfs_node_t *null_node = vfs_lookup("/dev/null");
    assert_true(null_node != NULL);
    file_t null_file;
    memset(&null_file, 0, sizeof(null_file));
    null_file.type = FD_DEV;
    null_file.node = null_node;
    assert_eq(-EINVAL, devfs_fsync_file(&null_file));

    /* Unplugged disk returns -EIO */
    rw_dev->unplugged = 1;
    assert_eq(-EIO, devfs_ioctl_file(&rw_file, (int)BLKGETSIZE64, &bytes));
    assert_eq(-EIO, devfs_fsync_file(&rw_file));

    vfs_node_put(null_node);
    vfs_node_put(ro_node);
    vfs_node_put(rw_node);
    free(buf);
}

static void test_blk_rrpart_rescan_busy_and_wipe(void)
{
    TEST_SUITE("test_blk_rrpart_rescan_busy_and_wipe");
    block_device_reset_for_test();
    init_stub_root_mount();

    uint8_t *buf = calloc(1, RAMDISK_BYTES);
    assert_true(buf != NULL);
    struct ramdisk_ctx ctx = { .data = buf, .flush_calls = 0 };

    struct block_device_desc desc = {
        .name = "usbb",
        .sector_count = RAMDISK_SECTORS,
        .sector_size = 512u,
        .ops = &s_ramdisk_rw_ops,
        .private_data = &ctx,
        .kind = BLOCK_DISK,
    };
    block_device_t *disk = NULL;
    assert_eq(0, block_device_register(&desc, &disk));
    assert_eq(0, devfs_register_blkdev("usbb", disk));

    vfs_node_t *disk_node = vfs_lookup("/dev/usbb");
    assert_true(disk_node != NULL);
    file_t disk_file;
    memset(&disk_file, 0, sizeof(disk_file));
    disk_file.type = FD_DEV;
    disk_file.node = disk_node;

    /* 1. Blank disk: BLKRRPART succeeds with 0 partitions */
    assert_eq(0, devfs_ioctl_file(&disk_file, (int)BLKRRPART, NULL));
    assert_false(block_disk_has_partitions(disk));
    assert_true(block_device_find_by_name("usbb1") == NULL);

    /* 2. Write valid 2-partition GPT -> BLKRRPART publishes usbb1 & usbb2 */
    write_two_part_gpt(buf, RAMDISK_SECTORS);
    uint32_t drops_before = s_bcache_drop_calls;
    assert_eq(0, devfs_ioctl_file(&disk_file, (int)BLKRRPART, NULL));
    assert_true(s_bcache_drop_calls > drops_before);
    assert_true(block_disk_has_partitions(disk));
    block_device_t *p1 = block_device_find_by_name("usbb1");
    block_device_t *p2 = block_device_find_by_name("usbb2");
    assert_true(p1 != NULL);
    assert_true(p2 != NULL);
    vfs_node_t *p1_node = vfs_lookup("/dev/usbb1");
    assert_true(p1_node != NULL);

    /* 3. BLKRRPART on partition device -> -EINVAL */
    file_t p1_file;
    memset(&p1_file, 0, sizeof(p1_file));
    p1_file.type = FD_DEV;
    p1_file.node = p1_node;
    assert_eq(-EINVAL, devfs_ioctl_file(&p1_file, (int)BLKRRPART, NULL));
    vfs_node_put(p1_node);

    /* 4. Mount usbb1 -> BLKRRPART on usbb must fail with -EBUSY */
    assert_eq(0, vfs_mount_fs_flags("tmpfs", "/mnt", p1, 0, NULL));
    assert_eq(-EBUSY, devfs_ioctl_file(&disk_file, (int)BLKRRPART, NULL));
    assert_true(block_device_find_by_name("usbb1") != NULL);
    assert_eq(0, vfs_umount("/mnt", 0));

    /* 5. Wipe GPT -> BLKRRPART removes usbb1 & usbb2 cleanly */
    memset(buf, 0, 2u * 512u);
    assert_eq(0, devfs_ioctl_file(&disk_file, (int)BLKRRPART, NULL));
    assert_false(block_disk_has_partitions(disk));
    assert_true(block_device_find_by_name("usbb1") == NULL);
    assert_true(block_device_find_by_name("usbb2") == NULL);
    assert_true(vfs_lookup("/dev/usbb1") == NULL);

    vfs_node_put(disk_node);
    free(buf);
}

HOST_CASE(blk_ioctl, test_blk_ioctl_queries_and_errors, NULL, test_blk_ioctl_queries_and_errors, NULL);
HOST_CASE(blk_ioctl, test_blk_rrpart_rescan_busy_and_wipe, NULL, test_blk_rrpart_rescan_busy_and_wipe, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
