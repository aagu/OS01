#include <acpi/acpi_wq.h>
#include <arch/irq.h>
#include <kernel.h>
#include <arch/spinlock.h>
#include <sync/wait.h>
#include <sync/lockdep.h>
#include <sched/task.h>
#include <memory/slab.h>
#include <log/log.h>
#include <errno.h>
#include <stddef.h>

typedef struct acpi_wq_chan_state {
    spinlock_T   lock;
    list_t       head;
    wait_queue_t waitq;
} acpi_wq_chan_state_t;

static acpi_wq_chan_state_t s_chans[2];
static wait_queue_t         s_irq_drain_wq;
static wait_queue_t         s_work_drain_wq;
static volatile uint64_t    s_irq_inflight;
static volatile uint64_t    s_work_outstanding;
static bool                 s_wq_queues_inited;
static bool                 s_wq_threads_started;

static void acpi_wq_init_queues_once(void)
{
    if (s_wq_queues_inited)
        return;

    for (unsigned i = 0; i < 2; i++) {
        spin_init(&s_chans[i].lock);
        list_init(&s_chans[i].head);
        wait_queue_init(&s_chans[i].waitq);
    }
    wait_queue_init(&s_irq_drain_wq);
    wait_queue_init(&s_work_drain_wq);
    __atomic_store_n(&s_irq_inflight, 0ULL, __ATOMIC_RELEASE);
    __atomic_store_n(&s_work_outstanding, 0ULL, __ATOMIC_RELEASE);
    s_wq_queues_inited = true;
}

static bool acpi_wq_pop_and_run(acpi_wq_chan_state_t *q)
{
    acpi_work_fn_t fn = NULL;
    void *ctx = NULL;

    uint64_t flags = spin_lock_irqsave(&q->lock);
    if (!list_is_empty(&q->head)) {
        list_t *node = list_next(&q->head);
        list_del_init(node);
        acpi_work_item_t *item = container_of(node, acpi_work_item_t, node);
        /*
         * Copy fn/ctx and clear queued BEFORE releasing lock and invoking fn,
         * so the callback is allowed to reuse or free `item` per uACPI 7.0.0.
         */
        fn = item->fn;
        ctx = item->ctx;
        item->fn = NULL;
        item->ctx = NULL;
        item->queued = false;
    }
    spin_unlock_irqrestore(&q->lock, flags);

    if (!fn)
        return false;

    fn(ctx);

    /*
     * Decrement work_outstanding ONLY after fn(ctx) returns so chained work
     * scheduled inside fn(ctx) keeps work_outstanding > 0 across the handoff.
     */
    uint64_t prev = __atomic_fetch_sub(&s_work_outstanding, 1ULL, __ATOMIC_ACQ_REL);
    if (prev == 1ULL)
        wait_queue_wake_all(&s_work_drain_wq);

    return true;
}

#ifndef OS01_HOST_TEST
static uint64_t acpi_wq_worker_fn(uint64_t arg)
{
    acpi_wq_chan_state_t *q = &s_chans[arg ? 1 : 0];

    for (;;) {
        if (acpi_wq_pop_and_run(q))
            continue;

        uint64_t flags = spin_lock_irqsave(&q->lock);
        if (!list_is_empty(&q->head)) {
            spin_unlock_irqrestore(&q->lock, flags);
            continue;
        }
        wait_queue_arm(&q->waitq);
        spin_unlock_irqrestore(&q->lock, flags);

        schedule();
        arch_local_irq_enable();
        wait_queue_disarm_wq(&q->waitq);
    }
    return 0;
}
#endif

int acpi_wq_init(void)
{
    acpi_wq_init_queues_once();
    if (s_wq_threads_started)
        return 0;

#ifndef OS01_HOST_TEST
    int gpe_pid = kernel_thread_on_cpu(acpi_wq_worker_fn, ACPI_WQ_GPE, 0U);
    if (gpe_pid < 0) {
        log_err("acpi_wq: failed to start CPU0 gpe_worker (%d)\n", gpe_pid);
        return gpe_pid;
    }

    struct task_struct *notify_task =
        create_kthread(acpi_wq_worker_fn, ACPI_WQ_NOTIFY, "acpi_notify");
    if (!notify_task) {
        log_err("acpi_wq: failed to start notify_worker\n");
        return -ENOMEM;
    }
#endif

    s_wq_threads_started = true;
    return 0;
}

