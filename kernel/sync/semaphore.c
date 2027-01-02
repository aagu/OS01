#include <sync/semaphore.h>
#include <arch/irq.h>
#include <sync/lockdep.h>
#include <time/clocksource.h>
#include <time/clockevent.h>
#include <time/timer.h>
#include <sched/task.h>
#include <errno.h>

static void ksem_timeout_wake_cb(void *data)
{
    wait_queue_t *wq = (wait_queue_t *)data;
    if (wq)
        wait_queue_wake_all(wq);
}

static uint64_t ksem_ns_to_ticks_ceil(uint64_t ns)
{
    const uint64_t tick_ns = 1000000000ULL / OS01_TICK_HZ;
    if (ns == 0)
        return 1ULL;
    uint64_t ticks = (ns + tick_ns - 1ULL) / tick_ns;
    return ticks ? ticks : 1ULL;
}

void ksem_init(ksem_t *sem, uint64_t initial_units)
{
    if (!sem)
        return;

    /* Shared LOCKDEP_KIND_SPIN classes per call site (never per-instance). */
    spin_init(&sem->lock);
    sem->count = initial_units;
    wait_queue_init(&sem->wq);
}

void ksem_up(ksem_t *sem)
{
    if (!sem)
        return;

    uint64_t flags = spin_lock_irqsave(&sem->lock);
    if (sem->count < UINT64_MAX)
        sem->count++;
    wait_queue_wake_one(&sem->wq);
    spin_unlock_irqrestore(&sem->lock, flags);
}

uint64_t ksem_count(ksem_t *sem)
{
    if (!sem)
        return 0;

    uint64_t flags = spin_lock_irqsave(&sem->lock);
    uint64_t c = sem->count;
    spin_unlock_irqrestore(&sem->lock, flags);
    return c;
}

int ksem_down_timeout(ksem_t *sem, uint16_t timeout_ms)
{
    if (!sem)
        return -EINVAL;

    if (timeout_ms != 0)
        ASSERT_CAN_SLEEP();

    /* Fast path: atomic try-acquire without touching wait_queue or scheduler. */
    uint64_t flags = spin_lock_irqsave(&sem->lock);
    if (sem->count > 0) {
        sem->count--;
        spin_unlock_irqrestore(&sem->lock, flags);
        return 0;
    }
    spin_unlock_irqrestore(&sem->lock, flags);

    if (timeout_ms == 0)
        return -ETIMEDOUT;

    bool infinite = (timeout_ms == KSEM_TIMEOUT_INFINITE);
    uint64_t deadline_ns = 0;
    if (!infinite) {
        uint64_t now_ns = clocksource_read_ns();
        uint64_t delta_ns = (uint64_t)timeout_ms * 1000000ULL;
        deadline_ns = (delta_ns > UINT64_MAX - now_ns) ? UINT64_MAX
                                                       : (now_ns + delta_ns);
    }

    for (;;) {
        flags = spin_lock_irqsave(&sem->lock);
        if (sem->count > 0) {
            sem->count--;
            spin_unlock_irqrestore(&sem->lock, flags);
            return 0;
        }

        if (!infinite && clocksource_read_ns() >= deadline_ns) {
            spin_unlock_irqrestore(&sem->lock, flags);
            return -ETIMEDOUT;
        }

        /*
         * Arm wait_queue while still holding sem->lock (Level 1 -> Level 2)
         * so a concurrent ksem_up() cannot miss this waiter, then release
         * sem->lock BEFORE calling add_timer() or schedule().
         */
        wait_queue_arm(&sem->wq);
        spin_unlock_irqrestore(&sem->lock, flags);

        if (!infinite) {
            uint64_t now_ns = clocksource_read_ns();
            if (now_ns < deadline_ns) {
                timer_t tmr;
                uint64_t ticks = ksem_ns_to_ticks_ceil(deadline_ns - now_ns);
                init_timer(&tmr, ksem_timeout_wake_cb, &sem->wq, ticks);
                add_timer(&tmr);
                schedule();
                arch_local_irq_enable();
                del_timer_sync(&tmr);
            }
        } else {
            schedule();
            arch_local_irq_enable();
        }

        wait_queue_disarm_wq(&sem->wq);
    }
}
