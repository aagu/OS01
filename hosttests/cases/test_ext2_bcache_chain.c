/* @os01-test
 * id: test_ext2_bcache_chain
 * layer: host
 * subsystem: fs
 * timing: strict
 * tier: pr
 * link: ext2-bcache
 * scenarios: [fs.ext2.bcache_chain]
 */
/*
 * test_ext2_bcache_chain.c — Full VFS + ext2 + blockdev + bcache host chain.
 *
 * Unlike test_ext2_bmap / test_vfs_append (which stub block_device_read/write
 * directly), this test links production vfs.c, dcache.c, ext2.c, blockdev.c,
 * and bcache.c against the shared RAM disk fixture (vfs_ram_disk.h).
 */

#include "test_framework.h"

#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <block/bcache.h>
#include <block/blockdev.h>
#include <fs/ext2.h>
#include <fs/vfs.h>

#include "vfs_ram_disk.h"

/* ── Runtime surface required by host-compiled VFS + ext2 ──────── */

task_t *vfs_test_current = NULL;
int g_log_level = 0;

void _log_write(int level, const char *fmt, ...) { (void)level; (void)fmt; }
void _log_err_impl(const char *fmt, ...) { (void)fmt; }
void _log_warn_impl(const char *fmt, ...) { (void)fmt; }

uint64_t alloc_4k_page(void) { return (uint64_t)(uintptr_t)calloc(1, 4096); }
void free_4k_page(uint64_t addr) { free((void *)(uintptr_t)addr); }

int devfs_register_fs(void) { return 0; }
int fat_register_fs(void) { return 0; }
int tmpfs_register_fs(void) { return 0; }
int procfs_register_fs(void) { return 0; }

/* ── Fault-injectable wrapper around vfs_ram_disk.h ────────────── */

static uint64_t s_inject_read_lba = UINT64_MAX;
static int      s_injected_hits   = 0;

static int chain_disk_read(block_device_t *dev, uint64_t lba, uint32_t count, void *buf)
{
    if (s_inject_read_lba != UINT64_MAX &&
        s_inject_read_lba >= lba &&
        s_inject_read_lba < lba + count) {
        s_injected_hits++;
        return -EIO;
    }
    return ram_disk_read(dev, lba, count, buf);
}

static int chain_disk_write(block_device_t *dev, uint64_t lba, uint32_t count, const void *buf)
{
    return ram_disk_write(dev, lba, count, buf);
}

static const struct block_device_ops s_chain_disk_ops = {
    .read  = chain_disk_read,
    .write = chain_disk_write,
};

static block_device_t *s_chain_dev = NULL;

static void reset_chain_stack(bool reformat)
{
    s_inject_read_lba = UINT64_MAX;
    s_injected_hits = 0;

    if (reformat)
        format_mock_ext2_disk();

    bcache_reset_for_test();
    block_device_reset_for_test();
    vfs_init();

    struct block_device_desc desc = {
        .name         = "ram0",
        .sector_count = RAM_DISK_SECTOR_COUNT,
        .sector_size  = RAM_DISK_SECTOR_SIZE,
        .ops          = &s_chain_disk_ops,
        .kind         = BLOCK_DISK,
    };

    s_chain_dev = NULL;
    assert_eq(0, block_device_register(&desc, &s_chain_dev));
    assert_true(s_chain_dev != NULL);
    assert_eq(0, vfs_mount_fs("ext2", "/", s_chain_dev, NULL));
}

/* 14 * 4096 = 57344 bytes: crosses the 12-block (49152 B) direct limit
 * into single-indirect blocks, while fitting in the 55 free blocks of
 * format_mock_ext2_disk(). */
#define TEST_FILE_SIZE (14u * 4096u)

static void fill_pattern(uint8_t *buf, size_t len)
{
    for (size_t i = 0; i < len; i++)
        buf[i] = (uint8_t)((i * 37u + (i >> 8)) & 0xFFu);
}

