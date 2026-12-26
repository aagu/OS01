/* @os01-test
 * id: test_ext2_bcache_suite
 * layer: host
 * subsystem: fs
 * timing: strict
 * tier: pr
 * link: ext2-crash
 * scenarios: [fs.ext2.bcache_chain, fs.ext2.crash_consistency]
 */
/* Aggregated ext2 + bcache + crash-consistency host suite
 * (consolidates test_ext2_bcache_chain and test_ext2_crash_consistency). */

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
#include <uapi/mount.h>

#include "vfs_ram_disk.h"
#include "crash_disk.h"
#include "ext2_fsck_checker.h"
#include "ext2_offline.h"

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

/* ==== Section 1: test_ext2_bcache_chain.c ==== */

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

static bool s_fail_chain_writes = false;

static int chain_disk_write(block_device_t *dev, uint64_t lba, uint32_t count, const void *buf)
{
    if (s_fail_chain_writes)
        return -EIO;
    return ram_disk_write(dev, lba, count, buf);
}

static const struct block_device_ops s_chain_disk_ops = {
    .read  = chain_disk_read,
    .write = chain_disk_write,
};

static block_device_t *s_chain_dev = NULL;

static void reset_chain_stack_ro(bool reformat, uint8_t read_only)
{
    s_inject_read_lba = UINT64_MAX;
    s_injected_hits = 0;
    s_fail_chain_writes = false;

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
        .read_only    = read_only,
    };

    s_chain_dev = NULL;
    assert_eq(0, block_device_register(&desc, &s_chain_dev));
    assert_true(s_chain_dev != NULL);
    assert_eq(0, vfs_mount_fs("ext2", "/", s_chain_dev, NULL));
}

static void reset_chain_stack(bool reformat)
{
    reset_chain_stack_ro(reformat, 0);
}

/* 14 * 4096 = 57344 bytes: crosses the 12-block (49152 B) direct limit
 * into single-indirect blocks, while fitting in the 55 free blocks of
 * format_mock_ext2_disk(). */
#define TEST_FILE_SIZE (14u * 4096u)

static void chain_fill_pattern(uint8_t *buf, size_t len)
{
    for (size_t i = 0; i < len; i++)
        buf[i] = (uint8_t)((i * 37u + (i >> 8)) & 0xFFu);
}

static void test_ext2_bcache_write_sync_remount_past_direct(void)
{
    uint8_t *expected = (uint8_t *)malloc(TEST_FILE_SIZE);
    uint8_t *actual   = (uint8_t *)malloc(TEST_FILE_SIZE);
    assert_true(expected != NULL && actual != NULL);
    chain_fill_pattern(expected, TEST_FILE_SIZE);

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
    chain_fill_pattern(expected, TEST_FILE_SIZE);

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


/* ==== Section 2: test_ext2_crash_consistency.c ==== */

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
        printf("CLEAN CHECK FAILED: t1=%u t2=%u leaked_ino=%u leaked_blk=%u err=%s\n",
                rep.tier1_errors, rep.tier2_errors,
                rep.leaked_inodes, rep.leaked_blocks, rep.first_err);
    }
    assert_eq(0, rc);
    assert_eq(1, rep.ok);
    assert_eq(0u, rep.tier1_errors);
    assert_eq(0u, rep.tier2_errors);
}

static void assert_strict_image(const uint8_t *img, size_t bytes)
{
    assert_clean_image(img, bytes);
    int orc = ext2_offline_check(img, bytes);
    if (orc != 0) {
        fprintf(stderr, "STRICT e2fsck FAILED: rc=%d bytes=%zu\n", orc, bytes);
    }
    assert_eq(0, orc);
}

#define M4_SHUFFLE_SEED 0x0301ULL

typedef struct {
    crash_span_t *spans;
    size_t        n;
} m4_script_t;

typedef struct {
    uint64_t lba;
    uint32_t seq;
    uint32_t sec;
    uint32_t order_idx;
} m4_unit_t;

static int cmp_m4_unit_lba_asc(const void *a, const void *b)
{
    const m4_unit_t *ua = (const m4_unit_t *)a;
    const m4_unit_t *ub = (const m4_unit_t *)b;
    if (ua->lba != ub->lba)
        return ua->lba < ub->lba ? -1 : 1;
    if (ua->seq != ub->seq)
        return ua->seq < ub->seq ? -1 : 1;
    if (ua->sec != ub->sec)
        return ua->sec < ub->sec ? -1 : 1;
    return 0;
}

static int cmp_m4_unit_lba_desc(const void *a, const void *b)
{
    const m4_unit_t *ua = (const m4_unit_t *)a;
    const m4_unit_t *ub = (const m4_unit_t *)b;
    if (ua->lba != ub->lba)
        return ua->lba > ub->lba ? -1 : 1;
    if (ua->seq != ub->seq)
        return ua->seq < ub->seq ? -1 : 1;
    if (ua->sec != ub->sec)
        return ua->sec < ub->sec ? -1 : 1;
    return 0;
}

