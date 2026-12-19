/* @os01-test
 * id: test_conc_mutex_futex
 * layer: host
 * subsystem: sync
 * timing: strict
 * tier: pr
 * link: conc-mutex-futex
 * framework: none
 * scenarios: [sync.conc.mutex_futex]
 */

#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <errno.h>

#include "det_conc_runtime.h"
#include <sync/mutex.h>
#include <sync/wait.h>
#include <sync/futex.h>
#include "test_framework.h"

/* ── 1. Production mutex_t 3-fiber contention (DFS) ──────────────────────── */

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

/* ── 2. Production mutex_lock_interruptible -EINTR + lockdep balance ─────── */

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
    /* Send signal to waiter and wake it while mutex is still held. */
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
        /* Production unlock runs on the holder (fiber 0); the
         * "mutex_pre_wake" point sits after owner=0 but before
         * wait_queue_wake_one, so switching to the waiter here makes it
         * observe the signal before the unlock's wake_one arrives. */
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

/* ── 3. Production futex wait/wake handshake (DFS) ───────────────────────── */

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

/* ── 4. Production futex timeout vs wake race (200 seeded random runs) ───── */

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
    /* 10ms = 1 tick at OS01_TICK_HZ=100 */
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

/* ── 5. Negative probe: skipped recheck triggers DET_ERR_LOST_WAKEUP ─────── */

typedef struct {
    wait_queue_t wq;
    volatile int ready;
    task_t       waiter;
    task_t       waker;
} buggy_wait_ctx_t;

static void buggy_waiter_fn(void *arg)
{
    buggy_wait_ctx_t *ctx = (buggy_wait_ctx_t *)arg;
    /* Deliberate bug: check condition BEFORE arming, then sleep without recheck! */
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

TEST_LIST_BEGIN
    TEST_ENTRY(test_mutex_contention_dfs),
    TEST_ENTRY(test_mutex_interruptible_signal),
    TEST_ENTRY(test_futex_wait_wake_dfs),
    TEST_ENTRY(test_futex_timeout_wake_race_random),
    TEST_ENTRY(test_negative_lost_wakeup_probe),
TEST_LIST_END

TEST_MAIN()
