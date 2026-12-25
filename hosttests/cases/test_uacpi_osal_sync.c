/* @os01-test
 * id: test_uacpi_osal_sync
 * layer: host
 * subsystem: drivers
 * timing: strict
 * tier: pr
 * link: uacpi-osal-sync
 * framework: none
 * scenarios: [acpi.uacpi.osal_sync]
 */

/*
 * Host unit & deterministic concurrency + mini-lockdep test for AML-2:
 *   - kernel/sync/semaphore.c  (ksem_t: 64-bit counting, saturation, timeout, lockdep)
 *   - kernel/acpi/acpi_wq.c    (pre-allocated work item reuse/free, 2-phase irq_inflight drain)
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "det_conc_runtime.h"
#include <sync/semaphore.h>
#include <sync/wait.h>
#include <sync/lockdep.h>
#include <time/clockevent.h>
#include <acpi/acpi_wq.h>
#include "test_framework.h"

/* ── Minimal host stubs for semaphore.c + acpi_wq.c ── */
extern uint64_t volatile jiffies;
int g_log_level = 0;

void _log_err_impl(const char *fmt, ...)
{
    (void)fmt;
}

uint64_t clocksource_read_ns(void)
{
    return jiffies * (1000000000ULL / OS01_TICK_HZ);
}

int kernel_thread_on_cpu(uint64_t (*fn)(uint64_t), uint64_t arg, uint32_t cpu_id)
{
    (void)fn;
    (void)arg;
    (void)cpu_id;
    return 100;
}

struct task_struct *create_kthread(uint64_t (*fn)(uint64_t), uint64_t arg, const char *name)
{
    (void)fn;
    (void)arg;
    (void)name;
    static task_t dummy;
    return &dummy;
}

/* ── Test 1: ksem_t unbounded 64-bit count, saturation, timeout==0 fast path ── */
static void test_ksem_unbounded_and_saturation(void)
{
    lockdep_reset();
    conc_timer_reset();

    ksem_t sem;
    ksem_init(&sem, 0);
    assert_eq(ksem_count(&sem), 0ULL);

    /* Non-blocking fast path when empty -> -ETIMEDOUT */
    assert_eq(ksem_down_timeout(&sem, 0), -ETIMEDOUT);

    /* Unbounded counting (> 1, NOT binary!) */
    for (int i = 0; i < 5; i++)
        ksem_up(&sem);
    assert_eq(ksem_count(&sem), 5ULL);

    for (int i = 0; i < 5; i++)
        assert_eq(ksem_down_timeout(&sem, 0), 0);
    assert_eq(ksem_count(&sem), 0ULL);
    assert_eq(ksem_down_timeout(&sem, 0), -ETIMEDOUT);

    /* Saturation at UINT64_MAX without wrap-around */
    ksem_init(&sem, UINT64_MAX - 1ULL);
    ksem_up(&sem);
    assert_eq(ksem_count(&sem), UINT64_MAX);
    ksem_up(&sem);
    assert_eq(ksem_count(&sem), UINT64_MAX);

    assert_eq(ksem_down_timeout(&sem, 0), 0);
    assert_eq(ksem_count(&sem), UINT64_MAX - 1ULL);
    assert_eq(lockdep_violation_count(), 0U);
}

/* ── Test 2: ksem_t deterministic concurrency (producer/consumer, no lost wakeup) ── */
typedef struct {
    ksem_t sem;
    task_t tasks[2];
    int    consumed;
    int    rc0;
    int    rc1;
} ksem_pc_ctx_t;

static void ksem_consumer_fiber(void *arg)
{
    ksem_pc_ctx_t *ctx = (ksem_pc_ctx_t *)arg;
    ctx->rc0 = ksem_down_timeout(&ctx->sem, KSEM_TIMEOUT_INFINITE);
    if (ctx->rc0 == 0)
        ctx->consumed++;
    CONC_SCHED_POINT("ksem_between_downs");
    ctx->rc1 = ksem_down_timeout(&ctx->sem, KSEM_TIMEOUT_INFINITE);
    if (ctx->rc1 == 0)
        ctx->consumed++;
}

static void ksem_producer_fiber(void *arg)
{
    ksem_pc_ctx_t *ctx = (ksem_pc_ctx_t *)arg;
    CONC_SCHED_POINT("ksem_before_up1");
    ksem_up(&ctx->sem);
    CONC_SCHED_POINT("ksem_before_up2");
    ksem_up(&ctx->sem);
}

static void ksem_pc_setup(void *raw)
{
    ksem_pc_ctx_t *ctx = (ksem_pc_ctx_t *)raw;
    memset(ctx, 0, sizeof(*ctx));
    det_sched_set_timer_poll(NULL);
    conc_timer_reset();
    ksem_init(&ctx->sem, 0);
    det_task_init(&ctx->tasks[0], 10);
    det_task_init(&ctx->tasks[1], 11);
    det_sched_add_fiber(ksem_consumer_fiber, ctx, &ctx->tasks[0]);
    det_sched_add_fiber(ksem_producer_fiber, ctx, &ctx->tasks[1]);
}

