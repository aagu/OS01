/* poll_clocksource_stub.c — host-test stub for clocksource globals.
 * The real poll/select paths call clocksource_read_ns() (inline) which
 * references these exported globals.  In the host harness we keep the
 * clocksource inactive so it falls back to the jiffies timeline. */
#include "poll_test_runtime.h"

spinlock_T task_list_lock = { .lock = 1 };
poll_test_task_union_t init_task_union = {
    .task = {
        .list = { &init_task_union.task.list, &init_task_union.task.list },
    },
};

list_t *task_list_next(list_t *pos)
{
    return pos->next;
}

/* signal_pgrp / task_send_signal are NOT stubbed here: the harness links
 * the PRODUCTION kernel/sched/signal.c (signal_production.o) so the
 * wait-interruption classification the poll/select syscalls use is the
 * real one.  The mock task list holds no member task, so the production
 * delivery path has nothing to deliver to. */

bool syscall_check_user_range(uint64_t addr, uint64_t len, bool writable)
{
    (void)writable;
    return len == 0 || addr != 0;
}

/* weak so test cases (e.g. test_poll_requested.c) can override
 * copy_to_user_ft_res with a tracking/instrumented version. */
__attribute__((weak)) ssize_t copy_to_user_ft_res(void *dst, const void *src, size_t n,
                            void (*on_fault)(void *), void *arg)
{
    (void)on_fault;
    (void)arg;
    memcpy(dst, src, n);
    return (ssize_t)n;
}

__attribute__((weak)) ssize_t copy_from_user_ft_res(void *dst, const void *src, size_t n,
                              void (*on_fault)(void *), void *arg)
{
    (void)on_fault;
    (void)arg;
    memcpy(dst, src, n);
    return (ssize_t)n;
}

/* wait_queue_arm / wait_queue_disarm — real-semantics defaults so
 * the production do_poll_core compiles into any host test binary
 * that links POLL_PRODUCTION_OBJS without do_poll_core regressing
 * on the wait_queue_* API.  Marked weak so a test TU that wants
 * instrumentation (e.g. test_poll_waitqueue_handshake.c) can
 * override with its own definition without a linker collision. */
__attribute__((weak)) void wait_queue_arm(wait_queue_t *wq)
{
    uint64_t flags = spin_lock_irqsave(&wq->lock);
    list_add_to_before(&wq->head, &current->io_wait_node);
    current->state = TASK_INTERRUPTIBLE;
    spin_unlock_irqrestore(&wq->lock, flags);
}

__attribute__((weak)) void wait_queue_disarm(void)
{
    if (!list_is_empty(&current->io_wait_node))
        list_del_init(&current->io_wait_node);
    current->state = TASK_RUNNING;
}

__attribute__((weak)) void wait_queue_disarm_wq(wait_queue_t *wq)
{
    if (!wq) {
        wait_queue_disarm();
        return;
    }
    uint64_t flags = spin_lock_irqsave(&wq->lock);
    if (!list_is_empty(&current->io_wait_node))
        list_del_init(&current->io_wait_node);
    current->state = TASK_RUNNING;
    spin_unlock_irqrestore(&wq->lock, flags);
}

bool     clocksource_active = false;
uint32_t clocksource_mult   = 0;
uint32_t clocksource_shift  = 0;

/* poll.c's arch-neutral facade now resolves through the extern
 * arch_clocksource_read_ns (mm-architecture-boundaries follow-up).
 * The harness does not link the real clocksource TU; with the
 * inactive clocksource globals above, mirror the production
 * jiffies-fallback timeline here. */
uint64_t arch_clocksource_read_ns(void)
{
    extern volatile uint64_t jiffies;
    /* production fallback: jiffies tick = 10 ms */
    return (uint64_t)jiffies * 10000000ULL;
}