static void test_ext2_bcache_write_sync_remount_past_direct(void)
{
    uint8_t *expected = (uint8_t *)malloc(TEST_FILE_SIZE);
    uint8_t *actual   = (uint8_t *)malloc(TEST_FILE_SIZE);
    assert_true(expected != NULL && actual != NULL);
    fill_pattern(expected, TEST_FILE_SIZE);

    reset_chain_stack(true);

    vfs_node_t *node = NULL;
    assert_eq(0, vfs_create_file("/chain.bin", "/", &node));
    assert_true(node != NULL);

    /* Write in 3 KiB chunks to exercise partial-block and cross-boundary writes. */
    uint64_t off = 0;
    while (off < TEST_FILE_SIZE) {
        uint64_t chunk = TEST_FILE_SIZE - off;
        if (chunk > 3072) chunk = 3072;
        int wr = vfs_write(node, off, chunk, expected + off);
        assert_eq((int)chunk, wr);
        off += chunk;
    }
    vfs_node_put(node);

    /* Flush dirty bcache buffers to s_ram_disk, then tear down VFS + bcache. */
    assert_eq(0, block_device_flush(s_chain_dev));

    /* Remount with a completely fresh bcache and VFS dcache. */
    reset_chain_stack(false);

    vfs_node_t *reopened = vfs_lookup("/chain.bin");
    assert_true(reopened != NULL);
    assert_eq(TEST_FILE_SIZE, reopened->size);

    memset(actual, 0, TEST_FILE_SIZE);
    int rd = vfs_read(reopened, 0, TEST_FILE_SIZE, actual);
    assert_eq((int)TEST_FILE_SIZE, rd);
    assert_eq(0, memcmp(expected, actual, TEST_FILE_SIZE));

    vfs_node_put(reopened);
    free(expected);
    free(actual);
}

static void test_ext2_bcache_read_io_error_injection_and_recovery(void)
{
    uint8_t *expected = (uint8_t *)malloc(TEST_FILE_SIZE);
    uint8_t *actual   = (uint8_t *)malloc(TEST_FILE_SIZE);
    assert_true(expected != NULL && actual != NULL);
    fill_pattern(expected, TEST_FILE_SIZE);

    reset_chain_stack(true);

    vfs_node_t *node = NULL;
    assert_eq(0, vfs_create_file("/err.bin", "/", &node));
    assert_eq((int)TEST_FILE_SIZE, vfs_write(node, 0, TEST_FILE_SIZE, expected));
    uint32_t ino = (uint32_t)node->ino;
    vfs_node_put(node);

    assert_eq(0, block_device_flush(s_chain_dev));

    /* Locate the file's first data block from the on-disk inode table
     * (block 4, 128-byte inodes) so we inject on a known data block LBA. */
    const ext2_inode_t *disk_ino =
        (const ext2_inode_t *)(s_ram_disk + 4 * 4096 + (ino - 1u) * 128u);
    uint32_t target_blk = disk_ino->i_block[0];
    assert_true(target_blk >= 9 && target_blk < 64);

    /* Remount with a fresh cache so reading /err.bin must hit the disk. */
    reset_chain_stack(false);

    vfs_node_t *reopened = vfs_lookup("/err.bin");
    assert_true(reopened != NULL);

    /* Inject an I/O error on the first sector of the file's first data block. */
    s_inject_read_lba = (uint64_t)target_blk * 8u;
    uint8_t page[4096];
    int rc = vfs_read(reopened, 0, sizeof(page), page);
    assert_true(rc < 0);
    assert_true(s_injected_hits >= 1);
    vfs_node_put(reopened);

    /* Clear injection, remount with fresh cache, and verify clean readback. */
    reset_chain_stack(false);

    reopened = vfs_lookup("/err.bin");
    assert_true(reopened != NULL);
    memset(actual, 0, TEST_FILE_SIZE);
    assert_eq((int)TEST_FILE_SIZE, vfs_read(reopened, 0, TEST_FILE_SIZE, actual));
    assert_eq(0, memcmp(expected, actual, TEST_FILE_SIZE));

    vfs_node_put(reopened);
    free(expected);
    free(actual);
}

TEST_LIST_BEGIN
    TEST_ENTRY(test_ext2_bcache_write_sync_remount_past_direct),
    TEST_ENTRY(test_ext2_bcache_read_io_error_injection_and_recovery),
TEST_LIST_END

int main(void)
{
    RUN_ALL_TESTS();
    return __test_stats.failed ? 1 : 0;
}
