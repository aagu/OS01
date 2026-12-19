/* @os01-test
 * id: test_conc_suite
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: pr
 * link: conc-suite
 * framework: none
 * scenarios: [fs.conc.bcache, sync.conc.mutex_futex, sched.conc.rq_balance]
 */

/*
 * hosttests/cases/test_conc_suite.c — Aggregated deterministic concurrency
 * (VER-3) host test suite.
 *
 * Aggregates:
 *   - test_conc_bcache.c      (2 cases, 3 static asserts)
 *   - test_conc_mutex_futex.c (5 cases, 7 static asserts)
 *   - test_conc_sched.c       (3 cases, 4 static asserts)
 */

#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <errno.h>

#include "det_conc_runtime.h"
#include <block/blockdev.h>
#include <block/bcache.h>
#include <sync/mutex.h>
#include <sync/wait.h>
#include <sync/futex.h>
#include "test_framework.h"

#define HOSTTEST_SUITE_ID "hosttests"

static void conc_case_setup(void)
{
    det_sched_set_timer_poll(NULL);
    conc_timer_reset();
}

/* ═══════════════════════════════════════════════════════════════════════════
 * Group 1: test_conc_bcache (2 cases)
 * ═══════════════════════════════════════════════════════════════════════════ */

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

HOST_CASE(HOSTTEST_SUITE_ID, bcache_busy_fill_wait_dfs, conc_case_setup, test_bcache_busy_fill_wait_dfs, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, bcache_write_read_flush_random, conc_case_setup, test_bcache_write_read_flush_random, NULL);

/* ═══════════════════════════════════════════════════════════════════════════
 * Group 2: test_conc_mutex_futex (5 cases)
 * ═══════════════════════════════════════════════════════════════════════════ */

typedef struct {
    mutex_t mtx;
    task_t  tasks[3];
    int     counter;
} mutex_dfs_ctx_t;

static void mutex_worker_fn(void *arg)
{
    mutex_dfs_ctx_t *ctx = (mutex_dfs_ctx_t *)arg;
    for (int i = 0; i < 2; i++) {
        mutex_lock(&ctx->mtx);
        int v = ctx->counter;
        CONC_SCHED_POINT("mutex_in_cs");
        ctx->counter = v + 1;
        mutex_unlock(&ctx->mtx);
    }
}

static void mutex_dfs_setup(void *vctx)
{
    mutex_dfs_ctx_t *ctx = (mutex_dfs_ctx_t *)vctx;
    memset(ctx, 0, sizeof(*ctx));
    mutex_init(&ctx->mtx);
    for (int i = 0; i < 3; i++) {
        det_task_init(&ctx->tasks[i], 100 + i);
        det_sched_add_fiber(mutex_worker_fn, ctx, &ctx->tasks[i]);
    }
}

static bool mutex_dfs_check(void *vctx)
{
    mutex_dfs_ctx_t *ctx = (mutex_dfs_ctx_t *)vctx;
    return ctx->counter == 6 && ctx->mtx.owner == 0;
}

static void test_mutex_contention_dfs(void)
{
    mutex_dfs_ctx_t ctx;
    det_err_t err = det_sched_run_dfs(mutex_dfs_setup, &ctx, 2, 64, mutex_dfs_check);
    if (err != DET_OK) {
        det_sched_dump_trace();
    }
    assert_eq(err, DET_OK);
    assert_true(det_sched_last_runs() >= 2);
}

typedef struct {
    mutex_t mtx;
    task_t  holder;
    task_t  waiter;
    int     waiter_rc;
    bool    holder_ready;
} mutex_eintr_ctx_t;

static void mutex_eintr_holder(void *arg)
{
    mutex_eintr_ctx_t *ctx = (mutex_eintr_ctx_t *)arg;
    mutex_lock(&ctx->mtx);
    ctx->holder_ready = true;
    CONC_SCHED_POINT("eintr_holder_locked");
    __atomic_store_n(&ctx->waiter.signal, 1ULL, __ATOMIC_RELEASE);
    task_wake(&ctx->waiter);
    CONC_SCHED_POINT("eintr_holder_post_sig");
    mutex_unlock(&ctx->mtx);
}

static void mutex_eintr_waiter(void *arg)
{
    mutex_eintr_ctx_t *ctx = (mutex_eintr_ctx_t *)arg;
    while (!ctx->holder_ready) {
        CONC_SCHED_POINT("eintr_waiter_spin");
    }
    ctx->waiter_rc = mutex_lock_interruptible(&ctx->mtx);
    if (ctx->waiter_rc == 0) {
        mutex_unlock(&ctx->mtx);
    }
}

