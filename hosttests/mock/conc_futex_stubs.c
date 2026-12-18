/* hosttests/mock/conc_futex_stubs.c — Host stubs for production kernel/sync/futex.c
 *
 * Supplies identity VA->PA mapping, user-range checks, and a lockdep-tracked
 * simulated timer queue so futex timeout + wake races exercise the exact
 * timer_lock vs bucket->lock ordering under det_sched.
 */

#include "det_conc_runtime.h"
#include <time/timer.h>

uint64_t volatile jiffies = 0;

static spinlock_T g_conc_timer_lock;
static list_t     g_conc_timer_list;
static bool       g_conc_timer_inited = false;

void conc_timer_reset(void)
{
    jiffies = 0;
    spin_init(&g_conc_timer_lock);
    list_init(&g_conc_timer_list);
    g_conc_timer_inited = true;
}

uint64_t arch_user_va_to_phys(mm_t *mm, uint64_t va)
{
    (void)mm;
    return va;
}

bool syscall_check_user_range(uint64_t addr, size_t len, bool write)
{
    (void)write;
    return addr != 0 && len > 0;
}

bool uaccess_addr_is_user(uint64_t addr)
{
    return addr != 0;
}

void init_timer(struct timer *timer, void (*func)(void *data), void *data,
                uint64_t expire_jiffies)
{
    if (!g_conc_timer_inited) {
        conc_timer_reset();
    }
    list_init(&timer->list);
    timer->func = func;
    timer->data = data;
    timer->expire_jiffies = jiffies + expire_jiffies;
    timer->active = 0;
    timer->running = 0;
    timer->type = TIMER_TYPE_GENERIC;
}

void add_timer(struct timer *timer)
{
    if (!g_conc_timer_inited) {
        conc_timer_reset();
    }
    uint64_t fl = spin_lock_irqsave(&g_conc_timer_lock);
    if (!timer->active) {
        list_add_to_before(&g_conc_timer_list, &timer->list);
        timer->active = 1;
    }
    spin_unlock_irqrestore(&g_conc_timer_lock, fl);
}

void del_timer_sync(struct timer *timer)
{
    if (!g_conc_timer_inited) {
        return;
    }
    uint64_t fl = spin_lock_irqsave(&g_conc_timer_lock);
    if (timer->active) {
        list_del_init(&timer->list);
        timer->active = 0;
    }
    spin_unlock_irqrestore(&g_conc_timer_lock, fl);
}

bool conc_timer_poll(void)
{
    if (!g_conc_timer_inited) {
        return false;
    }
    bool fired_any = false;
    jiffies++;

    for (;;) {
        struct timer *expired = NULL;
        uint64_t fl = spin_lock_irqsave(&g_conc_timer_lock);
        if (!list_is_empty(&g_conc_timer_list)) {
            struct timer *t = container_of(g_conc_timer_list.next, struct timer, list);
            if (jiffies >= t->expire_jiffies) {
                list_del_init(&t->list);
                t->active = 0;
                t->running = 1;
                expired = t;
            }
        }
        spin_unlock_irqrestore(&g_conc_timer_lock, fl);

        if (!expired) {
            break;
        }
        if (expired->func) {
            expired->func(expired->data);
        }
        expired->running = 0;
        fired_any = true;
    }
    return fired_any;
}