static bool ksem_pc_post(void *raw)
{
    ksem_pc_ctx_t *ctx = (ksem_pc_ctx_t *)raw;
    return ctx->rc0 == 0 && ctx->rc1 == 0 && ctx->consumed == 2 &&
           ksem_count(&ctx->sem) == 0ULL && lockdep_violation_count() == 0U;
}

static void test_ksem_conc_producer_consumer(void)
{
    ksem_pc_ctx_t ctx;
    det_err_t err = det_sched_run_dfs(ksem_pc_setup, &ctx, 4, 256, ksem_pc_post);
    assert_eq((int)err, (int)DET_OK);
    err = det_sched_run_random(ksem_pc_setup, &ctx, 0xAC12ULL, 64, ksem_pc_post);
    assert_eq((int)err, (int)DET_OK);
}

/* ── Test 3: ksem_t timed wait expires cleanly under timer poll + lockdep ── */
typedef struct {
    ksem_t sem;
    task_t task;
    int    rc;
} ksem_to_ctx_t;

static void ksem_timeout_fiber(void *arg)
{
    ksem_to_ctx_t *ctx = (ksem_to_ctx_t *)arg;
    ctx->rc = ksem_down_timeout(&ctx->sem, 10);
}

static void ksem_to_setup(void *raw)
{
    ksem_to_ctx_t *ctx = (ksem_to_ctx_t *)raw;
    memset(ctx, 0, sizeof(*ctx));
    conc_timer_reset();
    det_sched_set_timer_poll(conc_timer_poll);
    ksem_init(&ctx->sem, 0);
    det_task_init(&ctx->task, 20);
    det_sched_add_fiber(ksem_timeout_fiber, ctx, &ctx->task);
}

static bool ksem_to_post(void *raw)
{
    ksem_to_ctx_t *ctx = (ksem_to_ctx_t *)raw;
    return ctx->rc == -ETIMEDOUT && jiffies >= 1ULL &&
           lockdep_violation_count() == 0U;
}

static void test_ksem_conc_timeout(void)
{
    ksem_to_ctx_t ctx;
    det_err_t err = det_sched_run_dfs(ksem_to_setup, &ctx, 2, 16, ksem_to_post);
    assert_eq((int)err, (int)DET_OK);
}

/* ── Test 4: acpi_wq pre-allocated item reuse and free inside callback ── */
typedef struct {
    acpi_work_item_t *item;
    int               runs;
    bool              freed;
} wq_reuse_ctx_t;

static void wq_reuse_cb(void *raw)
{
    wq_reuse_ctx_t *ctx = (wq_reuse_ctx_t *)raw;
    ctx->runs++;
    if (ctx->runs == 1) {
        /* Re-enqueue the exact same pre-allocated item from inside its callback. */
        acpi_wq_schedule(ACPI_WQ_GPE, ctx->item, wq_reuse_cb, ctx);
    } else {
        /* Free the item from inside its callback (uACPI 7.0.0 contract). */
        acpi_wq_free_item(ctx->item);
        ctx->item = NULL;
        ctx->freed = true;
    }
}

static void test_acpi_wq_prealloc_reuse_and_free(void)
{
    lockdep_reset();
    acpi_wq_reset_for_test();
    acpi_wq_init_host_only();

    wq_reuse_ctx_t ctx = { .item = acpi_wq_create_item(), .runs = 0, .freed = false };
    assert_true(ctx.item != NULL);

    acpi_wq_schedule(ACPI_WQ_GPE, ctx.item, wq_reuse_cb, &ctx);
    assert_eq(acpi_wq_work_outstanding_count(), 1ULL);

    /* Run 1: re-enqueues same item, so outstanding stays 1 after callback returns. */
    assert_true(acpi_wq_run_one(ACPI_WQ_GPE));
    assert_eq(ctx.runs, 1);
    assert_eq(acpi_wq_work_outstanding_count(), 1ULL);

    /* Run 2: frees item inside callback; outstanding drops to 0. */
    assert_true(acpi_wq_run_one(ACPI_WQ_GPE));
    assert_eq(ctx.runs, 2);
    assert_true(ctx.freed);
    assert_eq(acpi_wq_work_outstanding_count(), 0ULL);
    assert_false(acpi_wq_run_one(ACPI_WQ_GPE));
    assert_eq(lockdep_violation_count(), 0U);
}

/* ── Test 5: acpi_wq 2-phase drain (irq_inflight -> work_outstanding + chained work) ── */
typedef struct {
    task_t            tasks[4];
    ksem_t            isr_entered;
    acpi_work_item_t *item_a;
    acpi_work_item_t *item_b;
    volatile int      ran_a;
    volatile int      ran_b;
    volatile int      isr_done;
    int               wait_rc;
    bool              saw_both_after_wait;
    uint64_t          inflight_after_wait;
    uint64_t          outstanding_after_wait;
} wq_drain_ctx_t;