static void mutex_eintr_setup(void *vctx)
{
    mutex_eintr_ctx_t *ctx = (mutex_eintr_ctx_t *)vctx;
    memset(ctx, 0, sizeof(*ctx));
    mutex_init(&ctx->mtx);
    det_task_init(&ctx->holder, 200);
    det_task_init(&ctx->waiter, 201);
    det_sched_add_fiber(mutex_eintr_holder, ctx, &ctx->holder);
    det_sched_add_fiber(mutex_eintr_waiter, ctx, &ctx->waiter);
}

static bool mutex_eintr_check(void *vctx)
{
    mutex_eintr_ctx_t *ctx = (mutex_eintr_ctx_t *)vctx;
    return ctx->waiter_rc == -EINTR && ctx->mtx.owner == 0;
}

static void test_mutex_interruptible_signal(void)
{
    mutex_eintr_ctx_t ctx;
    det_script_rule_t rules[] = {
        { .from_fiber = 0, .tag = "eintr_holder_locked", .hit_count = 1, .to_fiber = 1 },
        { .from_fiber = 0, .tag = "mutex_pre_wake", .hit_count = 1, .to_fiber = 1 },
    };
    det_err_t err = det_sched_run_script(mutex_eintr_setup, &ctx,
                                         rules, sizeof(rules) / sizeof(rules[0]),
                                         mutex_eintr_check);
    if (err != DET_OK) {
        det_sched_dump_trace();
    }
    assert_eq(err, DET_OK);
}

typedef struct {
    int     futex_word __attribute__((aligned(64)));
    task_t  waiter;
    task_t  waker;
    int     wait_rc;
    int     wake_rc;
} futex_dfs_ctx_t;

static void futex_waiter_fn(void *arg)
{
    futex_dfs_ctx_t *ctx = (futex_dfs_ctx_t *)arg;
    ctx->wait_rc = do_futex_wait(&ctx->futex_word, 0);
}

static void futex_waker_fn(void *arg)
{
    futex_dfs_ctx_t *ctx = (futex_dfs_ctx_t *)arg;
    __atomic_store_n(&ctx->futex_word, 1, __ATOMIC_SEQ_CST);
    CONC_SCHED_POINT("futex_waker_pre_wake");
    ctx->wake_rc = do_futex_wake(&ctx->futex_word, 1);
}

static void futex_dfs_setup(void *vctx)
{
    futex_dfs_ctx_t *ctx = (futex_dfs_ctx_t *)vctx;
    memset(ctx, 0, sizeof(*ctx));
    futex_init();
    conc_timer_reset();
    ctx->futex_word = 0;
    det_task_init(&ctx->waiter, 300);
    det_task_init(&ctx->waker, 301);
    det_sched_add_fiber(futex_waiter_fn, ctx, &ctx->waiter);
    det_sched_add_fiber(futex_waker_fn, ctx, &ctx->waker);
}

static bool futex_dfs_check(void *vctx)
{
    futex_dfs_ctx_t *ctx = (futex_dfs_ctx_t *)vctx;
    return (ctx->wait_rc == 0 || ctx->wait_rc == -EAGAIN) &&
           ctx->futex_word == 1 && ctx->wake_rc >= 0;
}

static void test_futex_wait_wake_dfs(void)
{
    futex_dfs_ctx_t ctx;
    det_err_t err = det_sched_run_dfs(futex_dfs_setup, &ctx, 2, 64, futex_dfs_check);
    if (err != DET_OK) {
        det_sched_dump_trace();
    }
    assert_eq(err, DET_OK);
}

typedef struct {
    int     futex_word __attribute__((aligned(64)));
    task_t  waiter;
    task_t  waker;
    int     wait_rc;
    int     wake_rc;
} futex_timeout_ctx_t;

static void futex_timeout_waiter_fn(void *arg)
{
    futex_timeout_ctx_t *ctx = (futex_timeout_ctx_t *)arg;
    ctx->wait_rc = do_futex_wait_timeout(&ctx->futex_word, 0, 10000000ULL);
}

static void futex_timeout_waker_fn(void *arg)
{
    futex_timeout_ctx_t *ctx = (futex_timeout_ctx_t *)arg;
    CONC_SCHED_POINT("futex_timeout_waker_start");
    __atomic_store_n(&ctx->futex_word, 1, __ATOMIC_SEQ_CST);
    ctx->wake_rc = do_futex_wake(&ctx->futex_word, 1);
}

static void futex_timeout_setup(void *vctx)
{
    futex_timeout_ctx_t *ctx = (futex_timeout_ctx_t *)vctx;
    memset(ctx, 0, sizeof(*ctx));
    futex_init();
    conc_timer_reset();
    det_sched_set_timer_poll(conc_timer_poll);
    ctx->futex_word = 0;
    det_task_init(&ctx->waiter, 400);
    det_task_init(&ctx->waker, 401);
    det_sched_add_fiber(futex_timeout_waiter_fn, ctx, &ctx->waiter);
    det_sched_add_fiber(futex_timeout_waker_fn, ctx, &ctx->waker);
}

