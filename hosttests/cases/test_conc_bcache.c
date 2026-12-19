/* @os01-test
 * id: test_conc_bcache
 * layer: host
 * subsystem: fs
 * timing: strict
 * tier: pr
 * link: conc-bcache
 * framework: none
 * scenarios: [fs.conc.bcache]
 */

#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <errno.h>

#include "det_conc_runtime.h"
#include <block/blockdev.h>
#include <block/bcache.h>
#include "test_framework.h"

#define MOCK_SECTORS 16

typedef struct {
    uint8_t       disk[MOCK_SECTORS][BCACHE_SECTOR];
    uint32_t      read_calls;
    uint32_t      write_calls;
    uint32_t      flush_calls;
    block_device_t dev;
    task_t        tasks[3];
    uint8_t       out0[BCACHE_SECTOR];
    uint8_t       out1[BCACHE_SECTOR];
    int           rc0;
    int           rc1;
    int           rc2;
} bcache_conc_ctx_t;

static int mock_blk_read(block_device_t *dev, uint64_t lba, uint32_t count, void *buffer)
{
    bcache_conc_ctx_t *ctx = (bcache_conc_ctx_t *)dev->private_data;
    if (lba + count > MOCK_SECTORS) {
        return -EINVAL;
    }
    CONC_SCHED_POINT("bcache_backend_read");
    ctx->read_calls++;
    memcpy(buffer, ctx->disk[lba], (size_t)count * BCACHE_SECTOR);
    return 0;
}

static int mock_blk_write(block_device_t *dev, uint64_t lba, uint32_t count, const void *buffer)
{
    bcache_conc_ctx_t *ctx = (bcache_conc_ctx_t *)dev->private_data;
    if (lba + count > MOCK_SECTORS) {
        return -EINVAL;
    }
    CONC_SCHED_POINT("bcache_backend_write");
    ctx->write_calls++;
    memcpy(ctx->disk[lba], buffer, (size_t)count * BCACHE_SECTOR);
    return 0;
}

static int mock_blk_flush(block_device_t *dev)
{
    bcache_conc_ctx_t *ctx = (bcache_conc_ctx_t *)dev->private_data;
    CONC_SCHED_POINT("bcache_backend_flush");
    ctx->flush_calls++;
    return 0;
}

static const struct block_device_ops g_mock_blk_ops = {
    .read  = mock_blk_read,
    .write = mock_blk_write,
    .flush = mock_blk_flush,
};

static void mock_dev_init(bcache_conc_ctx_t *ctx)
{
    memset(ctx, 0, sizeof(*ctx));
    for (uint32_t s = 0; s < MOCK_SECTORS; s++) {
        memset(ctx->disk[s], (int)(0xA0 + s), BCACHE_SECTOR);
    }
    strncpy(ctx->dev.name, "mock0", BLOCKDEV_NAME_MAX - 1);
    ctx->dev.sector_count = MOCK_SECTORS;
    ctx->dev.sector_size  = BCACHE_SECTOR;
    ctx->dev.present      = 1;
    ctx->dev.kind         = BLOCK_DISK;
    ctx->dev.ops          = &g_mock_blk_ops;
    ctx->dev.private_data = ctx;
}

/* ── 1. Dual-fiber concurrent read of same uncached LBA (BC_BUSY wait) ───── */

static void bcache_reader0_fn(void *arg)
{
    bcache_conc_ctx_t *ctx = (bcache_conc_ctx_t *)arg;
    ctx->rc0 = bcache_read_sector(&ctx->dev, 3, ctx->out0);
}

static void bcache_reader1_fn(void *arg)
{
    bcache_conc_ctx_t *ctx = (bcache_conc_ctx_t *)arg;
    ctx->rc1 = bcache_read_sector(&ctx->dev, 3, ctx->out1);
}

static void bcache_busy_setup(void *vctx)
{
    bcache_conc_ctx_t *ctx = (bcache_conc_ctx_t *)vctx;
    mock_dev_init(ctx);
    bcache_init();
    bcache_reset_for_test();
    det_task_init(&ctx->tasks[0], 600);
    det_task_init(&ctx->tasks[1], 601);
    det_sched_add_fiber(bcache_reader0_fn, ctx, &ctx->tasks[0]);
    det_sched_add_fiber(bcache_reader1_fn, ctx, &ctx->tasks[1]);
}