acpi_work_item_t *acpi_wq_create_item(void)
{
    acpi_work_item_t *item =
        (acpi_work_item_t *)kmalloc(sizeof(acpi_work_item_t));
    if (!item)
        return NULL;

    list_init(&item->node);
    item->fn = NULL;
    item->ctx = NULL;
    item->queued = false;
    return item;
}

void acpi_wq_free_item(acpi_work_item_t *item)
{
    if (!item)
        return;
    kfree(item);
}

void acpi_wq_schedule(acpi_wq_channel_t ch, acpi_work_item_t *item,
                      acpi_work_fn_t fn, void *ctx)
{
    if (!item || !fn)
        return;

    acpi_wq_init_queues_once();
    acpi_wq_chan_state_t *q = &s_chans[(ch == ACPI_WQ_GPE) ? 0 : 1];

    uint64_t flags = spin_lock_irqsave(&q->lock);
    __atomic_fetch_add(&s_work_outstanding, 1ULL, __ATOMIC_ACQ_REL);
    item->fn = fn;
    item->ctx = ctx;
    item->queued = true;
    list_add_to_before(&q->head, &item->node);
    wait_queue_wake_one(&q->waitq);
    spin_unlock_irqrestore(&q->lock, flags);
}

void acpi_wq_irq_enter(void)
{
    __atomic_fetch_add(&s_irq_inflight, 1ULL, __ATOMIC_ACQ_REL);
}

void acpi_wq_irq_exit(void)
{
    uint64_t prev = __atomic_fetch_sub(&s_irq_inflight, 1ULL, __ATOMIC_ACQ_REL);
    if (prev == 1ULL && s_wq_queues_inited)
        wait_queue_wake_all(&s_irq_drain_wq);
}

int acpi_wq_wait_for_completion(void)
{
    if (!s_wq_queues_inited)
        return 0;

    ASSERT_CAN_SLEEP();

    /* Phase 1: drain all in-flight uACPI ISRs before checking queued work. */
    while (__atomic_load_n(&s_irq_inflight, __ATOMIC_ACQUIRE) != 0ULL) {
        wait_queue_arm(&s_irq_drain_wq);
        if (__atomic_load_n(&s_irq_inflight, __ATOMIC_ACQUIRE) != 0ULL) {
            schedule();
            arch_local_irq_enable();
        }
        wait_queue_disarm_wq(&s_irq_drain_wq);
    }

    /* Phase 2: drain all scheduled + chained work items. */
    while (__atomic_load_n(&s_work_outstanding, __ATOMIC_ACQUIRE) != 0ULL) {
        wait_queue_arm(&s_work_drain_wq);
        if (__atomic_load_n(&s_work_outstanding, __ATOMIC_ACQUIRE) != 0ULL) {
            schedule();
            arch_local_irq_enable();
        }
        wait_queue_disarm_wq(&s_work_drain_wq);
    }

    return 0;
}

uint64_t acpi_wq_irq_inflight_count(void)
{
    return __atomic_load_n(&s_irq_inflight, __ATOMIC_ACQUIRE);
}

uint64_t acpi_wq_work_outstanding_count(void)
{
    return __atomic_load_n(&s_work_outstanding, __ATOMIC_ACQUIRE);
}

#ifdef OS01_HOST_TEST
void acpi_wq_init_host_only(void)
{
    acpi_wq_init_queues_once();
}

bool acpi_wq_run_one(acpi_wq_channel_t ch)
{
    if (!s_wq_queues_inited)
        return false;
    return acpi_wq_pop_and_run(&s_chans[(ch == ACPI_WQ_GPE) ? 0 : 1]);
}

void acpi_wq_wait_and_run_one(acpi_wq_channel_t ch)
{
    acpi_wq_init_queues_once();
    acpi_wq_chan_state_t *q = &s_chans[(ch == ACPI_WQ_GPE) ? 0 : 1];
    for (;;) {
        if (acpi_wq_run_one(ch))
            return;
        uint64_t flags = spin_lock_irqsave(&q->lock);
        if (!list_is_empty(&q->head)) {
            spin_unlock_irqrestore(&q->lock, flags);
            continue;
        }
        wait_queue_arm(&q->waitq);
        spin_unlock_irqrestore(&q->lock, flags);
        schedule();
        arch_local_irq_enable();
        wait_queue_disarm_wq(&q->waitq);
    }
}

void acpi_wq_reset_for_test(void)
{
    s_wq_queues_inited = false;
    s_wq_threads_started = false;
    __atomic_store_n(&s_irq_inflight, 0ULL, __ATOMIC_RELEASE);
    __atomic_store_n(&s_work_outstanding, 0ULL, __ATOMIC_RELEASE);
}
#endif
