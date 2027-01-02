#include <time/sleep.h>
#include <arch/irq.h>
#include <time/clocksource.h>
#include <time/clockevent.h>
#include <time/delay.h>
#include <time/timer.h>
#include <sync/wait.h>
#include <sync/lockdep.h>
#include <sched/task.h>
#include <stdbool.h>

static void ksleep_wake_cb(void *data)
{
    wait_queue_t *wq = (wait_queue_t *)data;
    if (wq)
        wait_queue_wake_all(wq);
}

static void ksleep_busy_fallback(uint64_t ms)
{
    while (ms > 0) {
        uint32_t chunk = (ms > 1000ULL) ? 1000U : (uint32_t)ms;
        mdelay(chunk);
        ms -= chunk;
    }
}

void ksleep_ms(uint64_t ms)
{
    if (ms == 0)
        return;

    /* Early boot (pre-scheduler or idle task PID 0): fall back to mdelay(). */
    if (!clocksource_active || !current || current->pid == 0) {
        ksleep_busy_fallback(ms);
        return;
    }

    ASSERT_CAN_SLEEP();

    uint64_t now_ns = clocksource_read_ns();
    uint64_t delta_ns = (ms > (UINT64_MAX / 1000000ULL))
                            ? (UINT64_MAX - now_ns)
                            : (ms * 1000000ULL);
    uint64_t deadline_ns = (delta_ns > UINT64_MAX - now_ns)
                               ? UINT64_MAX
                               : (now_ns + delta_ns);

    wait_queue_t wq;
    wait_queue_init(&wq);

    const uint64_t tick_ns = 1000000000ULL / OS01_TICK_HZ;
    for (;;) {
        now_ns = clocksource_read_ns();
        if (now_ns >= deadline_ns)
            break;

        uint64_t rem_ns = deadline_ns - now_ns;
        uint64_t ticks = (rem_ns + tick_ns - 1ULL) / tick_ns;
        if (ticks == 0)
            ticks = 1ULL;

        timer_t tmr;
        init_timer(&tmr, ksleep_wake_cb, &wq, ticks);
        wait_queue_arm(&wq);
        add_timer(&tmr);
        schedule();
        arch_local_irq_enable();
        del_timer_sync(&tmr);
        wait_queue_disarm_wq(&wq);
    }
}
