/* @os01-test
 * id: test_conc_sched
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: pr
 * link: conc-sched
 * framework: none
 * scenarios: [sched.conc.rq_balance]
 */

#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#include "det_conc_runtime.h"
#include "test_framework.h"

/* Models OS01 scheduler lock hierarchy (kernel/sched/balance.c & exit.c):
 *   1. task_list_lock -> rq[cpu].lock
 *   2. Double-RQ migration: always lock min(rq_a, rq_b) at subclass 0, then
 *      spin_lock_nested(max(rq_a, rq_b), 1).
 */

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

/* ── 1. Symmetric dual-CPU migration (DFS) ───────────────────────────────── */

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
    /* Both rq_lock[0] and rq_lock[1] share a single lockdep class (same spin_init line). */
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

/* ── 2. task_list_lock -> rq_lock + dual-RQ balance (100 random runs) ────── */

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

/* ── 3. Negative probe: inverted rq_lock -> task_list_lock caught by lockdep */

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

TEST_LIST_BEGIN
    TEST_ENTRY(test_sched_dual_rq_address_order_dfs),
    TEST_ENTRY(test_sched_task_list_to_rq_order_random),
    TEST_ENTRY(test_sched_negative_inverted_order),
TEST_LIST_END

TEST_MAIN()
