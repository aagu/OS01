/* @os01-test
 * id: test_ext2_crash_consistency
 * layer: host
 * subsystem: fs
 * timing: strict
 * tier: pr
 * link: ext2-crash
 * scenarios: [fs.ext2.crash_consistency]
 */
/*
 * test_ext2_crash_consistency.c — VER-2 ext2/bcache crash-consistency suite.
 *
 * Phase 1: Checker negative self-tests (7 Tier-1 + 2 Tier-2 corruptions) and
 * clean 1-group / 2-group baseline verification.
 */

#include "test_framework.h"

#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <block/bcache.h>
#include <block/blockdev.h>
#include <fs/ext2.h>
#include <fs/vfs.h>

#include "crash_disk.h"
#include "ext2_fsck_checker.h"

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

/* ── Helpers ───────────────────────────────────────────────────── */

static block_device_t *mount_crash_disk(crash_disk_t *cd)
{
    bcache_reset_for_test();
    block_device_reset_for_test();
    vfs_init();

    block_device_t *dev = NULL;
    assert_eq(0, crash_disk_register(cd, "crash0", &dev));
    assert_true(dev != NULL);
    assert_eq(0, vfs_mount_fs("ext2", "/", dev, NULL));
    return dev;
}

static void unmount_crash_disk(void)
{
    vfs_init();
    bcache_reset_for_test();
    block_device_reset_for_test();
}

static void assert_clean_image(const uint8_t *img, size_t img_bytes)
{
    ext2_check_report_t rep;
    int rc = ext2_check_image(img, img_bytes, EXT2_CHK_CLEAN, 0, 0, &rep);
    if (rc != 0) {
        fprintf(stderr, "CLEAN CHECK FAILED: t1=%u t2=%u err=%s\n",
                rep.tier1_errors, rep.tier2_errors, rep.first_err);
    }
    assert_eq(0, rc);
    assert_eq(1, rep.ok);
    assert_eq(0u, rep.tier1_errors);
    assert_eq(0u, rep.tier2_errors);
}

/* ── Phase 1 Test 1: Clean 1G and 2G baselines ─────────────────── */

static void test_checker_clean_1g_and_2g_baseline(void)
{
    crash_disk_t cd1;
    assert_eq(0, crash_disk_init(&cd1, 64u * 8u));
    assert_eq(0, crash_disk_format_ext2_1g(&cd1));
    assert_clean_image(cd1.live_img, cd1.img_bytes);

    uint32_t files = 0, dirs = 0;
    char err_buf[192];
    assert_eq(0, ext2_check_remount_and_walk(cd1.live_img, cd1.img_bytes,
                                             &files, &dirs, err_buf, sizeof(err_buf)));
    assert_eq(0u, files);
    assert_eq(1u, dirs);
    crash_disk_destroy(&cd1);

    crash_disk_t cd2;
    assert_eq(0, crash_disk_init(&cd2, 128u * 8u));
    assert_eq(0, crash_disk_format_ext2_2g(&cd2));
    assert_clean_image(cd2.live_img, cd2.img_bytes);

    assert_eq(0, ext2_check_remount_and_walk(cd2.live_img, cd2.img_bytes,
                                             &files, &dirs, err_buf, sizeof(err_buf)));
    assert_eq(0u, files);
    assert_eq(1u, dirs);
    crash_disk_destroy(&cd2);
}

/* ── Phase 1 Test 2: Negative self-tests for Tier-1 & Tier-2 ───── */

