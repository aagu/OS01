/* @os01-test
 * id: test_fat32_atomic_rename
 * layer: host
 * subsystem: fs
 * timing: strict
 * tier: nightly
 * link: fat32-atomic-rename
 * scenarios: [fs.fat32.atomic_rename]
 */
/*
 * test_fat32_atomic_rename.c — Verify FAT32 regular-file-over-regular-file
 * rename performs in-place single-sector dirent overwrite without ever
 * exposing a missing destination window.
 */
#include "test_framework.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <fs/vfs.h>
#include <block/blockdev.h>
#include "vfs_ram_disk.h"

/* ── Per-binary runtime surface ─────────────────────────────── */
static task_t s_test_task = {
    .pid = 1,
    .addr_limit = 0x00007fffffffffffULL,
};
task_t *vfs_test_current = &s_test_task;
int g_log_level = 0;
void _log_write(int level, const char *fmt, ...) { (void)level; (void)fmt; }
void _log_err_impl(const char *fmt, ...) { (void)fmt; }
void _log_warn_impl(const char *fmt, ...) { (void)fmt; }

/* Write-watch instrumentation for verifying atomic dirent overwrite */
static int      s_watch_active = 0;
static uint64_t s_watch_lba = 0;
static int      s_watch_writes = 0;
static int      s_watch_dst_missing_ever = 0;
static int      s_watch_src_deleted_before_dst_updated = 0;
static uint32_t s_watch_expected_new_size = 0;
static int      s_watch_dst_updated_seen = 0;

static int find_83_entry(const uint8_t *sec, const char name11[11], uint32_t *out_size)
{
    for (int off = 0; off < 512; off += 32) {
        if (sec[off] == 0x00) break;
        if (sec[off] == 0xE5) continue;
        if (memcmp(sec + off, name11, 11) == 0) {
            if (out_size) {
                uint32_t sz = (uint32_t)sec[off + 28] |
                              ((uint32_t)sec[off + 29] << 8) |
                              ((uint32_t)sec[off + 30] << 16) |
                              ((uint32_t)sec[off + 31] << 24);
                *out_size = sz;
            }
            return 1;
        }
    }
    return 0;
}

int block_device_read(block_device_t *dev, uint64_t lba, uint32_t count, void *buf)
{
    if (!dev || !dev->ops || !dev->ops->read) return -EIO;
    return dev->ops->read(dev, lba, count, buf);
}

int block_device_write(block_device_t *dev, uint64_t lba, uint32_t count, const void *buf)
{
    if (!dev || !dev->ops || !dev->ops->write) return -EIO;
    if (s_watch_active && lba <= s_watch_lba && s_watch_lba < lba + count) {
        const uint8_t *sec = (const uint8_t *)buf + (s_watch_lba - lba) * 512;
        uint32_t dst_sz = 0;
        int has_dst = find_83_entry(sec, "KERNEL  BIN", &dst_sz);
        int has_src = find_83_entry(sec, "KERNEL  NEW", NULL);
        s_watch_writes++;
        if (!has_dst) {
            s_watch_dst_missing_ever = 1;
        } else if (dst_sz == s_watch_expected_new_size) {
            s_watch_dst_updated_seen = 1;
        }
        if (!has_src && !s_watch_dst_updated_seen) {
            s_watch_src_deleted_before_dst_updated = 1;
        }
    }
    return dev->ops->write(dev, lba, count, buf);
}

uint64_t alloc_4k_page(void) { return (uint64_t)(uintptr_t)calloc(1, 4096); }
void free_4k_page(uint64_t addr) { free((void *)(uintptr_t)addr); }

static const vfs_inode_ops_t s_dummy_iops = {0};
static const vfs_file_ops_t  s_dummy_fops = {0};
static int host_procfs_mount(struct vfs_mount *mp, block_device_t *dev, void *data)
{
    (void)dev; (void)data;
    mp->i_ops = &s_dummy_iops;
    mp->f_ops = &s_dummy_fops;
    mp->root->i_ops = &s_dummy_iops;
    mp->root->f_ops = &s_dummy_fops;
    return 0;
}
static vfs_fs_type_t s_host_procfs_type = {
    .name     = "procfs",
    .fs_flags = VFS_FS_NO_DCACHE,
    .mount    = host_procfs_mount,
};
int procfs_register_fs(void) { return vfs_register_filesystem(&s_host_procfs_type); }

/* ── Helpers ────────────────────────────────────────────────── */
static int write_entire_file(const char *path, const char *data, size_t len)
{
    vfs_node_t *node = NULL;
    int rc = vfs_create_file(path, "/", &node);
    if (rc != 0 || !node) return -1;
    int wr = vfs_write(node, 0, len, (void *)data);
    vfs_node_put(node);
    return (wr == (int)len) ? 0 : -1;
}

static int read_entire_file(const char *path, char *buf, size_t cap, size_t *out_len)
{
    vfs_node_t *node = vfs_lookup(path);
    if (!node) return -ENOENT;
    size_t sz = (size_t)node->size;
    if (sz > cap) {
        vfs_node_put(node);
        return -ENOSPC;
    }
    int rd = vfs_read(node, 0, sz, buf);
    vfs_node_put(node);
    if (rd != (int)sz) return -EIO;
    if (out_len) *out_len = sz;
    return 0;
}