static uint64_t m4_rng_next(uint64_t *state)
{
    uint64_t z = (*state += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
}

static int m4_script_at(const crash_disk_t *cd, uint32_t cut, unsigned id,
                        m4_script_t *script)
{
    if (!cd || !script || cut > cd->entry_count)
        return -EINVAL;
    script->spans = NULL;
    script->n = 0;

    if (id == 0u)
        return 1;

    uint32_t committed_end = 0;
    for (uint32_t i = 0; i < cut; i++) {
        if (cd->entries[i].kind == CRASH_OP_FLUSH)
            committed_end = i + 1u;
    }

    size_t unit_count = 0;
    uint32_t first_write_seq = UINT32_MAX;
    uint32_t last_write_seq = 0;
    for (uint32_t i = committed_end; i < cut; i++) {
        const crash_log_entry_t *e = &cd->entries[i];
        if (e->kind == CRASH_OP_WRITE && e->count > 0) {
            if (first_write_seq == UINT32_MAX)
                first_write_seq = i;
            last_write_seq = i;
            unit_count += e->count;
        }
    }
    if (unit_count == 0)
        return 0;

    m4_unit_t *units = (m4_unit_t *)malloc(unit_count * sizeof(m4_unit_t));
    if (!units)
        return -ENOMEM;

    size_t u = 0;
    for (uint32_t i = committed_end; i < cut; i++) {
        const crash_log_entry_t *e = &cd->entries[i];
        if (e->kind != CRASH_OP_WRITE)
            continue;
        for (uint32_t s = 0; s < e->count; s++) {
            units[u].lba = e->lba + s;
            units[u].seq = i;
            units[u].sec = s;
            units[u].order_idx = (uint32_t)u;
            u++;
        }
    }

    if (id == 1u) {
        /* All units in commit order */
        crash_span_t *sp = (crash_span_t *)malloc(unit_count * sizeof(crash_span_t));
        if (!sp) { free(units); return -ENOMEM; }
        for (size_t i = 0; i < unit_count; i++) {
            sp[i].seq = units[i].seq;
            sp[i].first = units[i].sec;
            sp[i].count = 1u;
        }
        script->spans = sp;
        script->n = unit_count;
        free(units);
        return 1;
    }

    if (id == 2u) {
        /* Reverse by LBA, keeping same-LBA seq ascending */
        qsort(units, unit_count, sizeof(m4_unit_t), cmp_m4_unit_lba_desc);
        crash_span_t *sp = (crash_span_t *)malloc(unit_count * sizeof(crash_span_t));
        if (!sp) { free(units); return -ENOMEM; }
        for (size_t i = 0; i < unit_count; i++) {
            sp[i].seq = units[i].seq;
            sp[i].first = units[i].sec;
            sp[i].count = 1u;
        }
        script->spans = sp;
        script->n = unit_count;
        free(units);
        return 1;
    }

    if (id == 3u || id == 4u) {
        /* Odd (id==3) or even (id==4) indices in commit order */
        size_t want_mod = (id == 3u) ? 1u : 0u;
        size_t cnt = 0;
        for (size_t i = 0; i < unit_count; i++) {
            if ((i & 1u) == want_mod)
                cnt++;
        }
        crash_span_t *sp = cnt ? (crash_span_t *)malloc(cnt * sizeof(crash_span_t)) : NULL;
        if (cnt && !sp) { free(units); return -ENOMEM; }
        size_t k = 0;
        for (size_t i = 0; i < unit_count; i++) {
            if ((i & 1u) == want_mod) {
                sp[k].seq = units[i].seq;
                sp[k].first = units[i].sec;
                sp[k].count = 1u;
                k++;
            }
        }
        script->spans = sp;
        script->n = cnt;
        free(units);
        return 1;
    }

    if (id == 5u || id == 6u) {
        /* First write only (id==5) or last write only (id==6) */
        uint32_t target_seq = (id == 5u) ? first_write_seq : last_write_seq;
        size_t cnt = 0;
        for (size_t i = 0; i < unit_count; i++) {
            if (units[i].seq == target_seq)
                cnt++;
        }
        crash_span_t *sp = (crash_span_t *)malloc(cnt * sizeof(crash_span_t));
        if (!sp) { free(units); return -ENOMEM; }
        size_t k = 0;
        for (size_t i = 0; i < unit_count; i++) {
            if (units[i].seq == target_seq) {
                sp[k].seq = units[i].seq;
                sp[k].first = units[i].sec;
                sp[k].count = 1u;
                k++;
            }
        }
        script->spans = sp;
        script->n = cnt;
        free(units);
        return 1;
    }

    if (id == 7u) {
        /* Deterministic Fisher-Yates shuffle by LBA groups with seed 0x0301 */
        qsort(units, unit_count, sizeof(m4_unit_t), cmp_m4_unit_lba_asc);
        size_t *grp_start = (size_t *)malloc(unit_count * sizeof(size_t));
        size_t *grp_len = (size_t *)malloc(unit_count * sizeof(size_t));
        size_t *perm = (size_t *)malloc(unit_count * sizeof(size_t));
        crash_span_t *sp = (crash_span_t *)malloc(unit_count * sizeof(crash_span_t));
        if (!grp_start || !grp_len || !perm || !sp) {
            free(grp_start); free(grp_len); free(perm); free(sp); free(units);
            return -ENOMEM;
        }
        size_t ng = 0;
        for (size_t i = 0; i < unit_count; ) {
            size_t j = i + 1u;
            while (j < unit_count && units[j].lba == units[i].lba)
                j++;
            grp_start[ng] = i;
            grp_len[ng] = j - i;
            perm[ng] = ng;
            ng++;
            i = j;
        }
        uint64_t rng = M4_SHUFFLE_SEED;
        if (ng > 1u) {
            for (size_t i = ng - 1u; i > 0u; i--) {
                size_t j = (size_t)(m4_rng_next(&rng) % (i + 1u));
                size_t tmp = perm[i];
                perm[i] = perm[j];
                perm[j] = tmp;
            }
        }
        size_t k = 0;
        for (size_t gi = 0; gi < ng; gi++) {
            size_t g = perm[gi];
            for (size_t m = 0; m < grp_len[g]; m++) {
                const m4_unit_t *mu = &units[grp_start[g] + m];
                sp[k].seq = mu->seq;
                sp[k].first = mu->sec;
                sp[k].count = 1u;
                k++;
            }
        }
        script->spans = sp;
        script->n = unit_count;
        free(grp_start); free(grp_len); free(perm); free(units);
        return 1;
    }

    /* id >= 8: single changed sector scripts in LBA ascending order */
    uint8_t *committed = (uint8_t *)malloc(cd->img_bytes);
    if (!committed) {
        free(units);
        return -ENOMEM;
    }
    int rrc = crash_disk_replay(cd, cut, NULL, 0, committed, cd->img_bytes);
    if (rrc != 0) {
        free(committed);
        free(units);
        return rrc;
    }

    qsort(units, unit_count, sizeof(m4_unit_t), cmp_m4_unit_lba_asc);
    unsigned want_idx = id - 8u;
    unsigned found_idx = 0;
    for (size_t i = 0; i < unit_count; i++) {
        const crash_log_entry_t *e = &cd->entries[units[i].seq];
        size_t data_off = (size_t)e->data_off + (size_t)units[i].sec * CRASH_DISK_SECTOR_SIZE;
        size_t img_off = (size_t)units[i].lba * CRASH_DISK_SECTOR_SIZE;
        if (memcmp(committed + img_off, cd->data_arena + data_off,
                   CRASH_DISK_SECTOR_SIZE) == 0) {
            continue;
        }
        if (found_idx == want_idx) {
            crash_span_t *sp = (crash_span_t *)malloc(sizeof(crash_span_t));
            free(committed);
            if (!sp) {
                free(units);
                return -ENOMEM;
            }
            sp[0].seq = units[i].seq;
            sp[0].first = units[i].sec;
            sp[0].count = 1u;
            script->spans = sp;
            script->n = 1u;
            free(units);
            return 1;
        }
        found_idx++;
    }

    free(committed);
    free(units);
    return 0;
}

static bool m4_image_is_prefix(const crash_disk_t *cd, uint32_t cut,
                               uint32_t committed_end,
                               const uint8_t *img, uint8_t *prefix_buf)
{
    int rc = crash_disk_replay(cd, cut, NULL, 0, prefix_buf, cd->img_bytes);
    if (rc != 0)
        return false;
    if (memcmp(img, prefix_buf, cd->img_bytes) == 0)
        return true;

    for (uint32_t i = committed_end; i < cut; i++) {
        const crash_log_entry_t *e = &cd->entries[i];
        if (e->kind != CRASH_OP_WRITE)
            continue;
        for (uint32_t s = 0; s < e->count; s++) {
            size_t dst_off = (size_t)(e->lba + s) * CRASH_DISK_SECTOR_SIZE;
            size_t src_off = (size_t)e->data_off + (size_t)s * CRASH_DISK_SECTOR_SIZE;
            memcpy(prefix_buf + dst_off, cd->data_arena + src_off, CRASH_DISK_SECTOR_SIZE);
            if (memcmp(img, prefix_buf, cd->img_bytes) == 0)
                return true;
        }
    }
    return false;
}

static void verify_m4_cuts(const crash_disk_t *cd, const char *name,
                           uint32_t max_inodes, uint32_t max_blocks)
{
    uint8_t *img = (uint8_t *)malloc(cd->img_bytes);
    uint8_t *prefix_buf = (uint8_t *)malloc(cd->img_bytes);
    assert_true(img != NULL && prefix_buf != NULL);

    uint32_t slices = 0;
    uint32_t non_prefix = 0;
    uint32_t tier2_slices = 0;
    uint32_t max_tier2 = 0;
    uint32_t committed_end = 0;

    for (uint32_t cut = 1u; cut <= cd->entry_count; cut++) {
        if (cd->entries[cut - 1u].kind == CRASH_OP_FLUSH)
            committed_end = cut;

        for (unsigned id = 0u; ; id++) {
            m4_script_t script;
            int src = m4_script_at(cd, cut, id, &script);
            assert_true(src >= 0);
            if (src == 0)
                break;

            int rrc = crash_disk_replay(cd, cut, script.spans, script.n,
                                        img, cd->img_bytes);
            assert_eq(0, rrc);

            ext2_check_report_t rep;
            int crc = ext2_check_image(img, cd->img_bytes, EXT2_CHK_CRASH,
                                       max_inodes, max_blocks, &rep);
            if (crc != 0 || rep.tier1_errors != 0u) {
                fprintf(stderr,
                        "[%s] M4 CUT FAILED: cut=%u epoch=%u id=%u n=%zu seed=0x%llx "
                        "t1=%u leaked_ino=%u leaked_blk=%u err=%s\n",
                        name, cut,
                        cut > 0 ? cd->entries[cut - 1u].epoch : 0u,
                        id, script.n, (unsigned long long)M4_SHUFFLE_SEED,
                        rep.tier1_errors, rep.leaked_inodes, rep.leaked_blocks,
                        rep.first_err);
            }
            assert_eq(0, crc);
            assert_eq(0u, rep.tier1_errors);

            ext2_check_report_t clean_rep;
            if (ext2_check_image(img, cd->img_bytes, EXT2_CHK_CLEAN,
                                 0u, 0u, &clean_rep) != 0) {
                tier2_slices++;
                if (clean_rep.tier2_errors > max_tier2)
                    max_tier2 = clean_rep.tier2_errors;
            }

            if (cut > committed_end &&
                !m4_image_is_prefix(cd, cut, committed_end, img, prefix_buf)) {
                non_prefix++;
            }

            free(script.spans);
            slices++;
        }
    }

    printf("[m4] workload=%s slices=%u non_prefix=%u tier2_slices=%u max_tier2=%u\n",
           name, slices, non_prefix, tier2_slices, max_tier2);
    assert_true(slices > 0u);
    assert_true(non_prefix > 0u);

    free(prefix_buf);
    free(img);
}

typedef struct {
    const char *test_name;
    uint32_t    max_leaked_inodes;
    uint32_t    max_leaked_blocks;
    bool        remount_sample;
    uint32_t    checked;
    uint32_t    remounted;
} crash_verify_ctx_t;

static int crash_verify_cb(const uint8_t *img,
                           size_t img_bytes,
                           const crash_point_info_t *info,
                           void *ctx)
{
    crash_verify_ctx_t *v = (crash_verify_ctx_t *)ctx;
    ext2_check_report_t rep;
    int rc = ext2_check_image(img, img_bytes, EXT2_CHK_CRASH,
                              v->max_leaked_inodes, v->max_leaked_blocks, &rep);
    if (rc != 0) {
        fprintf(stderr,
                "[%s] CRASH CUT FAILED: model=%u label=%s widx=%u split=%u epoch=%u sample=%u "
                "t1=%u leaked_ino=%u leaked_blk=%u err=%s\n",
                v->test_name, info->model, info->label ? info->label : "?",
                info->write_index, info->split_sec, info->epoch, info->sample_id,
                rep.tier1_errors, rep.leaked_inodes, rep.leaked_blocks, rep.first_err);
        return -1;
    }

    if (v->remount_sample &&
        (info->model == CRASH_MODEL_M1_PREFIX ||
         (info->model == CRASH_MODEL_M3_REORDER && info->sample_id == 0))) {
        uint32_t files = 0, dirs = 0;
        char err_buf[192];
        int rrc = ext2_check_remount_and_walk(img, img_bytes, &files, &dirs,
                                              err_buf, sizeof(err_buf));
        if (rrc != 0) {
            fprintf(stderr,
                    "[%s] CRASH REMOUNT FAILED: model=%u label=%s widx=%u epoch=%u err=%s\n",
                    v->test_name, info->model, info->label ? info->label : "?",
                    info->write_index, info->epoch, err_buf);
            return -1;
        }
        v->remounted++;
    }

    v->checked++;
    return 0;
}

static uint32_t verify_crash_cuts(const crash_disk_t *cd,
                                  const char *test_name,
                                  uint32_t model_flags,
                                  uint64_t seed,
                                  uint32_t max_leaked_inodes,
                                  uint32_t max_leaked_blocks,
                                  bool remount_sample)
{
    crash_verify_ctx_t v;
    memset(&v, 0, sizeof(v));
    v.test_name = test_name;
    v.max_leaked_inodes = max_leaked_inodes;
    v.max_leaked_blocks = max_leaked_blocks;
    v.remount_sample = remount_sample;

    int rc = crash_disk_foreach_crash_image(cd, model_flags, seed, crash_verify_cb, &v);
    assert_true(rc >= 0);
    assert_true(v.checked > 0u);
    verify_m4_cuts(cd, test_name, max_leaked_inodes, max_leaked_blocks);
    return v.checked;
}

static void fill_pattern(uint8_t *buf, size_t len, uint8_t seed)
{
    for (size_t i = 0; i < len; i++) {
        buf[i] = (uint8_t)((seed + i * 31u) & 0xFFu);
    }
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

/* ── Phase 3 Test 1: create + write + unlink ───────────────────── */

static void test_crash_create_and_unlink(void)
{
    crash_disk_t cd;
    assert_eq(0, crash_disk_init(&cd, 64u * 8u));
    assert_eq(0, crash_disk_format_ext2_1g(&cd));

    block_device_t *dev = mount_crash_disk(&cd);
    crash_disk_begin_record(&cd);

    uint8_t buf[4096];
    fill_pattern(buf, sizeof(buf), 0x21u);

    vfs_node_t *f1 = NULL;
    assert_eq(0, vfs_create_file("/f1", "/", &f1));
    assert_eq(512, vfs_write(f1, 0, 512, buf));
    vfs_node_put(f1);

    vfs_node_t *f2 = NULL;
    assert_eq(0, vfs_create_file("/f2", "/", &f2));
    assert_eq(4096, vfs_write(f2, 0, 4096, buf));
    vfs_node_put(f2);

    assert_eq(0, vfs_unlink("/f1", "/"));
    assert_eq(0, block_device_flush(dev));

    crash_disk_stop_record(&cd);
    unmount_crash_disk();

    assert_true(crash_disk_flush_count(&cd) >= 3u);
    verify_crash_cuts(&cd, "create_and_unlink", CRASH_MODEL_ALL, 0x1001ULL, 2u, 4u, false);
    assert_clean_image(cd.live_img, cd.img_bytes);

    uint32_t files = 0, dirs = 0;
    char err_buf[192];
    assert_eq(0, ext2_check_remount_and_walk(cd.live_img, cd.img_bytes,
                                             &files, &dirs, err_buf, sizeof(err_buf)));
    assert_eq(1u, files);
    assert_eq(1u, dirs);

    crash_disk_destroy(&cd);
}

/* ── Phase 3 Test 2: mkdir + nested create/unlink + rmdir ──────── */

static void test_crash_mkdir_and_rmdir(void)
{
    crash_disk_t cd;
    assert_eq(0, crash_disk_init(&cd, 64u * 8u));
    assert_eq(0, crash_disk_format_ext2_1g(&cd));

    block_device_t *dev = mount_crash_disk(&cd);
    crash_disk_begin_record(&cd);

    assert_eq(0, vfs_mkdir("/d1", "/"));
    assert_eq(0, vfs_mkdir("/d1/sub", "/"));

    vfs_node_t *fx = NULL;
    assert_eq(0, vfs_create_file("/d1/sub/x", "/", &fx));
    char payload[] = "nested-data";
    assert_eq((int)sizeof(payload), vfs_write(fx, 0, sizeof(payload), payload));
    vfs_node_put(fx);

    assert_eq(0, vfs_unlink("/d1/sub/x", "/"));
    assert_eq(0, vfs_rmdir("/d1/sub", "/"));
    assert_eq(0, vfs_rmdir("/d1", "/"));
    assert_eq(0, block_device_flush(dev));

    crash_disk_stop_record(&cd);
    unmount_crash_disk();

    verify_crash_cuts(&cd, "mkdir_and_rmdir", CRASH_MODEL_ALL, 0x1002ULL, 3u, 6u, false);
    assert_clean_image(cd.live_img, cd.img_bytes);

    uint32_t files = 0, dirs = 0;
    char err_buf[192];
    assert_eq(0, ext2_check_remount_and_walk(cd.live_img, cd.img_bytes,
                                             &files, &dirs, err_buf, sizeof(err_buf)));
    assert_eq(0u, files);
    assert_eq(1u, dirs);

    crash_disk_destroy(&cd);
}

/* ── Phase 3 Test 3: fast + long symlink + unlink ──────────────── */

static void test_crash_symlink_fast_and_long(void)
{
    crash_disk_t cd;
    assert_eq(0, crash_disk_init(&cd, 64u * 8u));
    assert_eq(0, crash_disk_format_ext2_1g(&cd));

    block_device_t *dev = mount_crash_disk(&cd);
    crash_disk_begin_record(&cd);

    const char *short_target = "/target/short";
    const char *long_target =
        "/very/long/symlink/target/path/that/exceeds/sixty/bytes/and/allocates/a/data/block/for/real";
    assert_true(strlen(long_target) >= 60u);

    assert_eq(0, vfs_symlink(short_target, "/sym_fast", "/"));
    assert_eq(0, vfs_symlink(long_target, "/sym_long", "/"));
    assert_eq(0, vfs_unlink("/sym_long", "/"));
    assert_eq(0, block_device_flush(dev));

    crash_disk_stop_record(&cd);
    unmount_crash_disk();

    verify_crash_cuts(&cd, "symlink_fast_and_long", CRASH_MODEL_ALL, 0x1003ULL, 2u, 4u, false);
    assert_clean_image(cd.live_img, cd.img_bytes);

    uint32_t files = 0, dirs = 0;
    char err_buf[192];
    assert_eq(0, ext2_check_remount_and_walk(cd.live_img, cd.img_bytes,
                                             &files, &dirs, err_buf, sizeof(err_buf)));
    assert_eq(1u, files);
    assert_eq(1u, dirs);

    crash_disk_destroy(&cd);
}

/* ── Phase 3 Test 4: write past direct -> indirect + truncate ──── */

static void test_crash_write_past_direct_and_truncate(void)
{
    crash_disk_t cd;
    assert_eq(0, crash_disk_init(&cd, 64u * 8u));
    assert_eq(0, crash_disk_format_ext2_1g(&cd));

    block_device_t *dev = mount_crash_disk(&cd);
    vfs_node_t *f = NULL;
    assert_eq(0, vfs_create_file("/big", "/", &f));
    assert_eq(0, block_device_flush(dev));

    crash_disk_begin_record(&cd);

    /* Allocate 13 blocks (0..12: crosses direct -> single-indirect) */
    uint8_t *buf13 = (uint8_t *)malloc(13u * 4096u);
    assert_true(buf13 != NULL);
    fill_pattern(buf13, 13u * 4096u, 0x44u);
    assert_eq((int)(13u * 4096u), vfs_write(f, 0, 13u * 4096u, buf13));

    /* Append 1 more block into the already-live single-indirect table */
    uint8_t blk13[4096];
    fill_pattern(blk13, sizeof(blk13), 0x88u);
    assert_eq(4096, vfs_write(f, 13u * 4096u, 4096u, blk13));

    /* Non-allocating overwrite of block 0 must issue 0 extra barriers */
    uint32_t flushes_before_overwrite = crash_disk_flush_count(&cd);
    fill_pattern(blk13, sizeof(blk13), 0x99u);
    assert_eq(4096, vfs_write(f, 0, 4096u, blk13));
    assert_eq(flushes_before_overwrite, crash_disk_flush_count(&cd));

    /* Shrink across indirect boundary to 3 blocks, then to 0 */
    assert_eq(0, vfs_truncate(f, 3u * 4096u));
    assert_eq(0, vfs_truncate(f, 0u));

    vfs_node_put(f);
    free(buf13);
    assert_eq(0, block_device_flush(dev));

    crash_disk_stop_record(&cd);
    unmount_crash_disk();

    verify_crash_cuts(&cd, "write_past_direct_and_truncate", CRASH_MODEL_ALL,
                      0x1004ULL, 1u, 20u, false);
    assert_clean_image(cd.live_img, cd.img_bytes);

    uint32_t files = 0, dirs = 0;
    char err_buf[192];
    assert_eq(0, ext2_check_remount_and_walk(cd.live_img, cd.img_bytes,
                                             &files, &dirs, err_buf, sizeof(err_buf)));
    assert_eq(1u, files);
    assert_eq(1u, dirs);

    crash_disk_destroy(&cd);
}

/* ── Phase 3 Test 5: rename new + cross-512B-sector reg<->sym ──── */

static void test_crash_rename_new_and_overwrite_file(void)
{
    crash_disk_t cd;
    assert_eq(0, crash_disk_init(&cd, 128u * 8u));
    assert_eq(0, crash_disk_format_ext2_2g(&cd));

    block_device_t *dev = mount_crash_disk(&cd);

    /*
     * Construct root directory layout so /dst starts at byte offset 508:
     *   "." (12B) + ".." (12B) = 24B
     *   14 entries of 32B (21-char name: (8+21+3)&~3 = 32) = 448B -> 472B
     *    1 entry  of 36B (25-char name: (8+25+3)&~3 = 36) =  36B -> 508B
     */
    for (int i = 0; i < 14; i++) {
        char path[40];
        snprintf(path, sizeof(path), "/pad_%02d_xxxxxxxxxxxxxx", i);
        assert_eq(21u, strlen(path + 1));
        vfs_node_t *p = NULL;
        assert_eq(0, vfs_create_file(path, "/", &p));
        vfs_node_put(p);
    }
    {
        const char *p14 = "/pad_14_xxxxxxxxxxxxxxxxxx";
        assert_eq(25u, strlen(p14 + 1));
        vfs_node_t *p = NULL;
        assert_eq(0, vfs_create_file(p14, "/", &p));
        vfs_node_put(p);
    }

    /* /dst now lives at offset 508 (inode in sector 0, file_type in sector 1) */
    vfs_node_t *dst = NULL;
    assert_eq(0, vfs_create_file("/dst", "/", &dst));
    char dst_data[] = "original-dst-payload";
    assert_eq((int)sizeof(dst_data), vfs_write(dst, 0, sizeof(dst_data), dst_data));
    vfs_node_put(dst);

    vfs_node_t *src_reg = NULL;
    assert_eq(0, vfs_create_file("/src_reg", "/", &src_reg));
    char src_data[] = "replacement-reg-payload";
    assert_eq((int)sizeof(src_data), vfs_write(src_reg, 0, sizeof(src_data), src_data));
    vfs_node_put(src_reg);

    assert_eq(0, vfs_symlink("/sym/target", "/src_sym", "/"));
    assert_eq(0, block_device_flush(dev));

    /* Confirm /dst is indeed placed at byte offset 508 in root dir block 0 */
    const ext2_inode_t *root_ino =
        (const ext2_inode_t *)(cd.live_img + 4u * 4096u + (EXT2_ROOT_INO - 1u) * 128u);
    const uint8_t *root_blk = cd.live_img + (size_t)root_ino->i_block[0] * 4096u;
    const ext2_dirent_t *dst_de = (const ext2_dirent_t *)(root_blk + 508u);
    assert_eq(3u, dst_de->name_len);
    assert_true(memcmp(dst_de->name, "dst", 3u) == 0);

    crash_disk_begin_record(&cd);

    /* 1. Non-overwrite rename */
    assert_eq(0, vfs_rename("/src_reg", "/new_reg", "/"));
    /* 2. Overwrite regular file at offset 508 with symlink (3-step FT_UNKNOWN) */
    assert_eq(0, vfs_rename("/src_sym", "/dst", "/"));
    /* 3. Overwrite symlink at offset 508 back with regular file (3-step FT_UNKNOWN) */
    assert_eq(0, vfs_rename("/new_reg", "/dst", "/"));

    assert_eq(0, block_device_flush(dev));
    crash_disk_stop_record(&cd);
    unmount_crash_disk();

    verify_crash_cuts(&cd, "rename_new_and_overwrite_file", CRASH_MODEL_ALL,
                      0x1005ULL, 4u, 8u, false);
    assert_clean_image(cd.live_img, cd.img_bytes);

    uint32_t files = 0, dirs = 0;
    char err_buf[192];
    assert_eq(0, ext2_check_remount_and_walk(cd.live_img, cd.img_bytes,
                                             &files, &dirs, err_buf, sizeof(err_buf)));
    assert_eq(16u, files);
    assert_eq(1u, dirs);

    crash_disk_destroy(&cd);
}

/* ── Phase 3 Test 6: dir rename + overwrite empty dir + POSIX ──── */

static void test_crash_rename_dir_and_overwrite_empty_dir(void)
{
    crash_disk_t cd;
    assert_eq(0, crash_disk_init(&cd, 64u * 8u));
    assert_eq(0, crash_disk_format_ext2_1g(&cd));

    block_device_t *dev = mount_crash_disk(&cd);

    assert_eq(0, vfs_mkdir("/p1", "/"));
    assert_eq(0, vfs_mkdir("/p2", "/"));
    assert_eq(0, vfs_mkdir("/p1/dir_a", "/"));
    vfs_node_t *f = NULL;
    assert_eq(0, vfs_create_file("/p1/dir_a/inside", "/", &f));
    assert_eq(4, vfs_write(f, 0, 4, "data"));
    vfs_node_put(f);

    assert_eq(0, vfs_mkdir("/p2/empty_dst", "/"));
    assert_eq(0, vfs_mkdir("/p2/nonempty_dst", "/"));
    vfs_node_t *k = NULL;
    assert_eq(0, vfs_create_file("/p2/nonempty_dst/keep", "/", &k));
    vfs_node_put(k);

    vfs_node_t *r = NULL;
    assert_eq(0, vfs_create_file("/regfile", "/", &r));
    vfs_node_put(r);
    assert_eq(0, block_device_flush(dev));

    /* Verify POSIX error semantics before crash recording */
    assert_eq(-ENOTDIR, vfs_rename("/p1/dir_a", "/regfile", "/"));
    assert_eq(-EISDIR, vfs_rename("/regfile", "/p2/empty_dst", "/"));
    assert_eq(-ENOTEMPTY, vfs_rename("/p1/dir_a", "/p2/nonempty_dst", "/"));

    crash_disk_begin_record(&cd);

    /* Same-directory rename */
    assert_eq(0, vfs_rename("/p1/dir_a", "/p1/dir_b", "/"));
    /* Cross-directory move (updates .. and parent i_links_count) */
    assert_eq(0, vfs_rename("/p1/dir_b", "/p2/dir_moved", "/"));
    /* Overwrite empty directory */
    assert_eq(0, vfs_rename("/p2/dir_moved", "/p2/empty_dst", "/"));

    assert_eq(0, block_device_flush(dev));
    crash_disk_stop_record(&cd);
    unmount_crash_disk();

    verify_crash_cuts(&cd, "rename_dir_and_overwrite_empty_dir", CRASH_MODEL_ALL,
                      0x1006ULL, 3u, 6u, false);
    assert_clean_image(cd.live_img, cd.img_bytes);

    uint32_t files = 0, dirs = 0;
    char err_buf[192];
    assert_eq(0, ext2_check_remount_and_walk(cd.live_img, cd.img_bytes,
                                             &files, &dirs, err_buf, sizeof(err_buf)));
    assert_eq(3u, files);
    assert_eq(5u, dirs); /* /, /p1, /p2, /p2/empty_dst, /p2/nonempty_dst */

    crash_disk_destroy(&cd);
}

/* ── Phase 3 Test 7: dirent block growth & cross-sector split ──── */

static void test_crash_dirent_growth_and_cross_sector_split(void)
{
    crash_disk_t cd;
    assert_eq(0, crash_disk_init(&cd, 128u * 8u));
    assert_eq(0, crash_disk_format_ext2_2g(&cd));

    block_device_t *dev = mount_crash_disk(&cd);
    assert_eq(0, vfs_mkdir("/bigdir", "/"));
    assert_eq(0, block_device_flush(dev));

    crash_disk_begin_record(&cd);

    /*
     * 200-byte filenames give rec_len = 208B.
     * 22 entries -> 24 + 22*208 = 4600B > 4096B -> forces phys==0 growth to
     * block 1, and multiple entries straddle 512B sector boundaries.
     */
    char path[240];
    for (int i = 0; i < 22; i++) {
        char name[205];
        memset(name, 'a' + (i % 26), 200);
        name[0] = (char)('0' + (i / 10));
        name[1] = (char)('0' + (i % 10));
        name[200] = '\0';
        snprintf(path, sizeof(path), "/bigdir/%s", name);
        vfs_node_t *f = NULL;
        assert_eq(0, vfs_create_file(path, "/", &f));
        vfs_node_put(f);
    }

    /* Delete entry #2 (offset 24 + 2*208 = 440..648, straddles sector 0|1) */
    {
        char name[205];
        memset(name, 'c', 200);
        name[0] = '0';
        name[1] = '2';
        name[200] = '\0';
        snprintf(path, sizeof(path), "/bigdir/%s", name);
        assert_eq(0, vfs_unlink(path, "/"));
    }

    /* Re-create a new entry that reuses the freed cross-sector slot */
    {
        char name[205];
        memset(name, 'z', 180);
        name[0] = '9';
        name[1] = '9';
        name[180] = '\0';
        snprintf(path, sizeof(path), "/bigdir/%s", name);
        vfs_node_t *f = NULL;
        assert_eq(0, vfs_create_file(path, "/", &f));
        vfs_node_put(f);
    }

    assert_eq(0, block_device_flush(dev));
    crash_disk_stop_record(&cd);
    unmount_crash_disk();

    verify_crash_cuts(&cd, "dirent_growth_and_cross_sector_split", CRASH_MODEL_ALL,
                      0x1007ULL, 4u, 8u, false);
    assert_clean_image(cd.live_img, cd.img_bytes);

    uint32_t files = 0, dirs = 0;
    char err_buf[192];
    assert_eq(0, ext2_check_remount_and_walk(cd.live_img, cd.img_bytes,
                                             &files, &dirs, err_buf, sizeof(err_buf)));
    assert_eq(22u, files);
    assert_eq(2u, dirs);

    crash_disk_destroy(&cd);
}

/* ── Phase 3 Test 8: multi-group batch free & bg_used_dirs_count ─ */

static void test_crash_multigroup_batch_free_and_dirs(void)
{
    crash_disk_t cd;
    assert_eq(0, crash_disk_init(&cd, 128u * 8u));
    assert_eq(0, crash_disk_format_ext2_2g(&cd));

    block_device_t *dev = mount_crash_disk(&cd);

    /* Fill group 0 inodes (22 free inodes in group 0) so subsequent ops hit group 1 */
    for (int i = 0; i < 22; i++) {
        char path[32];
        snprintf(path, sizeof(path), "/g0_%02d", i);
        vfs_node_t *f = NULL;
        assert_eq(0, vfs_create_file(path, "/", &f));
        /* Allocate 2 blocks per file -> 44 blocks in group 0 */
        uint8_t b[8192];
        fill_pattern(b, sizeof(b), (uint8_t)i);
        assert_eq(8192, vfs_write(f, 0, sizeof(b), b));
        vfs_node_put(f);
    }
    assert_eq(0, block_device_flush(dev));

    crash_disk_begin_record(&cd);

    /* Directory created in group 1 */
    assert_eq(0, vfs_mkdir("/g1_dir", "/"));
    vfs_node_t *span = NULL;
    assert_eq(0, vfs_create_file("/g1_dir/span", "/", &span));
    assert_true(span->ino > 32u); /* Confirm inode is in group 1 */

    /* Write 16 blocks spanning group 0's remaining blocks and group 1 */
    uint8_t *big = (uint8_t *)malloc(16u * 4096u);
    assert_true(big != NULL);
    fill_pattern(big, 16u * 4096u, 0x5Au);
    assert_eq((int)(16u * 4096u), vfs_write(span, 0, 16u * 4096u, big));
    free(big);
    vfs_node_put(span);

    /* Unlink spanning file (triggers multi-group deferred free batch) and rmdir group-1 dir */
    assert_eq(0, vfs_unlink("/g1_dir/span", "/"));
    assert_eq(0, vfs_rmdir("/g1_dir", "/"));
    assert_eq(0, block_device_flush(dev));

    crash_disk_stop_record(&cd);
    unmount_crash_disk();

    verify_crash_cuts(&cd, "multigroup_batch_free_and_dirs", CRASH_MODEL_ALL,
                      0x1008ULL, 4u, 24u, false);
    assert_clean_image(cd.live_img, cd.img_bytes);

    uint32_t files = 0, dirs = 0;
    char err_buf[192];
    assert_eq(0, ext2_check_remount_and_walk(cd.live_img, cd.img_bytes,
                                             &files, &dirs, err_buf, sizeof(err_buf)));
    assert_eq(22u, files);
    assert_eq(1u, dirs);

    crash_disk_destroy(&cd);
}

/* ── Phase 3 Test 9: mixed workload + M1/M3 remount-and-walk ───── */

static void test_crash_mixed_workload_and_remount(void)
{
    crash_disk_t cd;
    assert_eq(0, crash_disk_init(&cd, 128u * 8u));
    assert_eq(0, crash_disk_format_ext2_2g(&cd));

    block_device_t *dev = mount_crash_disk(&cd);
    crash_disk_begin_record(&cd);

    assert_eq(0, vfs_mkdir("/work", "/"));
    assert_eq(0, vfs_mkdir("/work/sub", "/"));

    vfs_node_t *fa = NULL;
    assert_eq(0, vfs_create_file("/work/a", "/", &fa));
    uint8_t *buf6 = (uint8_t *)malloc(6u * 4096u);
    assert_true(buf6 != NULL);
    fill_pattern(buf6, 6u * 4096u, 0xA1u);
    assert_eq((int)(6u * 4096u), vfs_write(fa, 0, 6u * 4096u, buf6));
    vfs_node_put(fa);

    assert_eq(0, vfs_symlink("/work/sub/a_moved", "/work/link_a", "/"));
    assert_eq(0, vfs_rename("/work/a", "/work/sub/a_moved", "/"));

    vfs_node_t *fb = NULL;
    assert_eq(0, vfs_create_file("/work/b", "/", &fb));
    assert_eq(8192, vfs_write(fb, 0, 8192, buf6));
    vfs_node_put(fb);
    free(buf6);

    vfs_node_t *fam = vfs_lookup("/work/sub/a_moved");
    assert_true(fam != NULL);
    assert_eq(0, vfs_truncate(fam, 4096u));
    vfs_node_put(fam);

    assert_eq(0, vfs_unlink("/work/link_a", "/"));
    assert_eq(0, block_device_flush(dev));

    crash_disk_stop_record(&cd);
    unmount_crash_disk();

    verify_crash_cuts(&cd, "mixed_workload_and_remount", CRASH_MODEL_ALL,
                      0x1009ULL, 6u, 16u, true);
    assert_clean_image(cd.live_img, cd.img_bytes);

    uint32_t files = 0, dirs = 0;
    char err_buf[192];
    assert_eq(0, ext2_check_remount_and_walk(cd.live_img, cd.img_bytes,
                                             &files, &dirs, err_buf, sizeof(err_buf)));
    assert_eq(2u, files);
    assert_eq(3u, dirs); /* /, /work, /work/sub */

    crash_disk_destroy(&cd);
}

/* ── Phase 3 Test 10: live -EIO preserves BC_DIRTY & recovers ──── */

static void test_crash_live_eio_preserves_dirty_and_recovers(void)
{
    crash_disk_t cd;
    assert_eq(0, crash_disk_init(&cd, 64u * 8u));
    assert_eq(0, crash_disk_format_ext2_1g(&cd));
    block_device_t *dev = mount_crash_disk(&cd);
    vfs_node_t *v = NULL;
    assert_eq(0, vfs_create_file("/victim", "/", &v));
    uint8_t *buf14 = (uint8_t *)malloc(14u * 4096u);
    assert_true(buf14 != NULL);
    fill_pattern(buf14, 14u * 4096u, 0x77u);
    assert_eq((int)(14u * 4096u), vfs_write(v, 0, 14u * 4096u, buf14));
    free(buf14);
    assert_eq(0, block_device_flush(dev));

    /* Arm -EIO to fire on the 2nd write during truncate(0) */
    crash_disk_arm_eio(&cd, 1u);
    int trc = vfs_truncate(v, 0u);
    assert_true(trc < 0);
    assert_true(cd.eio_hits > 0u);

    /* bcache must retain BC_DIRTY for the failed writeback */
    bcache_test_stats_t st;
    bcache_debug_stats(dev, &st);
    assert_true(st.dirty > 0u);

    /* On-disk image at the moment of -EIO must have 0 Tier-1 errors (no premature free) */
    ext2_check_report_t rep;
    int crc = ext2_check_image(cd.live_img, cd.img_bytes, EXT2_CHK_CRASH, 2u, 20u, &rep);
    if (crc != 0) {
        printf("LIVE EIO IMAGE CHECK FAILED: t1=%u err=%s\n",
                rep.tier1_errors, rep.first_err);
    }
    assert_eq(0, crc);
    assert_eq(0u, rep.tier1_errors);

    /* Clear fault, flush retained dirty buffers, verify dirty count drains to 0 */
    crash_disk_disarm_eio(&cd);
    assert_eq(0, block_device_flush(dev));
    bcache_debug_stats(dev, &st);
    assert_eq(0u, st.dirty);

    /* Unlink /victim and verify filesystem remains Tier-1 clean (bounded leak only) */
    vfs_node_put(v);
    assert_eq(0, vfs_unlink("/victim", "/"));
    assert_eq(0, block_device_flush(dev));
    unmount_crash_disk();

    /*
     * Because the aborted truncate(0) intentionally discarded its deferred free
     * batch rather than risking premature bitmap release, the 15 blocks (14
     * data + 1 indirect) remain safely allocated (bounded leak, 0 Tier-1).
     */
    crc = ext2_check_image(cd.live_img, cd.img_bytes, EXT2_CHK_CRASH, 0u, 15u, &rep);
    if (crc != 0) {
        printf("POST-EIO RECOVERY CHECK FAILED: t1=%u leaked_ino=%u leaked_blk=%u err=%s\n",
               rep.tier1_errors, rep.leaked_inodes, rep.leaked_blocks, rep.first_err);
    }
    assert_eq(0, crc);
    assert_eq(0u, rep.tier1_errors);
    assert_eq(0u, rep.leaked_inodes);

    uint32_t files = 0, dirs = 0;
    char err_buf[192];
    assert_eq(0, ext2_check_remount_and_walk(cd.live_img, cd.img_bytes,
                                             &files, &dirs, err_buf, sizeof(err_buf)));
    assert_eq(0u, files);
    assert_eq(1u, dirs);

    crash_disk_destroy(&cd);
}


static void test_ext2_readonly_medium_mount_and_erofs(void)
{
    reset_chain_stack_ro(true, 1);
    assert_true(s_chain_dev->read_only != 0);

    vfs_node_t *node = NULL;
    assert_eq(-EROFS, vfs_mkdir("/rodir", "/"));
    assert_eq(-EROFS, vfs_create_file("/rofile", "/", &node));
    assert_true(node == NULL);

    /* A second mount must see the mount itself flagged read-only. */
    vfs_mount_snap_t snaps[VFS_MOUNT_SNAP_MAX];
    int n = vfs_snapshot_mounts(snaps, VFS_MOUNT_SNAP_MAX);
    assert_true(n >= 1);
    bool found_root = false;
    for (int i = 0; i < n; i++) {
        if (strcmp(snaps[i].path, "/") == 0) {
            assert_true((snaps[i].mnt_flags & VFS_MNT_RDONLY) != 0);
            found_root = true;
        }
    }
    assert_true(found_root);
}

static void test_ext2_mutation_io_error_propagates(void)
{
    reset_chain_stack(true);
    s_fail_chain_writes = true;

    vfs_node_t *node = NULL;
    assert_eq(-EIO, vfs_mkdir("/faildir", "/"));
    assert_eq(-EIO, vfs_create_file("/failfile", "/", &node));
    assert_true(node == NULL);

    s_fail_chain_writes = false;
}

/* ==== Section 3: OSREF-3 M4 scripted replay and device fault tests ==== */

static void test_m4_replay(void)
{
    crash_disk_t cd;
    assert_eq(0, crash_disk_init(&cd, 8u));
    block_device_t dev;
    memset(&dev, 0, sizeof(dev));
    dev.private_data = &cd;
    const struct block_device_ops *ops = crash_disk_ops();

    uint8_t s1[512], s23[1024], s4[512];
    memset(s1, 0, sizeof(s1));
    memset(s23, 0, sizeof(s23));
    memset(s4, 0, sizeof(s4));
    s1[0] = 1;
    s23[0] = 2;
    s23[512] = 3;
    s4[0] = 4;

    crash_disk_begin_record(&cd);
    assert_eq(0, ops->write(&dev, 0, 1, s1));   /* seq 0: LBA 0 = 1 */
    assert_eq(0, ops->flush(&dev));             /* seq 1: flush -> epoch 1 */
    assert_eq(0, ops->write(&dev, 1, 2, s23));  /* seq 2: LBA 1..2 = 2, 3 */
    assert_eq(0, ops->write(&dev, 1, 1, s4));   /* seq 3: LBA 1 = 4 */

    uint8_t *out = (uint8_t *)malloc(cd.img_bytes);
    uint8_t *out2 = (uint8_t *)malloc(cd.img_bytes);
    uint8_t *live_snap = (uint8_t *)malloc(cd.img_bytes);
    assert_true(out != NULL && out2 != NULL && live_snap != NULL);
    memcpy(live_snap, cd.live_img, cd.img_bytes);

    const crash_span_t order[] = {{2, 1, 1}, {2, 0, 1}, {3, 0, 1}};
    assert_eq(0, crash_disk_replay(&cd, 4, order, 3, out, cd.img_bytes));
    assert_eq(1, out[0]);
    assert_eq(4, out[512]);
    assert_eq(3, out[1024]);

    /* Deterministic: replay twice yields byte-identical output; live unchanged */
    assert_eq(0, crash_disk_replay(&cd, 4, order, 3, out2, cd.img_bytes));
    assert_eq(0, memcmp(out, out2, cd.img_bytes));
    assert_eq(0, memcmp(live_snap, cd.live_img, cd.img_bytes));

    const crash_span_t stress[] = {{3, 0, 1}, {2, 0, 1}};
    assert_eq(0, crash_disk_replay(&cd, 4, stress, 2, out, cd.img_bytes));
    assert_eq(2, out[512]);
    assert_eq(0, out[1024]);

    /* Valid cuts 0, 2, 3, 4 with empty script */
    assert_eq(0, crash_disk_replay(&cd, 0, NULL, 0, out, cd.img_bytes));
    assert_eq(0, out[0]);
    assert_eq(0, out[512]);
    assert_eq(0, out[1024]);

    assert_eq(0, crash_disk_replay(&cd, 2, NULL, 0, out, cd.img_bytes));
    assert_eq(1, out[0]);
    assert_eq(0, out[512]);
    assert_eq(0, out[1024]);

    assert_eq(0, crash_disk_replay(&cd, 3, NULL, 0, out, cd.img_bytes));
    assert_eq(1, out[0]);
    assert_eq(0, out[512]);
    assert_eq(0, out[1024]);

    assert_eq(0, crash_disk_replay(&cd, 4, NULL, 0, out, cd.img_bytes));
    assert_eq(1, out[0]);
    assert_eq(0, out[512]);
    assert_eq(0, out[1024]);

    /* Invalid inputs must return -EINVAL and leave sentinel untouched */
    memset(out, 0xA5, cd.img_bytes);
    memset(out2, 0xA5, cd.img_bytes);

    assert_eq(-EINVAL, crash_disk_replay(&cd, 5, NULL, 0, out, cd.img_bytes));
    assert_eq(0, memcmp(out, out2, cd.img_bytes));

    const crash_span_t bad_seq0[] = {{0, 0, 1}};
    const crash_span_t bad_seq1[] = {{1, 0, 1}};
    const crash_span_t bad_seq4[] = {{4, 0, 1}};
    const crash_span_t bad_future[] = {{3, 0, 1}};
    const crash_span_t bad_dup[] = {{2, 0, 1}, {2, 0, 1}};
    const crash_span_t bad_zero[] = {{2, 0, 0}};
    const crash_span_t bad_first[] = {{2, UINT32_MAX, 1}};
    const crash_span_t bad_count[] = {{2, 0, UINT32_MAX}};

    assert_eq(-EINVAL, crash_disk_replay(&cd, 4, bad_seq0, 1, out, cd.img_bytes));
    assert_eq(0, memcmp(out, out2, cd.img_bytes));
    assert_eq(-EINVAL, crash_disk_replay(&cd, 4, bad_seq1, 1, out, cd.img_bytes));
    assert_eq(0, memcmp(out, out2, cd.img_bytes));
    assert_eq(-EINVAL, crash_disk_replay(&cd, 4, bad_seq4, 1, out, cd.img_bytes));
    assert_eq(0, memcmp(out, out2, cd.img_bytes));
    assert_eq(-EINVAL, crash_disk_replay(&cd, 3, bad_future, 1, out, cd.img_bytes));
    assert_eq(0, memcmp(out, out2, cd.img_bytes));
    assert_eq(-EINVAL, crash_disk_replay(&cd, 4, bad_dup, 2, out, cd.img_bytes));
    assert_eq(0, memcmp(out, out2, cd.img_bytes));
    assert_eq(-EINVAL, crash_disk_replay(&cd, 4, bad_zero, 1, out, cd.img_bytes));
    assert_eq(0, memcmp(out, out2, cd.img_bytes));
    assert_eq(-EINVAL, crash_disk_replay(&cd, 4, bad_first, 1, out, cd.img_bytes));
    assert_eq(0, memcmp(out, out2, cd.img_bytes));
    assert_eq(-EINVAL, crash_disk_replay(&cd, 4, bad_count, 1, out, cd.img_bytes));
    assert_eq(0, memcmp(out, out2, cd.img_bytes));
    assert_eq(-EINVAL, crash_disk_replay(&cd, 4, NULL, 0, out, cd.img_bytes - 1u));
    assert_eq(0, memcmp(out, out2, cd.img_bytes));
    assert_eq(-EINVAL, crash_disk_replay(NULL, 0, NULL, 0, out, cd.img_bytes));
    assert_eq(0, memcmp(out, out2, cd.img_bytes));
    assert_eq(-EINVAL, crash_disk_replay(&cd, 0, NULL, 0, NULL, cd.img_bytes));
    assert_eq(-EINVAL, crash_disk_replay(&cd, 4, NULL, 1, out, cd.img_bytes));
    assert_eq(0, memcmp(out, out2, cd.img_bytes));

    /* Append a successful flush: empty script must return committed 1, 4, 3 */
    assert_eq(0, ops->flush(&dev));
    assert_eq(0, crash_disk_replay(&cd, 5, NULL, 0, out, cd.img_bytes));
    assert_eq(1, out[0]);
    assert_eq(4, out[512]);
    assert_eq(3, out[1024]);

    free(out);
    free(out2);
    free(live_snap);
    crash_disk_destroy(&cd);
}

static void test_m4_failed_io(void)
{
    crash_disk_t cd;
    assert_eq(0, crash_disk_init(&cd, 8u));
    block_device_t dev;
    memset(&dev, 0, sizeof(dev));
    dev.private_data = &cd;
    const struct block_device_ops *ops = crash_disk_ops();

    uint8_t sec[512];
    memset(sec, 0x42, sizeof(sec));

    crash_disk_begin_record(&cd);
    crash_disk_arm_eio(&cd, 1u);
    assert_eq(0, ops->write(&dev, 0, 1, sec));
    assert_eq(-EIO, ops->write(&dev, 1, 1, sec));
    assert_eq(-EIO, ops->write(&dev, 2, 1, sec));
    assert_eq(2u, cd.eio_hits);
    assert_eq(3u, cd.write_calls);
    assert_eq(1u, cd.entry_count);

    crash_disk_arm_flush_eio(&cd, true);
    assert_eq(-EIO, ops->flush(&dev));
    assert_eq(1u, cd.flush_calls);
    assert_eq(1u, cd.flush_eio_hits);
    assert_eq(0u, cd.epoch);
    assert_eq(1u, cd.entry_count);

    crash_disk_arm_flush_eio(&cd, false);
    assert_eq(0, ops->flush(&dev));
    assert_eq(2u, cd.flush_calls);
    assert_eq(1u, cd.flush_eio_hits);
    assert_eq(1u, cd.epoch);
    assert_eq(2u, cd.entry_count);

    crash_disk_destroy(&cd);
}

/* ==== Section 4: OSREF-3 rename sector commit and growth barrier tests ==== */

static void read_disk_inode(block_device_t *dev, uint32_t ino, ext2_inode_t *out)
{
    /* 1G test disk: block_size=4096, inode_table=block 4, inode_size=128 */
    uint32_t idx = ino - 1u;
    uint32_t byte_off = 4u * 4096u + idx * 128u;
    uint64_t lba = byte_off / 512u;
    uint32_t sec_off = byte_off % 512u;
    uint8_t sec[512];
    assert_eq(0, block_device_read(dev, lba, 1u, sec));
    memcpy(out, sec + sec_off, sizeof(*out));
}

static void read_img_inode(const uint8_t *img, uint32_t ino, ext2_inode_t *out)
{
    uint32_t idx = ino - 1u;
    uint32_t byte_off = 4u * 4096u + idx * 128u;
    memcpy(out, img + byte_off, sizeof(*out));
}

static void test_rename_sector_commit(void)
{
    crash_disk_t cd;
    assert_eq(0, crash_disk_init(&cd, 64u * 8u));
    assert_eq(0, crash_disk_format_ext2_1g(&cd));

    block_device_t *dev = mount_crash_disk(&cd);
    vfs_node_t *held = NULL;
    assert_eq(0, vfs_create_file("/old", "/", &held));
    assert_true(held != NULL);
    uint32_t orig_ino = (uint32_t)held->ino;
    assert_eq(0, block_device_flush(dev));

    uint8_t dir_before[4096];
    memcpy(dir_before, cd.live_img + 5u * 4096u, sizeof(dir_before));

    crash_disk_begin_record(&cd);
    assert_eq(0, vfs_rename("/old", "/new", "/"));
    assert_eq(0u, crash_disk_flush_count(&cd));

    assert_true(vfs_lookup("/old") == NULL);
    vfs_node_t *n = vfs_lookup("/new");
    assert_true(n != NULL);
    assert_eq(orig_ino, (uint32_t)n->ino);
    vfs_node_put(n);

    assert_eq(0, block_device_flush(dev));
    const uint8_t *dir_after = cd.live_img + 5u * 4096u;
    int diffs = 0;
    for (size_t i = 0; i < 4096u; i++) {
        if (dir_before[i] != dir_after[i])
            diffs++;
    }
    /* "old" -> "new": exactly 3 bytes changed inside the directory block */
    assert_eq(3, diffs);

    /* Same-inode no-op */
    assert_eq(0, vfs_rename("/new", "/new", "/"));

    /* Target already exists -> general path */
    vfs_node_t *dst = NULL;
    assert_eq(0, vfs_create_file("/dst", "/", &dst));
    vfs_node_put(dst);
    assert_eq(0, vfs_rename("/new", "/dst", "/"));
    assert_true(vfs_lookup("/new") == NULL);
    n = vfs_lookup("/dst");
    assert_true(n != NULL);
    assert_eq(orig_ino, (uint32_t)n->ino);
    vfs_node_put(n);

    /* Cross-directory rename */
    assert_eq(0, vfs_mkdir("/d", "/"));
    assert_eq(0, vfs_rename("/dst", "/d/dst", "/"));

    /* Different length rename */
    assert_eq(0, vfs_rename("/d/dst", "/d/longername", "/"));
    n = vfs_lookup("/d/longername");
    assert_true(n != NULL);
    assert_eq(orig_ino, (uint32_t)n->ino);
    vfs_node_put(n);

    /* Directory rename */
    assert_eq(0, vfs_rename("/d", "/e", "/"));
    n = vfs_lookup("/e/longername");
    assert_true(n != NULL);
    assert_eq(orig_ino, (uint32_t)n->ino);
    vfs_node_put(n);

    /* Cross-512B boundary same-length regular file rename (general path) */
    vfs_node_t *f0 = NULL, *f1 = NULL, *f2 = NULL;
    char n0[205], n1[205], n2[205], n2_new[205];
    char p0[220], p1[220], p2[220], p2_new[220];
    memset(n0, 'a', 200); n0[0] = '0'; n0[1] = '0'; n0[200] = '\0';
    memset(n1, 'b', 200); n1[0] = '0'; n1[1] = '1'; n1[200] = '\0';
    memset(n2, 'c', 200); n2[0] = '0'; n2[1] = '2'; n2[200] = '\0';
    memset(n2_new, 'x', 200); n2_new[0] = '0'; n2_new[1] = '2'; n2_new[200] = '\0';
    /* Offset of entry #2 inside /xdir: dot(12)+dotdot(12)+208+208 = 440, name ends at 648 > 512 */
    assert_true(440u < 512u && 440u + 8u + 200u > 512u);
    assert_eq(0, vfs_mkdir("/xdir", "/"));
    snprintf(p0, sizeof(p0), "/xdir/%s", n0);
    snprintf(p1, sizeof(p1), "/xdir/%s", n1);
    snprintf(p2, sizeof(p2), "/xdir/%s", n2);
    snprintf(p2_new, sizeof(p2_new), "/xdir/%s", n2_new);
    assert_eq(0, vfs_create_file(p0, "/", &f0)); vfs_node_put(f0);
    assert_eq(0, vfs_create_file(p1, "/", &f1)); vfs_node_put(f1);
    assert_eq(0, vfs_create_file(p2, "/", &f2));
    uint32_t cross_ino = (uint32_t)f2->ino;
    vfs_node_put(f2);
    assert_eq(0, block_device_flush(dev));

    crash_disk_begin_record(&cd);
    assert_eq(0, vfs_rename(p2, p2_new, "/"));
    /* Must have taken general path (internal flush barriers) */
    assert_true(crash_disk_flush_count(&cd) > 0u);
    assert_true(vfs_lookup(p2) == NULL);
    n = vfs_lookup(p2_new);
    assert_true(n != NULL);
    assert_eq(cross_ino, (uint32_t)n->ino);
    vfs_node_put(n);

    vfs_node_put(held);
    unmount_crash_disk();
    crash_disk_destroy(&cd);
}

static void test_rename_lookup_error(void)
{
    crash_disk_t cd;
    assert_eq(0, crash_disk_init(&cd, 64u * 8u));
    assert_eq(0, crash_disk_format_ext2_1g(&cd));

    block_device_t *dev = mount_crash_disk(&cd);
    vfs_node_t *src = NULL;
    assert_eq(0, vfs_create_file("/src", "/", &src));
    uint32_t src_ino = (uint32_t)src->ino;
    vfs_node_put(src);
    assert_eq(0, block_device_flush(dev));

    crash_disk_begin_record(&cd);
    ext2_test_fail_rename_lookup(true);
    int rc = vfs_rename("/src", "/dst", "/");
    ext2_test_fail_rename_lookup(false);
    assert_eq(-EIO, rc);
    assert_eq(0u, crash_disk_write_count(&cd));

    vfs_node_t *check = vfs_lookup("/src");
    assert_true(check != NULL);
    assert_eq(src_ino, (uint32_t)check->ino);
    vfs_node_put(check);
    assert_true(vfs_lookup("/dst") == NULL);

    ext2_inode_t ino;
    read_disk_inode(dev, src_ino, &ino);
    assert_eq(1u, ino.i_links_count);

    unmount_crash_disk();
    crash_disk_destroy(&cd);
}

static void test_growth_barrier(void)
{
    crash_disk_t cd;
    assert_eq(0, crash_disk_init(&cd, 64u * 8u));
    assert_eq(0, crash_disk_format_ext2_1g(&cd));

    block_device_t *dev = mount_crash_disk(&cd);
    vfs_node_t *node = NULL;
    assert_eq(0, vfs_create_file("/grow", "/", &node));
    uint32_t ino_nr = (uint32_t)node->ino;

    uint8_t d1[512], d2[512], d3[512];
    memset(d1, 0x33, sizeof(d1));
    memset(d2, 0x77, sizeof(d2));
    memset(d3, 0x99, sizeof(d3));
    assert_eq(512, vfs_write(node, 0, 512, d1));
    assert_eq(0, block_device_flush(dev));

    /* Failed barrier on in-block growth must return -EIO and keep old size */
    crash_disk_begin_record(&cd);
    crash_disk_arm_flush_eio(&cd, true);
    assert_eq(-EIO, vfs_write(node, 512, 512, d2));
    crash_disk_arm_flush_eio(&cd, false);
    assert_eq(512u, (uint32_t)node->size);
    ext2_inode_t ino;
    read_disk_inode(dev, ino_nr, &ino);
    assert_eq(512u, ino.i_size);

    /* Successful growth: data is committed in last flush epoch, inode still pending */
    assert_eq(0, block_device_flush(dev));
    crash_disk_begin_record(&cd);
    assert_eq(512, vfs_write(node, 512, 512, d2));
    assert_eq(1024u, (uint32_t)node->size);
    assert_true(crash_disk_flush_count(&cd) >= 1u);

    uint8_t *epoch_img = (uint8_t *)malloc(cd.img_bytes);
    assert_true(epoch_img != NULL);
    assert_eq(0, crash_disk_replay(&cd, cd.entry_count, NULL, 0, epoch_img, cd.img_bytes));
    ext2_inode_t ep_ino;
    read_img_inode(epoch_img, ino_nr, &ep_ino);
    assert_eq(512u, ep_ino.i_size);
    uint32_t data_blk = ep_ino.i_block[0];
    assert_true(data_blk != 0u);
    assert_eq(0, memcmp(epoch_img + data_blk * 4096u + 512u, d2, 512u));
    free(epoch_img);

    /* In-place overwrite must not emit any flush */
    assert_eq(0, block_device_flush(dev));
    crash_disk_begin_record(&cd);
    assert_eq(512, vfs_write(node, 0, 512, d3));
    assert_eq(0u, crash_disk_flush_count(&cd));

    vfs_node_put(node);
    unmount_crash_disk();
    crash_disk_destroy(&cd);
}

static void run_partial_write_round(uint32_t init_size, uint32_t fail_chunk,
                                    bool fail_flush, bool fail_inode,
                                    uint32_t expected_size, bool expect_blk1,
                                    bool expect_prefix_data)
{
    crash_disk_t cd;
    assert_eq(0, crash_disk_init(&cd, 64u * 8u));
    assert_eq(0, crash_disk_format_ext2_1g(&cd));

    block_device_t *dev = mount_crash_disk(&cd);
    vfs_node_t *node = NULL;
    assert_eq(0, vfs_create_file("/pw", "/", &node));
    uint32_t ino_nr = (uint32_t)node->ino;
    vfs_node_t *held2 = vfs_lookup("/pw");
    assert_true(held2 != NULL);

    uint8_t *init_buf = (uint8_t *)malloc(init_size);
    assert_true(init_buf != NULL);
    memset(init_buf, 0x11, init_size);
    assert_eq((int)init_size, vfs_write(node, 0, init_size, init_buf));
    free(init_buf);
    assert_eq(0, block_device_flush(dev));

    uint8_t write_buf[1024];
    memset(write_buf, 0xAB, sizeof(write_buf));

    ext2_test_write_fault(fail_chunk, fail_inode);
    if (fail_flush)
        crash_disk_arm_flush_eio(&cd, true);
    int rc = vfs_write(node, 3584u, sizeof(write_buf), write_buf);
    crash_disk_arm_flush_eio(&cd, false);
    ext2_test_write_fault(0u, false);

    assert_eq(-EIO, rc);
    assert_eq(expected_size, (uint32_t)node->size);
    assert_eq(expected_size, (uint32_t)held2->size);

    ext2_inode_t ino;
    read_disk_inode(dev, ino_nr, &ino);
    assert_eq(expected_size, ino.i_size);
    if (expect_blk1)
        assert_true(ino.i_block[1] != 0u);
    else
        assert_eq(0u, ino.i_block[1]);

    if (expect_prefix_data) {
        uint8_t sec[512];
        uint64_t lba = (uint64_t)ino.i_block[0] * 8u + 7u; /* offset 3584..4096 */
        assert_eq(0, block_device_read(dev, lba, 1u, sec));
        assert_eq(0, memcmp(sec, write_buf, 512u));
    }

    vfs_node_put(held2);
    vfs_node_put(node);
    unmount_crash_disk();
    crash_disk_destroy(&cd);
}

static void test_partial_write_publication(void)
{
    /* 4096B file, write 1024B at 3584, chunk 2 fails */
    run_partial_write_round(4096u, 2u, true,  false, 4096u, false, false);
    run_partial_write_round(4096u, 2u, false, true,  4096u, false, false);

    /* 3584B file, write 1024B at 3584, chunk 2 fails */
    run_partial_write_round(3584u, 2u, true,  false, 3584u, false, false);
    run_partial_write_round(3584u, 2u, false, true,  3584u, false, false);
    run_partial_write_round(3584u, 2u, false, false, 4096u, true,  true);

    /* 512B file append 512B with normal write inode failure */
    crash_disk_t cd;
    assert_eq(0, crash_disk_init(&cd, 64u * 8u));
    assert_eq(0, crash_disk_format_ext2_1g(&cd));

    block_device_t *dev = mount_crash_disk(&cd);
    vfs_node_t *node = NULL;
    assert_eq(0, vfs_create_file("/append", "/", &node));
    vfs_node_t *held2 = vfs_lookup("/append");
    assert_true(held2 != NULL);

    uint8_t d1[512], d2[512];
    memset(d1, 0x22, sizeof(d1));
    memset(d2, 0x44, sizeof(d2));
    assert_eq(512, vfs_write(node, 0, 512, d1));
    assert_eq(0, block_device_flush(dev));

    ext2_test_write_fault(0u, true);
    int rc = vfs_write(node, 512, 512, d2);
    ext2_test_write_fault(0u, false);
    assert_eq(-EIO, rc);
    assert_eq(512u, (uint32_t)node->size);
    assert_eq(512u, (uint32_t)held2->size);

    vfs_node_put(held2);
    vfs_node_put(node);
    unmount_crash_disk();
    crash_disk_destroy(&cd);
}

static void test_strict_ext2_fixture(void)
{
    const size_t bytes = 8u * 1024u * 1024u;
    uint8_t *img = (uint8_t *)calloc(1, bytes);
    uint8_t *copy = (uint8_t *)malloc(bytes);
    assert_true(img != NULL && copy != NULL);

    assert_eq(0, ext2_offline_format(img, bytes));
    memcpy(copy, img, bytes);

    ext2_check_report_t rep;
    assert_eq(0, ext2_check_image(img, bytes, EXT2_CHK_CLEAN, 0, 0, &rep));
    assert_eq(1, rep.ok);
    assert_eq(0u, rep.tier1_errors);
    assert_eq(0u, rep.tier2_errors);
    assert_eq(0, ext2_offline_check(img, bytes));
    assert_eq(0, memcmp(copy, img, bytes));

    /* Negative 1: clear root directory data block bitmap bit */
    memcpy(copy, img, bytes);
    const ext2_bgdesc_t *bg = (const ext2_bgdesc_t *)(copy + 4096u);
    const ext2_inode_t *root = (const ext2_inode_t *)(copy + (size_t)bg->bg_inode_table * 4096u + 128u);
    uint32_t root_blk = root->i_block[0];
    assert_true(root_blk != 0u);
    uint8_t *bb = copy + (size_t)bg->bg_block_bitmap * 4096u;
    bb[root_blk >> 3] &= (uint8_t)~(1u << (root_blk & 7u));
    assert_true(ext2_check_image(copy, bytes, EXT2_CHK_CLEAN, 0, 0, &rep) != 0);
    assert_true(ext2_offline_check(copy, bytes) != 0);

    /* Negative 2: corrupt superblock free block count */
    memcpy(copy, img, bytes);
    ext2_superblock_t *sb = (ext2_superblock_t *)(copy + 1024u);
    sb->s_free_blocks_count += 1u;
    assert_true(ext2_check_image(copy, bytes, EXT2_CHK_CLEAN, 0, 0, &rep) != 0);
    assert_true(ext2_offline_check(copy, bytes) != 0);

    free(copy);
    free(img);

    /* Compatible disk lifecycle checkpoints: create, write, unlink */
    crash_disk_t cd;
    assert_eq(0, crash_disk_init(&cd, bytes / CRASH_DISK_SECTOR_SIZE));
    assert_eq(0, ext2_offline_format(cd.live_img, cd.img_bytes));
    assert_strict_image(cd.live_img, cd.img_bytes);

    block_device_t *dev = mount_crash_disk(&cd);
    vfs_node_t *f = NULL;
    assert_eq(0, vfs_create_file("/life", "/", &f));
    vfs_node_put(f);
    assert_eq(0, block_device_flush(dev));
    assert_strict_image(cd.live_img, cd.img_bytes);

    uint8_t payload[1024];
    fill_pattern(payload, sizeof(payload), 0x5Au);
    f = vfs_lookup("/life");
    assert_true(f != NULL);
    assert_eq((int)sizeof(payload), vfs_write(f, 0, sizeof(payload), payload));
    uint8_t readback[1024];
    memset(readback, 0, sizeof(readback));
    assert_eq((int)sizeof(readback), vfs_read(f, 0, sizeof(readback), readback));
    assert_eq(0, memcmp(payload, readback, sizeof(payload)));
    vfs_node_put(f);
    assert_eq(0, block_device_flush(dev));
    assert_strict_image(cd.live_img, cd.img_bytes);

    assert_eq(0, vfs_unlink("/life", "/"));
    assert_true(vfs_lookup("/life") == NULL);
    assert_eq(0, block_device_flush(dev));
    assert_strict_image(cd.live_img, cd.img_bytes);

    unmount_crash_disk();
    crash_disk_destroy(&cd);
}

/* ==== Section 5: OSREF-3 mounted surprise removal & raw image verification ==== */

enum unplug_point {
    UNPLUG_DIRTY,
    UNPLUG_WRITE_EIO,
    UNPLUG_FLUSH_EIO,
    UNPLUG_COMMITTED,
    UNPLUG_SECOND_DIRTY,
    UNPLUG_SECOND_FLUSH_EIO,
    UNPLUG_GROWTH_EIO,
    UNPLUG_GROWTH_PENDING,
    UNPLUG_GROWTH_COMMITTED,
};

static const char *unplug_point_name(enum unplug_point p)
{
    switch (p) {
    case UNPLUG_DIRTY:            return "DIRTY";
    case UNPLUG_WRITE_EIO:        return "WRITE_EIO";
    case UNPLUG_FLUSH_EIO:        return "FLUSH_EIO";
    case UNPLUG_COMMITTED:        return "COMMITTED";
    case UNPLUG_SECOND_DIRTY:     return "SECOND_DIRTY";
    case UNPLUG_SECOND_FLUSH_EIO: return "SECOND_FLUSH_EIO";
    case UNPLUG_GROWTH_EIO:       return "GROWTH_EIO";
    case UNPLUG_GROWTH_PENDING:   return "GROWTH_PENDING";
    case UNPLUG_GROWTH_COMMITTED: return "GROWTH_COMMITTED";
    }
    return "?";
}

#define M4_STRICT_BYTES (8u * 1024u * 1024u)

typedef struct {
    uint8_t  *rename_base;
    uint8_t  *growth_base;
    uint32_t  old_ino;
    uint32_t  one_ino;
    uint32_t  grow_ino;
    uint32_t  root_dir_blk;
    uint32_t  one_data_blk;
    uint32_t  grow_data_blk;
    uint32_t  old_name_off;
    uint32_t  hits[9];
    uint32_t  slices;
    uint32_t  dual_checked;
    uint32_t  remounted;
    uint32_t  non_prefix;
    uint32_t  partial_persist;
    uint64_t *unique_hashes;
    size_t    unique_count;
    size_t    unique_cap;
    crash_disk_t root_cd;
    block_device_t *root_dev;
} unplug_matrix_t;

static unplug_matrix_t g_m4;

static uint64_t fnv1a_64(const uint8_t *data, size_t len)
{
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0; i < len; i++) {
        h ^= data[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static void record_unique_image(unplug_matrix_t *m, const uint8_t *img, size_t bytes)
{
    uint64_t h = fnv1a_64(img, bytes);
    for (size_t i = 0; i < m->unique_count; i++) {
        if (m->unique_hashes[i] == h)
            return;
    }
    if (m->unique_count == m->unique_cap) {
        size_t ncap = m->unique_cap ? m->unique_cap * 2u : 64u;
        uint64_t *nh = (uint64_t *)realloc(m->unique_hashes, ncap * sizeof(uint64_t));
        assert_true(nh != NULL);
        m->unique_hashes = nh;
        m->unique_cap = ncap;
    }
    m->unique_hashes[m->unique_count++] = h;
}

static void read_8m_inode(const uint8_t *img, uint32_t ino, ext2_inode_t *out)
{
    const ext2_bgdesc_t *bg = (const ext2_bgdesc_t *)(img + 4096u);
    uint32_t byte_off = bg->bg_inode_table * 4096u + (ino - 1u) * 128u;
    memcpy(out, img + byte_off, sizeof(*out));
}

static void unplug_matrix_init(unplug_matrix_t *m, bool for_growth)
{
    memset(m, 0, sizeof(*m));
    assert_eq(0, crash_disk_init(&m->root_cd, 64u * 8u));
    assert_eq(0, crash_disk_format_ext2_1g(&m->root_cd));

    bcache_reset_for_test();
    block_device_reset_for_test();
    vfs_init();

    assert_eq(0, crash_disk_register(&m->root_cd, "root0", &m->root_dev));
    assert_true(m->root_dev != NULL);
    assert_eq(0, vfs_mount_fs("ext2", "/", m->root_dev, NULL));
    assert_eq(0, vfs_mkdir("/mnt", "/"));

    /* Build clean 8 MiB baseline once, flush, unmount, unregister, dual-check */
    crash_disk_t base_cd;
    assert_eq(0, crash_disk_init(&base_cd, M4_STRICT_BYTES / CRASH_DISK_SECTOR_SIZE));
    assert_eq(0, ext2_offline_format(base_cd.live_img, base_cd.img_bytes));
    assert_strict_image(base_cd.live_img, base_cd.img_bytes);

    block_device_t *bdev = NULL;
    assert_eq(0, crash_disk_register(&base_cd, "m4base", &bdev));
    assert_eq(0, vfs_mount_fs("ext2", "/mnt", bdev, NULL));

    if (!for_growth) {
        vfs_node_t *old_n = NULL, *one_n = NULL;
        assert_eq(0, vfs_create_file("/mnt/old", "/", &old_n));
        m->old_ino = (uint32_t)old_n->ino;
        uint8_t old_buf[4096];
        memset(old_buf, 0x55, sizeof(old_buf));
        assert_eq(4096, vfs_write(old_n, 0, 4096, old_buf));
        vfs_node_put(old_n);

        assert_eq(0, vfs_create_file("/mnt/one", "/", &one_n));
        m->one_ino = (uint32_t)one_n->ino;
        uint8_t one_buf[4096];
        memset(one_buf, 0x00, sizeof(one_buf));
        assert_eq(4096, vfs_write(one_n, 0, 4096, one_buf));
        vfs_node_put(one_n);
    } else {
        vfs_node_t *g_n = NULL;
        assert_eq(0, vfs_create_file("/mnt/grow", "/", &g_n));
        m->grow_ino = (uint32_t)g_n->ino;
        uint8_t g_buf[512];
        memset(g_buf, 0x33, sizeof(g_buf));
        assert_eq(512, vfs_write(g_n, 0, 512, g_buf));
        vfs_node_put(g_n);
    }

    assert_eq(0, block_device_flush(bdev));
    assert_eq(0, vfs_umount("/mnt", 0));
    assert_eq(0, block_device_unregister(bdev));
    assert_strict_image(base_cd.live_img, base_cd.img_bytes);

    ext2_inode_t root_i;
    read_8m_inode(base_cd.live_img, EXT2_ROOT_INO, &root_i);
    m->root_dir_blk = root_i.i_block[0];

    if (!for_growth) {
        ext2_inode_t one_i;
        read_8m_inode(base_cd.live_img, m->one_ino, &one_i);
        m->one_data_blk = one_i.i_block[0];
        m->rename_base = (uint8_t *)malloc(M4_STRICT_BYTES);
        assert_true(m->rename_base != NULL);
        memcpy(m->rename_base, base_cd.live_img, M4_STRICT_BYTES);

        /* Locate dirent offset of "old" in root directory block */
        const uint8_t *rdir = base_cd.live_img + (size_t)m->root_dir_blk * 4096u;
        uint32_t off = 0;
        bool found = false;
        while (off < 4096u) {
            const ext2_dirent_t *de = (const ext2_dirent_t *)(rdir + off);
            if (de->rec_len == 0)
                break;
            if (de->inode == m->old_ino && de->name_len == 3u &&
                memcmp(de->name, "old", 3u) == 0) {
                m->old_name_off = off;
                found = true;
                break;
            }
            off += de->rec_len;
        }
        assert_true(found);
    } else {
        ext2_inode_t g_i;
        read_8m_inode(base_cd.live_img, m->grow_ino, &g_i);
        m->grow_data_blk = g_i.i_block[0];
        m->growth_base = (uint8_t *)malloc(M4_STRICT_BYTES);
        assert_true(m->growth_base != NULL);
        memcpy(m->growth_base, base_cd.live_img, M4_STRICT_BYTES);
    }

    crash_disk_destroy(&base_cd);
}

static void unplug_matrix_destroy(unplug_matrix_t *m)
{
    free(m->rename_base);
    free(m->growth_base);
    free(m->unique_hashes);
    unmount_crash_disk();
    crash_disk_destroy(&m->root_cd);
}

static bool script_selected_lba(const crash_disk_t *cd, uint32_t cut,
                                const crash_span_t *spans, size_t n,
                                uint64_t target_lba, uint8_t *out_sec)
{
    bool hit = false;
    (void)cut;
    for (size_t i = 0; i < n; i++) {
        const crash_log_entry_t *e = &cd->entries[spans[i].seq];
        for (uint32_t s = 0; s < spans[i].count; s++) {
            uint64_t lba = e->lba + spans[i].first + s;
            if (lba == target_lba) {
                size_t src = (size_t)e->data_off +
                             (size_t)(spans[i].first + s) * CRASH_DISK_SECTOR_SIZE;
                memcpy(out_sec, cd->data_arena + src, CRASH_DISK_SECTOR_SIZE);
                hit = true;
            }
        }
    }
    return hit;
}

static void count_changed_selected(const crash_disk_t *cd, uint32_t cut,
                                   const crash_span_t *spans, size_t n,
                                   const uint8_t *committed,
                                   bool *any_selected, bool *any_unselected)
{
    uint32_t committed_end = 0;
    for (uint32_t i = 0; i < cut; i++) {
        if (cd->entries[i].kind == CRASH_OP_FLUSH)
            committed_end = i + 1u;
    }
    *any_selected = false;
    *any_unselected = false;
    for (uint32_t i = committed_end; i < cut; i++) {
        const crash_log_entry_t *e = &cd->entries[i];
        if (e->kind != CRASH_OP_WRITE)
            continue;
        for (uint32_t s = 0; s < e->count; s++) {
            uint64_t lba = e->lba + s;
            size_t src = (size_t)e->data_off + (size_t)s * CRASH_DISK_SECTOR_SIZE;
            if (memcmp(committed + lba * CRASH_DISK_SECTOR_SIZE,
                       cd->data_arena + src, CRASH_DISK_SECTOR_SIZE) == 0) {
                continue;
            }
            bool sel = false;
            for (size_t j = 0; j < n; j++) {
                if (spans[j].seq == i && s >= spans[j].first &&
                    s < spans[j].first + spans[j].count) {
                    sel = true;
                    break;
                }
            }
            if (sel)
                *any_selected = true;
            else
                *any_unselected = true;
        }
    }
}

static void verify_remount_dir_rename(const unplug_matrix_t *m,
                                      const uint8_t *raw_img,
                                      uint8_t expect_sec0, uint8_t expect_sec7,
                                      bool expect_new_name)
{
    vfs_node_t *mnt = vfs_lookup("/mnt");
    assert_true(mnt != NULL);

    int saw_old = 0, saw_new = 0, saw_one = 0, saw_lf = 0, saw_dot = 0, saw_dotdot = 0;
    int other = 0;
    for (uint64_t idx = 0; idx < 64u; idx++) {
        char name_buf[VFS_NAME_MAX];
        name_buf[0] = '\0';
        vfs_dirent_t de;
        memset(&de, 0, sizeof(de));
        de.name = name_buf;
        if (vfs_readdir(mnt, idx, &de) != 0 || de.name[0] == '\0')
            break;
        if (strcmp(de.name, ".") == 0) saw_dot++;
        else if (strcmp(de.name, "..") == 0) saw_dotdot++;
        else if (strcmp(de.name, "lost+found") == 0) saw_lf++;
        else if (strcmp(de.name, "one") == 0) saw_one++;
        else if (strcmp(de.name, "old") == 0) saw_old++;
        else if (strcmp(de.name, "new") == 0) saw_new++;
        else other++;
    }
    vfs_node_put(mnt);

    assert_eq(0, other);
    assert_eq(1, saw_dot);
    assert_eq(1, saw_dotdot);
    assert_eq(1, saw_lf);
    assert_eq(1, saw_one);
    assert_eq(1, saw_old + saw_new);
    if (expect_new_name) {
        assert_eq(1, saw_new);
        assert_eq(0, saw_old);
    } else {
        assert_eq(1, saw_old);
        assert_eq(0, saw_new);
    }

    const char *f_path = expect_new_name ? "/mnt/new" : "/mnt/old";
    vfs_node_t *fn = vfs_lookup(f_path);
    assert_true(fn != NULL);
    assert_eq(m->old_ino, (uint32_t)fn->ino);
    assert_eq(4096u, (uint32_t)fn->size);
    uint8_t buf[4096], exp[4096];
    memset(exp, 0x55, sizeof(exp));
    assert_eq(4096, vfs_read(fn, 0, 4096, buf));
    assert_eq(0, memcmp(buf, exp, 4096));
    vfs_node_put(fn);

    vfs_node_t *on = vfs_lookup("/mnt/one");
    assert_true(on != NULL);
    assert_eq(m->one_ino, (uint32_t)on->ino);
    assert_eq(4096u, (uint32_t)on->size);
    memset(exp, 0x00, sizeof(exp));
    memset(exp, expect_sec0, 512u);
    memset(exp + 7u * 512u, expect_sec7, 512u);
    assert_eq(4096, vfs_read(on, 0, 4096, buf));
    assert_eq(0, memcmp(buf, exp, 4096));
    vfs_node_put(on);

    (void)raw_img;
}

static void verify_remount_dir_growth(const unplug_matrix_t *m, uint32_t expect_size)
{
    vfs_node_t *mnt = vfs_lookup("/mnt");
    assert_true(mnt != NULL);

    int saw_grow = 0, saw_lf = 0, saw_dot = 0, saw_dotdot = 0, other = 0;
    for (uint64_t idx = 0; idx < 64u; idx++) {
        char name_buf[VFS_NAME_MAX];
        name_buf[0] = '\0';
        vfs_dirent_t de;
        memset(&de, 0, sizeof(de));
        de.name = name_buf;
        if (vfs_readdir(mnt, idx, &de) != 0 || de.name[0] == '\0')
            break;
        if (strcmp(de.name, ".") == 0) saw_dot++;
        else if (strcmp(de.name, "..") == 0) saw_dotdot++;
        else if (strcmp(de.name, "lost+found") == 0) saw_lf++;
        else if (strcmp(de.name, "grow") == 0) saw_grow++;
        else other++;
    }
    vfs_node_put(mnt);

    assert_eq(0, other);
    assert_eq(1, saw_dot);
    assert_eq(1, saw_dotdot);
    assert_eq(1, saw_lf);
    assert_eq(1, saw_grow);

    vfs_node_t *gn = vfs_lookup("/mnt/grow");
    assert_true(gn != NULL);
    assert_eq(m->grow_ino, (uint32_t)gn->ino);
    assert_eq(expect_size, (uint32_t)gn->size);
    uint8_t buf[1024], exp[1024];
    memset(exp, 0x33, 512u);
    memset(exp + 512u, 0x77, 512u);
    assert_eq((int)expect_size, vfs_read(gn, 0, expect_size, buf));
    assert_eq(0, memcmp(buf, exp, expect_size));
    vfs_node_put(gn);
}

static void run_unplug_case_impl(unplug_matrix_t *m, enum unplug_point point,
                                 unsigned script_id, crash_disk_t *ref_log,
                                 unsigned *out_num_scripts)
{
    bool is_growth = (point == UNPLUG_GROWTH_EIO ||
                      point == UNPLUG_GROWTH_PENDING ||
                      point == UNPLUG_GROWTH_COMMITTED);
    const uint8_t *baseline = is_growth ? m->growth_base : m->rename_base;

    crash_disk_t cd;
    assert_eq(0, crash_disk_init(&cd, M4_STRICT_BYTES / CRASH_DISK_SECTOR_SIZE));
    memcpy(cd.live_img, baseline, M4_STRICT_BYTES);

    block_device_t *dev = NULL;
    assert_eq(0, crash_disk_register(&cd, "m4disk", &dev));
    assert_true(dev != NULL);
    assert_eq(0, vfs_mount_fs("ext2", "/mnt", dev, NULL));

    vfs_node_t *held = vfs_lookup(is_growth ? "/mnt/grow" : "/mnt/old");
    assert_true(held != NULL);

    crash_disk_begin_record(&cd);

    if (!is_growth) {
        vfs_node_t *one = vfs_lookup("/mnt/one");
        assert_true(one != NULL);
        uint8_t s11[512], s22[512];
        memset(s11, 0x11, sizeof(s11));
        memset(s22, 0x22, sizeof(s22));

        assert_eq(0, vfs_rename("/mnt/old", "/mnt/new", "/"));
        assert_eq(512, vfs_write(one, 0u, 512u, s11));
        assert_eq(512, vfs_write(one, 7u * 512u, 512u, s11));

        bcache_test_stats_t st;
        if (point == UNPLUG_DIRTY) {
            bcache_debug_stats(dev, &st);
            assert_true(st.dirty > 0u);
            assert_eq(0u, cd.write_calls);
        } else if (point == UNPLUG_WRITE_EIO) {
            crash_disk_arm_eio(&cd, 1u);
            assert_eq(-EIO, block_device_flush(dev));
            assert_true(cd.eio_hits >= 1u);
            assert_true(cd.write_calls >= 2u);
            assert_eq(0u, cd.flush_calls);
            bcache_debug_stats(dev, &st);
            assert_true(st.dirty > 0u);
        } else if (point == UNPLUG_FLUSH_EIO) {
            crash_disk_arm_flush_eio(&cd, true);
            assert_eq(-EIO, block_device_flush(dev));
            assert_eq(1u, cd.flush_eio_hits);
            assert_eq(0u, cd.epoch);
        } else if (point == UNPLUG_COMMITTED) {
            assert_eq(0, block_device_flush(dev));
            assert_eq(1u, cd.epoch);
        } else if (point == UNPLUG_SECOND_DIRTY || point == UNPLUG_SECOND_FLUSH_EIO) {
            assert_eq(0, block_device_flush(dev));
            assert_eq(1u, cd.epoch);
            assert_eq(0, vfs_rename("/mnt/new", "/mnt/old", "/"));
            assert_eq(512, vfs_write(one, 0u, 512u, s22));
            assert_eq(512, vfs_write(one, 7u * 512u, 512u, s22));
            if (point == UNPLUG_SECOND_DIRTY) {
                bcache_debug_stats(dev, &st);
                assert_true(st.dirty > 0u);
            } else {
                crash_disk_arm_flush_eio(&cd, true);
                assert_eq(-EIO, block_device_flush(dev));
                assert_eq(1u, cd.flush_eio_hits);
                assert_eq(1u, cd.epoch);
            }
        }
        vfs_node_put(one);
    } else {
        uint8_t d77[512];
        memset(d77, 0x77, sizeof(d77));
        if (point == UNPLUG_GROWTH_EIO) {
            crash_disk_arm_flush_eio(&cd, true);
            assert_eq(-EIO, vfs_write(held, 512u, 512u, d77));
            assert_eq(512u, (uint32_t)held->size);
            assert_eq(1u, cd.flush_eio_hits);
        } else if (point == UNPLUG_GROWTH_PENDING) {
            assert_eq(512, vfs_write(held, 512u, 512u, d77));
            assert_eq(1024u, (uint32_t)held->size);
        } else {
            assert_eq(512, vfs_write(held, 512u, 512u, d77));
            assert_eq(1024u, (uint32_t)held->size);
            assert_eq(0, block_device_flush(dev));
        }
    }

    uint32_t cut = cd.entry_count;
    if (ref_log && script_id == 0u) {
        assert_eq(0, crash_disk_init(ref_log, M4_STRICT_BYTES / CRASH_DISK_SECTOR_SIZE));
        memcpy(ref_log->base_img, cd.base_img, cd.img_bytes);
        if (cd.entry_count > 0) {
            ref_log->entries = (crash_log_entry_t *)malloc(
                (size_t)cd.entry_count * sizeof(crash_log_entry_t));
            assert_true(ref_log->entries != NULL);
            memcpy(ref_log->entries, cd.entries,
                   (size_t)cd.entry_count * sizeof(crash_log_entry_t));
            ref_log->entry_count = cd.entry_count;
        }
        if (cd.arena_used > 0) {
            ref_log->data_arena = (uint8_t *)malloc(cd.arena_used);
            assert_true(ref_log->data_arena != NULL);
            memcpy(ref_log->data_arena, cd.data_arena, cd.arena_used);
            ref_log->arena_used = cd.arena_used;
        }
        if (out_num_scripts) {
            unsigned cnt = 0;
            for (unsigned id = 0u; ; id++) {
                m4_script_t tmp;
                int src = m4_script_at(&cd, cut, id, &tmp);
                assert_true(src >= 0);
                if (src == 0)
                    break;
                free(tmp.spans);
                cnt++;
            }
            *out_num_scripts = cnt;
        }
    } else if (ref_log && script_id > 0u) {
        assert_eq(0, memcmp(ref_log->base_img, cd.base_img, cd.img_bytes));
        assert_eq(ref_log->entry_count, cd.entry_count);
        for (uint32_t ei = 0; ei < cd.entry_count; ei++) {
            assert_eq(ref_log->entries[ei].seq, cd.entries[ei].seq);
            assert_eq(ref_log->entries[ei].epoch, cd.entries[ei].epoch);
            assert_eq(ref_log->entries[ei].kind, cd.entries[ei].kind);
            assert_eq(ref_log->entries[ei].lba, cd.entries[ei].lba);
            assert_eq(ref_log->entries[ei].count, cd.entries[ei].count);
            assert_eq(ref_log->entries[ei].data_off, cd.entries[ei].data_off);
        }
        assert_eq(ref_log->arena_used, cd.arena_used);
        if (cd.arena_used > 0) {
            assert_eq(0, memcmp(ref_log->data_arena, cd.data_arena, cd.arena_used));
        }
    }

    m4_script_t script;
    assert_eq(1, m4_script_at(&cd, cut, script_id, &script));

    uint8_t *raw_img = (uint8_t *)malloc(cd.img_bytes);
    uint8_t *committed = (uint8_t *)malloc(cd.img_bytes);
    uint8_t *prefix_buf = (uint8_t *)malloc(cd.img_bytes);
    assert_true(raw_img != NULL && committed != NULL && prefix_buf != NULL);

    assert_eq(0, crash_disk_replay(&cd, cut, NULL, 0, committed, cd.img_bytes));
    assert_eq(0, crash_disk_replay(&cd, cut, script.spans, script.n,
                                   raw_img, cd.img_bytes));

    uint32_t committed_end = 0;
    for (uint32_t i = 0; i < cut; i++) {
        if (cd.entries[i].kind == CRASH_OP_FLUSH)
            committed_end = i + 1u;
    }

    bool any_sel = false, any_unsel = false;
    count_changed_selected(&cd, cut, script.spans, script.n, committed,
                           &any_sel, &any_unsel);
    if (any_sel && any_unsel)
        m->partial_persist++;
    if (cut > committed_end &&
        !m4_image_is_prefix(&cd, cut, committed_end, raw_img, prefix_buf)) {
        m->non_prefix++;
    }

    /* Independently derive expected state from committed epoch + selected spans */
    bool expect_new_name = false;
    uint8_t expect_sec0 = 0x00, expect_sec7 = 0x00;
    uint32_t expect_grow_size = 512u;

    if (!is_growth) {
        uint64_t rdir_lba = (uint64_t)m->root_dir_blk * 8u + (m->old_name_off / 512u);
        uint32_t rdir_in_sec = m->old_name_off % 512u;
        uint8_t rsec[512];
        if (!script_selected_lba(&cd, cut, script.spans, script.n, rdir_lba, rsec)) {
            memcpy(rsec, committed + rdir_lba * 512u, 512u);
        }
        const ext2_dirent_t *de = (const ext2_dirent_t *)(rsec + rdir_in_sec);
        expect_new_name = (memcmp(de->name, "new", 3u) == 0);

        uint64_t s0_lba = (uint64_t)m->one_data_blk * 8u;
        uint64_t s7_lba = (uint64_t)m->one_data_blk * 8u + 7u;
        uint8_t secbuf[512];
        if (!script_selected_lba(&cd, cut, script.spans, script.n, s0_lba, secbuf))
            memcpy(secbuf, committed + s0_lba * 512u, 512u);
        expect_sec0 = secbuf[0];
        if (!script_selected_lba(&cd, cut, script.spans, script.n, s7_lba, secbuf))
            memcpy(secbuf, committed + s7_lba * 512u, 512u);
        expect_sec7 = secbuf[0];
    } else {
        if (point == UNPLUG_GROWTH_COMMITTED)
            expect_grow_size = 1024u;
        else
            expect_grow_size = 512u;
    }

    crash_disk_stop_record(&cd);
    uint32_t writes_before = cd.write_calls;
    uint32_t flushes_before = cd.flush_calls;

    assert_eq(0, block_device_unregister(dev));
    assert_eq(-EIO, block_device_flush(dev));

    bcache_test_stats_t after_unreg;
    bcache_debug_stats(dev, &after_unreg);
    assert_eq(0u, after_unreg.entries);
    assert_eq(0u, after_unreg.dirty);
    assert_eq(0u, after_unreg.busy);

    assert_eq(0, vfs_umount("/mnt", MNT_FORCE));
    uint8_t byte = 0;
    assert_eq(-EIO, vfs_read(held, 0, 1, &byte));
    assert_eq(-EIO, vfs_write(held, 0, 1, &byte));
    assert_eq(-EIO, vfs_truncate(held, 0));
    assert_eq(writes_before, cd.write_calls);
    assert_eq(flushes_before, cd.flush_calls);

    vfs_node_put(held);

    /* Dual-check raw durable image BEFORE remounting */
    assert_strict_image(raw_img, cd.img_bytes);
    m->dual_checked++;
    record_unique_image(m, raw_img, cd.img_bytes);

    /* Remount on a fresh device with the SAME name ("m4disk") */
    crash_disk_t remount_cd;
    assert_eq(0, crash_disk_init(&remount_cd, M4_STRICT_BYTES / CRASH_DISK_SECTOR_SIZE));
    memcpy(remount_cd.live_img, raw_img, cd.img_bytes);
    block_device_t *new_dev = NULL;
    assert_eq(0, crash_disk_register(&remount_cd, "m4disk", &new_dev));
    assert_true(new_dev != NULL && new_dev != dev);

    /* Old device must still refuse I/O without callbacks */
    assert_eq(-EIO, block_device_flush(dev));
    assert_eq(writes_before, cd.write_calls);
    assert_eq(flushes_before, cd.flush_calls);

    assert_eq(0, vfs_mount_fs("ext2", "/mnt", new_dev, NULL));
    if (!is_growth)
        verify_remount_dir_rename(m, raw_img, expect_sec0, expect_sec7, expect_new_name);
    else
        verify_remount_dir_growth(m, expect_grow_size);
    m->remounted++;

    assert_eq(0, vfs_umount("/mnt", 0));
    assert_eq(0, block_device_unregister(new_dev));
    crash_disk_destroy(&remount_cd);

    free(prefix_buf);
    free(committed);
    free(raw_img);
    free(script.spans);
    crash_disk_destroy(&cd);

    m->hits[point]++;
    m->slices++;
}

static void run_unplug_case(enum unplug_point point, unsigned script_id)
{
    run_unplug_case_impl(&g_m4, point, script_id, NULL, NULL);
}

static void test_m4_mounted_unplug(void)
{
    const enum unplug_point pts[] = {
        UNPLUG_DIRTY, UNPLUG_WRITE_EIO, UNPLUG_FLUSH_EIO,
        UNPLUG_COMMITTED, UNPLUG_SECOND_DIRTY, UNPLUG_SECOND_FLUSH_EIO,
    };
    unplug_matrix_init(&g_m4, false);
    for (size_t i = 0; i < sizeof(pts) / sizeof(pts[0]); i++) {
        crash_disk_t ref_log;
        memset(&ref_log, 0, sizeof(ref_log));
        unsigned nscripts = 0;
        run_unplug_case_impl(&g_m4, pts[i], 0u, &ref_log, &nscripts);
        assert_true(nscripts >= 1u);
        for (unsigned id = 1u; id < nscripts; id++) {
            run_unplug_case_impl(&g_m4, pts[i], id, &ref_log, NULL);
        }
        crash_disk_destroy(&ref_log);
        assert_true(g_m4.hits[pts[i]] > 0u);
    }
    printf("[m4-strict-rename] slices=%u dual=%u remount=%u unique=%zu non_prefix=%u partial=%u\n",
           g_m4.slices, g_m4.dual_checked, g_m4.remounted,
           g_m4.unique_count, g_m4.non_prefix, g_m4.partial_persist);
    assert_eq(g_m4.slices, g_m4.dual_checked);
    assert_eq(g_m4.slices, g_m4.remounted);
    assert_true(g_m4.non_prefix > 0u);
    assert_true(g_m4.partial_persist > 0u);
    unplug_matrix_destroy(&g_m4);
}

static void test_m4_growth_unplug(void)
{
    const enum unplug_point pts[] = {
        UNPLUG_GROWTH_EIO, UNPLUG_GROWTH_PENDING, UNPLUG_GROWTH_COMMITTED,
    };
    unplug_matrix_init(&g_m4, true);
    for (size_t i = 0; i < sizeof(pts) / sizeof(pts[0]); i++) {
        crash_disk_t ref_log;
        memset(&ref_log, 0, sizeof(ref_log));
        unsigned nscripts = 0;
        run_unplug_case_impl(&g_m4, pts[i], 0u, &ref_log, &nscripts);
        assert_true(nscripts >= 1u);
        for (unsigned id = 1u; id < nscripts; id++) {
            run_unplug_case_impl(&g_m4, pts[i], id, &ref_log, NULL);
        }
        crash_disk_destroy(&ref_log);
        assert_true(g_m4.hits[pts[i]] > 0u);
    }
    printf("[m4-strict-growth] slices=%u dual=%u remount=%u unique=%zu non_prefix=%u partial=%u\n",
           g_m4.slices, g_m4.dual_checked, g_m4.remounted,
           g_m4.unique_count, g_m4.non_prefix, g_m4.partial_persist);
    assert_eq(g_m4.slices, g_m4.dual_checked);
    assert_eq(g_m4.slices, g_m4.remounted);
    unplug_matrix_destroy(&g_m4);
}

HOST_CASE(HOSTTEST_SUITE_ID, test_ext2_bcache_write_sync_remount_past_direct, NULL, test_ext2_bcache_write_sync_remount_past_direct, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_ext2_bcache_read_io_error_injection_and_recovery, NULL, test_ext2_bcache_read_io_error_injection_and_recovery, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_checker_clean_1g_and_2g_baseline, NULL, test_checker_clean_1g_and_2g_baseline, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_checker_detects_all_tier1_and_tier2_corruptions, NULL, test_checker_detects_all_tier1_and_tier2_corruptions, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_crash_create_and_unlink, NULL, test_crash_create_and_unlink, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_crash_mkdir_and_rmdir, NULL, test_crash_mkdir_and_rmdir, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_crash_symlink_fast_and_long, NULL, test_crash_symlink_fast_and_long, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_crash_write_past_direct_and_truncate, NULL, test_crash_write_past_direct_and_truncate, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_crash_rename_new_and_overwrite_file, NULL, test_crash_rename_new_and_overwrite_file, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_crash_rename_dir_and_overwrite_empty_dir, NULL, test_crash_rename_dir_and_overwrite_empty_dir, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_crash_dirent_growth_and_cross_sector_split, NULL, test_crash_dirent_growth_and_cross_sector_split, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_crash_multigroup_batch_free_and_dirs, NULL, test_crash_multigroup_batch_free_and_dirs, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_crash_mixed_workload_and_remount, NULL, test_crash_mixed_workload_and_remount, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_crash_live_eio_preserves_dirty_and_recovers, NULL, test_crash_live_eio_preserves_dirty_and_recovers, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_ext2_readonly_medium_mount_and_erofs, NULL, test_ext2_readonly_medium_mount_and_erofs, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_ext2_mutation_io_error_propagates, NULL, test_ext2_mutation_io_error_propagates, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_m4_replay, NULL, test_m4_replay, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_m4_failed_io, NULL, test_m4_failed_io, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_rename_sector_commit, NULL, test_rename_sector_commit, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_rename_lookup_error, NULL, test_rename_lookup_error, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_growth_barrier, NULL, test_growth_barrier, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_partial_write_publication, NULL, test_partial_write_publication, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_strict_ext2_fixture, NULL, test_strict_ext2_fixture, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_m4_mounted_unplug, NULL, test_m4_mounted_unplug, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_m4_growth_unplug, NULL, test_m4_growth_unplug, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
