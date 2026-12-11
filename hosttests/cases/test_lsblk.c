/* @os01-test
 * id: test_lsblk
 * layer: host
 * subsystem: userland
 * timing: strict
 * tier: pr
 * link: procfs-fmt
 * scenarios: [userland.lsblk.basic]
 */
/*
 * test_lsblk.c — host contract tests for /proc/block, /proc/mounts formatters
 * and user/lsblk.c parsing, sizing, and tree rendering.
 */

#include "test_framework.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <fs/procfs_fmt.h>

#define OS01_HOST_TEST
#include "../../user/lsblk.c"

static void test_procfs_fmt_block_basic(void)
{
    struct procfs_block_entry devs[3] = {
        { .name = "hda",  .parent = "",    .sector_count = 409600, .sector_size = 512, .is_partition = 0, .ro = 0, .present = 1 },
        { .name = "hda1", .parent = "hda", .sector_count = 65536,  .sector_size = 512, .is_partition = 1, .ro = 0, .present = 1 },
        { .name = "hda2", .parent = "hda", .sector_count = 327680, .sector_size = 512, .is_partition = 1, .ro = 1, .present = 1 },
    };

    char buf[512];
    int n = procfs_fmt_block(devs, 3, buf, sizeof(buf));
    assert_true(n > 0);
    assert_true(strstr(buf, "# name kind parent sector_size sector_count ro present\n") != NULL);
    assert_true(strstr(buf, "hda disk - 512 409600 0 1\n") != NULL);
    assert_true(strstr(buf, "hda1 part hda 512 65536 0 1\n") != NULL);
    assert_true(strstr(buf, "hda2 part hda 512 327680 1 1\n") != NULL);

    /* Exact-fit vs 1-byte short overflow check */
    assert_eq(procfs_fmt_block(devs, 3, buf, (size_t)n + 1), n);
    assert_eq(procfs_fmt_block(devs, 3, buf, (size_t)n), -EOVERFLOW);
    assert_eq(procfs_fmt_block(NULL, 1, buf, sizeof(buf)), -EINVAL);
}

static void test_procfs_fmt_mounts_basic(void)
{
    struct procfs_mount_entry mnts[2] = {
        { .source = "/dev/hda2", .target = "/",     .fstype = "ext2",  .flags = 0 },
        { .source = "/dev/hda1", .target = "/boot", .fstype = "fat32", .flags = 1 },
    };

    char buf[512];
    int n = procfs_fmt_mounts(mnts, 2, buf, sizeof(buf));
    assert_true(n > 0);
    assert_true(strstr(buf, "/dev/hda2 / ext2 rw 0 0\n") != NULL);
    assert_true(strstr(buf, "/dev/hda1 /boot fat32 ro 0 0\n") != NULL);
    assert_eq(procfs_fmt_mounts(mnts, 2, buf, (size_t)n), -EOVERFLOW);
    assert_eq(procfs_fmt_mounts(NULL, 0, buf, sizeof(buf)), 0);
}

static void test_lsblk_size_formatting(void)
{
    char out[32];
    assert_true(lsblk_format_size(512, false, out, sizeof(out)) > 0);
    assert_true(strcmp(out, "512B") == 0);

    assert_true(lsblk_format_size(32ULL * 1024 * 1024, false, out, sizeof(out)) > 0);
    assert_true(strcmp(out, "32M") == 0);

    assert_true(lsblk_format_size(1536ULL * 1024 * 1024, false, out, sizeof(out)) > 0);
    assert_true(strcmp(out, "1.5G") == 0);

    assert_true(lsblk_format_size(32ULL * 1024 * 1024, true, out, sizeof(out)) > 0);
    assert_true(strcmp(out, "33554432") == 0);
}

static void test_lsblk_parse_and_render(void)
{
    struct procfs_block_entry b_entries[3] = {
        { .name = "sda",  .parent = "",    .sector_count = 409600, .sector_size = 512, .is_partition = 0, .ro = 0, .present = 1 },
        { .name = "sda1", .parent = "sda", .sector_count = 65536,  .sector_size = 512, .is_partition = 1, .ro = 0, .present = 1 },
        { .name = "sda2", .parent = "sda", .sector_count = 327680, .sector_size = 512, .is_partition = 1, .ro = 0, .present = 1 },
    };
    struct procfs_mount_entry m_entries[3] = {
        { .source = "procfs",    .target = "/proc", .fstype = "procfs", .flags = 0 },
        { .source = "/dev/sda2", .target = "/",     .fstype = "ext2",   .flags = 0 },
        { .source = "/dev/sda1", .target = "/boot", .fstype = "fat32",  .flags = 0 },
    };

    char blk_text[512], mnt_text[512];
    assert_true(procfs_fmt_block(b_entries, 3, blk_text, sizeof(blk_text)) > 0);
    assert_true(procfs_fmt_mounts(m_entries, 3, mnt_text, sizeof(mnt_text)) > 0);

    struct lsblk_dev devs[LSBLK_MAX_DEVS];
    int ndevs = lsblk_parse_block_text(blk_text, devs, LSBLK_MAX_DEVS);
    assert_eq(ndevs, 3);

    struct lsblk_mount mounts[LSBLK_MAX_MOUNTS];
    int nmounts = lsblk_parse_mounts_text(mnt_text, mounts, LSBLK_MAX_MOUNTS);
    assert_eq(nmounts, 2);

    attach_mounts(devs, (size_t)ndevs, mounts, (size_t)nmounts);
    assert_true(strcmp(devs[1].mountpoint, "/boot") == 0);
    assert_true(strcmp(devs[1].fstype, "fat32") == 0);
    assert_true(strcmp(devs[2].mountpoint, "/") == 0);
    assert_true(strcmp(devs[2].fstype, "ext2") == 0);

    struct lsblk_opts opts;
    memset(&opts, 0, sizeof(opts));
    opts.ascii = true;
    opts.cols[0] = COL_NAME;
    opts.cols[1] = COL_SIZE;
    opts.cols[2] = COL_RO;
    opts.cols[3] = COL_TYPE;
    opts.cols[4] = COL_MOUNTPOINT;
    opts.ncol = 5;

    char render_buf[1024];
    assert_eq(lsblk_render_buf(devs, (size_t)ndevs, &opts, render_buf, sizeof(render_buf)), 0);

    assert_true(strstr(render_buf, "NAME") != NULL);
    assert_true(strstr(render_buf, "sda ") != NULL);
    assert_true(strstr(render_buf, "|-sda1") != NULL);
    assert_true(strstr(render_buf, "`-sda2") != NULL);
    assert_true(strstr(render_buf, "/boot") != NULL);
}

int main(void)
{
    TEST_SUITE("lsblk");
    test_procfs_fmt_block_basic();
    test_procfs_fmt_mounts_basic();
    test_lsblk_size_formatting();
    test_lsblk_parse_and_render();

    printf("\ntest_lsblk: %d total, %d passed, %d failed\n",
           __test_stats.total, __test_stats.passed, __test_stats.failed);
    return __test_stats.failed ? 1 : 0;
}