/* ── Tests ──────────────────────────────────────────────────── */
TEST_FUNC(test_fat32_atomic_rename_inplace_no_missing_window) {
    vfs_init();
    format_mock_fat32_disk();
    assert_eq(0, vfs_mount_fs("vfat", "/", &s_ram_block_dev, NULL));

    const char *v1 = "OLD_KERNEL_V1_PAYLOAD";
    const char *v2 = "NEW_KERNEL_V2_PAYLOAD_LONGER_IMAGE";
    assert_eq(0, write_entire_file("/KERNEL.BIN", v1, strlen(v1)));
    assert_eq(0, write_entire_file("/KERNEL.NEW", v2, strlen(v2)));

    /* Root dir LBA in format_mock_fat32_disk(): reserved(32) + 2 * fat_sz(64) = 160 */
    s_watch_lba = 32 + 2 * 16;
    s_watch_writes = 0;
    s_watch_dst_missing_ever = 0;
    s_watch_src_deleted_before_dst_updated = 0;
    s_watch_expected_new_size = (uint32_t)strlen(v2);
    s_watch_dst_updated_seen = 0;
    s_watch_active = 1;

    int rc = vfs_rename("/KERNEL.NEW", "/KERNEL.BIN", "/");
    s_watch_active = 0;

    assert_eq(0, rc);
    assert_true(s_watch_writes > 0);
    assert_eq(0, s_watch_dst_missing_ever);
    assert_eq(0, s_watch_src_deleted_before_dst_updated);
    assert_eq(1, s_watch_dst_updated_seen);

    char buf[128];
    size_t len = 0;
    assert_eq(0, read_entire_file("/KERNEL.BIN", buf, sizeof(buf), &len));
    assert_eq(strlen(v2), len);
    assert_mem_eq(v2, buf, len);
    assert_null(vfs_lookup("/KERNEL.NEW"));
}

TEST_FUNC(test_fat32_atomic_rename_while_target_open) {
    vfs_init();
    format_mock_fat32_disk();
    assert_eq(0, vfs_mount_fs("vfat", "/", &s_ram_block_dev, NULL));

    const char *v1 = "OPEN_V1_CONTENT";
    const char *v2 = "REPLACED_V2_CONTENT_DATA";
    assert_eq(0, write_entire_file("/KERNEL.BIN", v1, strlen(v1)));
    assert_eq(0, write_entire_file("/KERNEL.NEW", v2, strlen(v2)));

    /* Hold an open reference to the old target across rename */
    vfs_node_t *old_node = vfs_lookup("/KERNEL.BIN");
    assert_not_null(old_node);

    assert_eq(0, vfs_rename("/KERNEL.NEW", "/KERNEL.BIN", "/"));

    /* New lookup sees v2 */
    char buf[64];
    size_t len = 0;
    assert_eq(0, read_entire_file("/KERNEL.BIN", buf, sizeof(buf), &len));
    assert_eq(strlen(v2), len);
    assert_mem_eq(v2, buf, len);

    /* Open handle still reads v1 until released */
    char old_buf[64];
    int rd = vfs_read(old_node, 0, strlen(v1), old_buf);
    assert_eq((int)strlen(v1), rd);
    assert_mem_eq(v1, old_buf, strlen(v1));

    vfs_node_put(old_node);
}

TEST_FUNC(test_fat32_atomic_rename_subdir_efi) {
    vfs_init();
    format_mock_fat32_disk();
    assert_eq(0, vfs_mount_fs("vfat", "/", &s_ram_block_dev, NULL));

    assert_eq(0, vfs_mkdir("/EFI", "/"));
    assert_eq(0, vfs_mkdir("/EFI/BOOT", "/"));

    const char *e1 = "EFI_LOADER_V1";
    const char *e2 = "EFI_LOADER_V2_UPDATED";
    assert_eq(0, write_entire_file("/EFI/BOOT/BOOTAA64.EFI", e1, strlen(e1)));
    assert_eq(0, write_entire_file("/EFI/BOOT/BOOTAA64.NEW", e2, strlen(e2)));

    assert_eq(0, vfs_rename("/EFI/BOOT/BOOTAA64.NEW", "/EFI/BOOT/BOOTAA64.EFI", "/"));

    char buf[64];
    size_t len = 0;
    assert_eq(0, read_entire_file("/EFI/BOOT/BOOTAA64.EFI", buf, sizeof(buf), &len));
    assert_eq(strlen(e2), len);
    assert_mem_eq(e2, buf, len);
    assert_null(vfs_lookup("/EFI/BOOT/BOOTAA64.NEW"));
}

TEST_LIST_BEGIN
    TEST_ENTRY(test_fat32_atomic_rename_inplace_no_missing_window),
    TEST_ENTRY(test_fat32_atomic_rename_while_target_open),
    TEST_ENTRY(test_fat32_atomic_rename_subdir_efi),
TEST_LIST_END

int main(void)
{
    RUN_ALL_TESTS();
    return __test_stats.failed > 0 ? 1 : 0;
}