static bool futex_timeout_check(void *vctx)
{
    futex_timeout_ctx_t *ctx = (futex_timeout_ctx_t *)vctx;
    return ctx->wait_rc == 0 || ctx->wait_rc == -EAGAIN || ctx->wait_rc == -ETIMEDOUT;
}

static void test_futex_timeout_wake_race_random(void)
{
    futex_timeout_ctx_t ctx;
    det_err_t err = det_sched_run_random(futex_timeout_setup, &ctx,
                                         0x56455233ULL, 200,
                                         futex_timeout_check);
    if (err != DET_OK) {
        det_sched_dump_trace();
    }
    assert_eq(err, DET_OK);
    assert_eq(det_sched_last_runs(), 200);
}

typedef struct {
    wait_queue_t wq;
    volatile int ready;
    task_t       waiter;
    task_t       waker;
} buggy_wait_ctx_t;

static void buggy_waiter_fn(void *arg)
{
    buggy_wait_ctx_t *ctx = (buggy_wait_ctx_t *)arg;
    if (!ctx->ready) {
        CONC_SCHED_POINT("buggy_before_arm");
        wait_queue_arm(&ctx->wq);
        schedule();
        wait_queue_disarm();
    }
}

static void buggy_waker_fn(void *arg)
{
    buggy_wait_ctx_t *ctx = (buggy_wait_ctx_t *)arg;
    ctx->ready = 1;
    wait_queue_wake_all(&ctx->wq);
}

static void buggy_wait_setup(void *vctx)
{
    buggy_wait_ctx_t *ctx = (buggy_wait_ctx_t *)vctx;
    memset(ctx, 0, sizeof(*ctx));
    wait_queue_init(&ctx->wq);
    ctx->ready = 0;
    det_task_init(&ctx->waiter, 500);
    det_task_init(&ctx->waker, 501);
    det_sched_add_fiber(buggy_waiter_fn, ctx, &ctx->waiter);
    det_sched_add_fiber(buggy_waker_fn, ctx, &ctx->waker);
}

static void test_negative_lost_wakeup_probe(void)
{
    buggy_wait_ctx_t ctx;
    det_script_rule_t rules[] = {
        { .from_fiber = 0, .tag = "buggy_before_arm", .hit_count = 1, .to_fiber = 1 },
    };
    det_err_t err = det_sched_run_script(buggy_wait_setup, &ctx,
                                         rules, sizeof(rules) / sizeof(rules[0]),
                                         NULL);
    assert_eq(err, DET_ERR_LOST_WAKEUP);
}

HOST_CASE(HOSTTEST_SUITE_ID, mutex_contention_dfs, conc_case_setup, test_mutex_contention_dfs, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, mutex_interruptible_signal, conc_case_setup, test_mutex_interruptible_signal, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, futex_wait_wake_dfs, conc_case_setup, test_futex_wait_wake_dfs, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, futex_timeout_wake_race_random, conc_case_setup, test_futex_timeout_wake_race_random, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, negative_lost_wakeup_probe, conc_case_setup, test_negative_lost_wakeup_probe, NULL);

/* ═══════════════════════════════════════════════════════════════════════════
 * Group 3: test_conc_sched (3 cases)
 * ═══════════════════════════════════════════════════════════════════════════ */

typedef struct {
    spinlock_T task_list_lock;
    spinlock_T rq_lock[2];
    int        rq_load[2];
    int        migrations;
    task_t     tasks[3];
} sched_conc_ctx_t;

static void double_rq_migrate(sched_conc_ctx_t *ctx, int src, int dst)
{
    spinlock_T *a = &ctx->rq_lock[src];
    spinlock_T *b = &ctx->rq_lock[dst];
    spinlock_T *lo = (uintptr_t)a < (uintptr_t)b ? a : b;
    spinlock_T *hi = (uintptr_t)a < (uintptr_t)b ? b : a;

    uint64_t fl = spin_lock_irqsave(lo);
    CONC_SCHED_POINT("sched_rq_between_locks");
    spin_lock_nested(hi, 1);

    if (ctx->rq_load[src] > 0) {
        ctx->rq_load[src]--;
        ctx->rq_load[dst]++;
        ctx->migrations++;
    }

    spin_unlock(hi);
    spin_unlock_irqrestore(lo, fl);
}

static void migrate_0_to_1_fn(void *arg)
{
    sched_conc_ctx_t *ctx = (sched_conc_ctx_t *)arg;
    for (int i = 0; i < 2; i++) {
        double_rq_migrate(ctx, 0, 1);
    }
}

static void migrate_1_to_0_fn(void *arg)
{
    sched_conc_ctx_t *ctx = (sched_conc_ctx_t *)arg;
    for (int i = 0; i < 2; i++) {
        double_rq_migrate(ctx, 1, 0);
    }
}