static void test_checker_detects_all_tier1_and_tier2_corruptions(void)
{
    crash_disk_t cd;
    assert_eq(0, crash_disk_init(&cd, 64u * 8u));
    assert_eq(0, crash_disk_format_ext2_1g(&cd));

    block_device_t *dev = mount_crash_disk(&cd);

    vfs_node_t *fa = NULL;
    assert_eq(0, vfs_create_file("/a", "/", &fa));
    assert_true(fa != NULL);
    char msg_a[] = "hello-a";
    assert_eq((int)sizeof(msg_a), vfs_write(fa, 0, sizeof(msg_a), msg_a));
    uint32_t ino_a = (uint32_t)fa->ino;
    vfs_node_put(fa);

    vfs_node_t *fb = NULL;
    assert_eq(0, vfs_create_file("/b", "/", &fb));
    assert_true(fb != NULL);
    char msg_b[] = "hello-b";
    assert_eq((int)sizeof(msg_b), vfs_write(fb, 0, sizeof(msg_b), msg_b));
    uint32_t ino_b = (uint32_t)fb->ino;
    vfs_node_put(fb);

    assert_eq(0, vfs_mkdir("/d", "/"));
    vfs_node_t *fd = vfs_lookup("/d");
    assert_true(fd != NULL);
    uint32_t ino_d = (uint32_t)fd->ino;
    vfs_node_put(fd);

    assert_eq(0, block_device_flush(dev));
    unmount_crash_disk();

    assert_clean_image(cd.live_img, cd.img_bytes);

    uint8_t *bad = (uint8_t *)malloc(cd.img_bytes);
    assert_true(bad != NULL);
    const uint32_t bs = 4096u;

    /* 1. T1-DANGLE: clear inode bitmap bit for /a */
    {
        memcpy(bad, cd.live_img, cd.img_bytes);
        uint8_t *ib = bad + 3u * bs;
        ib[(ino_a - 1u) / 8u] &= (uint8_t)~(1u << ((ino_a - 1u) % 8u));
        ext2_check_report_t rep;
        assert_true(ext2_check_image(bad, cd.img_bytes, EXT2_CHK_CRASH, 64, 64, &rep) != 0);
        assert_true(rep.tier1_errors > 0);
    }

    /* 2. T1-BMAP-ALLOC: clear block bitmap bit for /a's data block */
    {
        memcpy(bad, cd.live_img, cd.img_bytes);
        ext2_inode_t *ina = (ext2_inode_t *)(bad + 4u * bs + (ino_a - 1u) * 128u);
        uint32_t blk_a = ina->i_block[0];
        assert_true(blk_a >= 6u);
        uint8_t *bb = bad + 2u * bs;
        bb[blk_a / 8u] &= (uint8_t)~(1u << (blk_a % 8u));
        ext2_check_report_t rep;
        assert_true(ext2_check_image(bad, cd.img_bytes, EXT2_CHK_CRASH, 64, 64, &rep) != 0);
        assert_true(rep.tier1_errors > 0);
    }

    /* 3. T1-NO-XLINK: cross-link /b's data block to /a's data block */
    {
        memcpy(bad, cd.live_img, cd.img_bytes);
        ext2_inode_t *ina = (ext2_inode_t *)(bad + 4u * bs + (ino_a - 1u) * 128u);
        ext2_inode_t *inb = (ext2_inode_t *)(bad + 4u * bs + (ino_b - 1u) * 128u);
        inb->i_block[0] = ina->i_block[0];
        ext2_check_report_t rep;
        assert_true(ext2_check_image(bad, cd.img_bytes, EXT2_CHK_CRASH, 64, 64, &rep) != 0);
        assert_true(rep.tier1_errors > 0);
    }

    /* 4. T1-DIR: truncated rec_len chain in root directory */
    {
        memcpy(bad, cd.live_img, cd.img_bytes);
        ext2_dirent_t *dot = (ext2_dirent_t *)(bad + 5u * bs);
        dot->rec_len = 0;
        ext2_check_report_t rep;
        assert_true(ext2_check_image(bad, cd.img_bytes, EXT2_CHK_CRASH, 64, 64, &rep) != 0);
        assert_true(rep.tier1_errors > 0);
    }

    /* 5. T1-DIR: ancestor-descendant directory cycle (/d/loop -> root=2) */
    {
        memcpy(bad, cd.live_img, cd.img_bytes);
        ext2_inode_t *ind = (ext2_inode_t *)(bad + 4u * bs + (ino_d - 1u) * 128u);
        uint32_t dblk = ind->i_block[0];
        ext2_dirent_t *dd = (ext2_dirent_t *)(bad + dblk * bs + 12u);
        dd->rec_len = 12u;
        ext2_dirent_t *cyc = (ext2_dirent_t *)(bad + dblk * bs + 24u);
        cyc->inode = EXT2_ROOT_INO;
        cyc->rec_len = (uint16_t)(bs - 24u);
        cyc->name_len = 4u;
        cyc->file_type = EXT2_FT_DIR;
        memcpy(cyc->name, "loop", 4u);
        ext2_check_report_t rep;
        assert_true(ext2_check_image(bad, cd.img_bytes, EXT2_CHK_CRASH, 64, 64, &rep) != 0);
        assert_true(rep.tier1_errors > 0);
    }

    /* 6. T1-BMAP-ALLOC: out-of-range indirect block pointer on /a */
    {
        memcpy(bad, cd.live_img, cd.img_bytes);
        ext2_inode_t *ina = (ext2_inode_t *)(bad + 4u * bs + (ino_a - 1u) * 128u);
        ina->i_block[12] = 9999u;
        ext2_check_report_t rep;
        assert_true(ext2_check_image(bad, cd.img_bytes, EXT2_CHK_CRASH, 64, 64, &rep) != 0);
        assert_true(rep.tier1_errors > 0);
    }

    /* 7. T1-LINK-LOWER: root i_links_count < actual_dir_refs */
    {
        memcpy(bad, cd.live_img, cd.img_bytes);
        ext2_inode_t *in_root = (ext2_inode_t *)(bad + 4u * bs + (EXT2_ROOT_INO - 1u) * 128u);
        in_root->i_links_count = 1u;
        ext2_check_report_t rep;
        assert_true(ext2_check_image(bad, cd.img_bytes, EXT2_CHK_CRASH, 64, 64, &rep) != 0);
        assert_true(rep.tier1_errors > 0);
    }

    /* 8. Tier-2 only: deleted inode slot with i_mode != 0 and i_dtime == 0 */
    {
        memcpy(bad, cd.live_img, cd.img_bytes);
        ext2_inode_t *in14 = (ext2_inode_t *)(bad + 4u * bs + (14u - 1u) * 128u);
        in14->i_mode = EXT2_S_IFREG | 0644u;
        in14->i_dtime = 0u;
        ext2_check_report_t rep_crash, rep_clean;
        assert_eq(0, ext2_check_image(bad, cd.img_bytes, EXT2_CHK_CRASH, 64, 64, &rep_crash));
        assert_true(ext2_check_image(bad, cd.img_bytes, EXT2_CHK_CLEAN, 0, 0, &rep_clean) != 0);
        assert_eq(0u, rep_clean.tier1_errors);
        assert_true(rep_clean.tier2_errors > 0);
    }

    /* 9. Tier-2 only: bg_used_dirs_count drift */
    {
        memcpy(bad, cd.live_img, cd.img_bytes);
        ext2_bgdesc_t *bg0 = (ext2_bgdesc_t *)(bad + 1u * bs);
        bg0->bg_used_dirs_count += 1u;
        ext2_check_report_t rep_crash, rep_clean;
        assert_eq(0, ext2_check_image(bad, cd.img_bytes, EXT2_CHK_CRASH, 64, 64, &rep_crash));
        assert_true(ext2_check_image(bad, cd.img_bytes, EXT2_CHK_CLEAN, 0, 0, &rep_clean) != 0);
        assert_eq(0u, rep_clean.tier1_errors);
        assert_true(rep_clean.tier2_errors > 0);
    }

    free(bad);
    crash_disk_destroy(&cd);
}

TEST_LIST_BEGIN
    TEST_ENTRY(test_checker_clean_1g_and_2g_baseline),
    TEST_ENTRY(test_checker_detects_all_tier1_and_tier2_corruptions),
TEST_LIST_END

int main(void)
{
    RUN_ALL_TESTS();
    return __test_stats.failed ? 1 : 0;
}