static bool bcache_busy_check(void *vctx)
{
    bcache_conc_ctx_t *ctx = (bcache_conc_ctx_t *)vctx;
    bcache_test_stats_t st;
    bcache_debug_stats(&ctx->dev, &st);
    return ctx->rc0 == 0 && ctx->rc1 == 0 &&
           ctx->read_calls == 1 &&
           memcmp(ctx->out0, ctx->disk[3], BCACHE_SECTOR) == 0 &&
           memcmp(ctx->out1, ctx->disk[3], BCACHE_SECTOR) == 0 &&
           st.pinned == 0 && st.busy == 0 && st.waiters == 0;
}

static void test_bcache_busy_fill_wait_dfs(void)
{
    bcache_conc_ctx_t ctx;
    det_err_t err = det_sched_run_dfs(bcache_busy_setup, &ctx, 2, 64, bcache_busy_check);
    if (err != DET_OK) {
        det_sched_dump_trace();
    }
    assert_eq(err, DET_OK);
}

/* ── 2. 3-fiber write + read + flush interleaving (60 seeded random runs) ── */

static void bcache_writer_fn(void *arg)
{
    bcache_conc_ctx_t *ctx = (bcache_conc_ctx_t *)arg;
    uint8_t payload[BCACHE_SECTOR];
    memset(payload, 0x5A, sizeof(payload));
    ctx->rc0 = bcache_write_sector(&ctx->dev, 2, payload);
}

static void bcache_reader_fn(void *arg)
{
    bcache_conc_ctx_t *ctx = (bcache_conc_ctx_t *)arg;
    ctx->rc1 = bcache_read_sector(&ctx->dev, 2, ctx->out1);
}

static void bcache_flusher_fn(void *arg)
{
    bcache_conc_ctx_t *ctx = (bcache_conc_ctx_t *)arg;
    ctx->rc2 = bcache_flush_device(&ctx->dev);
}

static void bcache_rwf_setup(void *vctx)
{
    bcache_conc_ctx_t *ctx = (bcache_conc_ctx_t *)vctx;
    mock_dev_init(ctx);
    bcache_init();
    bcache_reset_for_test();
    det_task_init(&ctx->tasks[0], 610);
    det_task_init(&ctx->tasks[1], 611);
    det_task_init(&ctx->tasks[2], 612);
    det_sched_add_fiber(bcache_writer_fn, ctx, &ctx->tasks[0]);
    det_sched_add_fiber(bcache_reader_fn, ctx, &ctx->tasks[1]);
    det_sched_add_fiber(bcache_flusher_fn, ctx, &ctx->tasks[2]);
}

static bool bcache_rwf_check(void *vctx)
{
    bcache_conc_ctx_t *ctx = (bcache_conc_ctx_t *)vctx;
    bcache_test_stats_t st;
    bcache_debug_stats(&ctx->dev, &st);
    /* Reader must observe either initial 0xA2 or written 0x5A atomically (no torn sector). */
    bool all_old = true;
    bool all_new = true;
    for (int i = 0; i < BCACHE_SECTOR; i++) {
        if (ctx->out1[i] != 0xA2) all_old = false;
        if (ctx->out1[i] != 0x5A) all_new = false;
    }
    return ctx->rc0 == 0 && ctx->rc1 == 0 && ctx->rc2 == 0 &&
           (all_old || all_new) &&
           st.pinned == 0 && st.busy == 0 && st.waiters == 0;
}

static void test_bcache_write_read_flush_random(void)
{
    bcache_conc_ctx_t ctx;
    det_err_t err = det_sched_run_random(bcache_rwf_setup, &ctx,
                                         0xBCA00033ULL, 60,
                                         bcache_rwf_check);
    if (err != DET_OK) {
        det_sched_dump_trace();
    }
    assert_eq(err, DET_OK);
    assert_eq(det_sched_last_runs(), 60);
}

TEST_LIST_BEGIN
    TEST_ENTRY(test_bcache_busy_fill_wait_dfs),
    TEST_ENTRY(test_bcache_write_read_flush_random),
TEST_LIST_END

TEST_MAIN()