static void sched_dual_rq_setup(void *vctx)
{
    sched_conc_ctx_t *ctx = (sched_conc_ctx_t *)vctx;
    memset(ctx, 0, sizeof(*ctx));
    spin_init(&ctx->task_list_lock);
    for (int i = 0; i < 2; i++) {
        spin_init(&ctx->rq_lock[i]);
    }
    ctx->rq_load[0] = 4;
    ctx->rq_load[1] = 4;
    det_task_init(&ctx->tasks[0], 700);
    det_task_init(&ctx->tasks[1], 701);
    det_sched_add_fiber(migrate_0_to_1_fn, ctx, &ctx->tasks[0]);
    det_sched_add_fiber(migrate_1_to_0_fn, ctx, &ctx->tasks[1]);
}

static bool sched_dual_rq_check(void *vctx)
{
    sched_conc_ctx_t *ctx = (sched_conc_ctx_t *)vctx;
    return (ctx->rq_load[0] + ctx->rq_load[1]) == 8 && ctx->migrations == 4;
}

static void test_sched_dual_rq_address_order_dfs(void)
{
    sched_conc_ctx_t ctx;
    det_err_t err = det_sched_run_dfs(sched_dual_rq_setup, &ctx, 2, 64, sched_dual_rq_check);
    if (err != DET_OK) {
        det_sched_dump_trace();
    }
    assert_eq(err, DET_OK);
}

static void task_list_enqueue_fn(void *arg)
{
    sched_conc_ctx_t *ctx = (sched_conc_ctx_t *)arg;
    uint64_t fl = spin_lock_irqsave(&ctx->task_list_lock);
    CONC_SCHED_POINT("sched_task_list_held");
    spin_lock(&ctx->rq_lock[0]);
    ctx->rq_load[0]++;
    spin_unlock(&ctx->rq_lock[0]);
    spin_unlock_irqrestore(&ctx->task_list_lock, fl);
}

static void sched_hierarchy_setup(void *vctx)
{
    sched_conc_ctx_t *ctx = (sched_conc_ctx_t *)vctx;
    sched_dual_rq_setup(ctx);
    det_task_init(&ctx->tasks[2], 702);
    det_sched_add_fiber(task_list_enqueue_fn, ctx, &ctx->tasks[2]);
}

static bool sched_hierarchy_check(void *vctx)
{
    sched_conc_ctx_t *ctx = (sched_conc_ctx_t *)vctx;
    return (ctx->rq_load[0] + ctx->rq_load[1]) == 9;
}

static void test_sched_task_list_to_rq_order_random(void)
{
    sched_conc_ctx_t ctx;
    det_err_t err = det_sched_run_random(sched_hierarchy_setup, &ctx,
                                         0x5C8ED033ULL, 100,
                                         sched_hierarchy_check);
    if (err != DET_OK) {
        det_sched_dump_trace();
    }
    assert_eq(err, DET_OK);
    assert_eq(det_sched_last_runs(), 100);
}

static void bad_rq_to_task_list_fn(void *arg)
{
    sched_conc_ctx_t *ctx = (sched_conc_ctx_t *)arg;
    uint64_t fl = spin_lock_irqsave(&ctx->rq_lock[0]);
    spin_lock(&ctx->task_list_lock);
    spin_unlock(&ctx->task_list_lock);
    spin_unlock_irqrestore(&ctx->rq_lock[0], fl);
}

static void sched_bad_order_setup(void *vctx)
{
    sched_conc_ctx_t *ctx = (sched_conc_ctx_t *)vctx;
    memset(ctx, 0, sizeof(*ctx));
    spin_init(&ctx->task_list_lock);
    spin_init(&ctx->rq_lock[0]);
    det_task_init(&ctx->tasks[0], 710);
    det_task_init(&ctx->tasks[1], 711);
    det_sched_add_fiber(task_list_enqueue_fn, ctx, &ctx->tasks[0]);
    det_sched_add_fiber(bad_rq_to_task_list_fn, ctx, &ctx->tasks[1]);
}

static void test_sched_negative_inverted_order(void)
{
    sched_conc_ctx_t ctx;
    det_err_t err = det_sched_run_script(sched_bad_order_setup, &ctx, NULL, 0, NULL);
    assert_eq(err, DET_ERR_LOCKDEP_VIOLATION);
}

HOST_CASE(HOSTTEST_SUITE_ID, sched_dual_rq_address_order_dfs, conc_case_setup, test_sched_dual_rq_address_order_dfs, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, sched_task_list_to_rq_order_random, conc_case_setup, test_sched_task_list_to_rq_order_random, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, sched_negative_inverted_order, conc_case_setup, test_sched_negative_inverted_order, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