static void wq_work_b(void *raw)
{
    wq_drain_ctx_t *ctx = (wq_drain_ctx_t *)raw;
    ctx->ran_b = 1;
}

static void wq_work_a(void *raw)
{
    wq_drain_ctx_t *ctx = (wq_drain_ctx_t *)raw;
    ctx->ran_a = 1;
    /* Chain work B onto NOTIFY queue before returning from A. */
    acpi_wq_schedule(ACPI_WQ_NOTIFY, ctx->item_b, wq_work_b, ctx);
}

static void wq_isr_fiber(void *raw)
{
    wq_drain_ctx_t *ctx = (wq_drain_ctx_t *)raw;
    acpi_wq_irq_enter();
    ksem_up(&ctx->isr_entered);
    CONC_SCHED_POINT("wq_inside_isr_before_sched");
    acpi_wq_schedule(ACPI_WQ_GPE, ctx->item_a, wq_work_a, ctx);
    CONC_SCHED_POINT("wq_inside_isr_after_sched");
    acpi_wq_irq_exit();
    ctx->isr_done = 1;
}

static void wq_gpe_worker_fiber(void *raw)
{
    (void)raw;
    acpi_wq_wait_and_run_one(ACPI_WQ_GPE);
}

static void wq_notify_worker_fiber(void *raw)
{
    (void)raw;
    acpi_wq_wait_and_run_one(ACPI_WQ_NOTIFY);
}

static void wq_waiter_fiber(void *raw)
{
    wq_drain_ctx_t *ctx = (wq_drain_ctx_t *)raw;
    /* Block cleanly until ISR has entered so waiter observes in-flight ISR or work. */
    (void)ksem_down_timeout(&ctx->isr_entered, KSEM_TIMEOUT_INFINITE);
    ctx->wait_rc = acpi_wq_wait_for_completion();
    ctx->saw_both_after_wait = (ctx->isr_done != 0 && ctx->ran_a != 0 && ctx->ran_b != 0);
    ctx->inflight_after_wait = acpi_wq_irq_inflight_count();
    ctx->outstanding_after_wait = acpi_wq_work_outstanding_count();
}

static void wq_drain_setup(void *raw)
{
    wq_drain_ctx_t *ctx = (wq_drain_ctx_t *)raw;
    memset(ctx, 0, sizeof(*ctx));
    det_sched_set_timer_poll(NULL);
    conc_timer_reset();
    acpi_wq_reset_for_test();
    acpi_wq_init_host_only();
    ksem_init(&ctx->isr_entered, 0);
    ctx->item_a = acpi_wq_create_item();
    ctx->item_b = acpi_wq_create_item();
    det_task_init(&ctx->tasks[0], 30);
    det_task_init(&ctx->tasks[1], 31);
    det_task_init(&ctx->tasks[2], 32);
    det_task_init(&ctx->tasks[3], 33);
    det_sched_add_fiber(wq_isr_fiber, ctx, &ctx->tasks[0]);
    det_sched_add_fiber(wq_gpe_worker_fiber, ctx, &ctx->tasks[1]);
    det_sched_add_fiber(wq_notify_worker_fiber, ctx, &ctx->tasks[2]);
    det_sched_add_fiber(wq_waiter_fiber, ctx, &ctx->tasks[3]);
}

static bool wq_drain_post(void *raw)
{
    wq_drain_ctx_t *ctx = (wq_drain_ctx_t *)raw;
    acpi_wq_free_item(ctx->item_a);
    acpi_wq_free_item(ctx->item_b);
    return ctx->wait_rc == 0 && ctx->saw_both_after_wait &&
           ctx->inflight_after_wait == 0ULL &&
           ctx->outstanding_after_wait == 0ULL &&
           lockdep_violation_count() == 0U;
}

static void test_acpi_wq_two_phase_drain(void)
{
    wq_drain_ctx_t ctx;
    det_err_t err = det_sched_run_dfs(wq_drain_setup, &ctx, 3, 256, wq_drain_post);
    assert_eq((int)err, (int)DET_OK);
    err = det_sched_run_random(wq_drain_setup, &ctx, 0xA0B1C2D3ULL, 64, wq_drain_post);
    assert_eq((int)err, (int)DET_OK);
}

HOST_CASE(uacpi_osal_sync, test_ksem_unbounded_and_saturation, NULL, test_ksem_unbounded_and_saturation, NULL);
HOST_CASE(uacpi_osal_sync, test_ksem_conc_producer_consumer, NULL, test_ksem_conc_producer_consumer, NULL);
HOST_CASE(uacpi_osal_sync, test_ksem_conc_timeout, NULL, test_ksem_conc_timeout, NULL);
HOST_CASE(uacpi_osal_sync, test_acpi_wq_prealloc_reuse_and_free, NULL, test_acpi_wq_prealloc_reuse_and_free, NULL);
HOST_CASE(uacpi_osal_sync, test_acpi_wq_two_phase_drain, NULL, test_acpi_wq_two_phase_drain, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
