#ifndef _KERNEL_TIMER_H
#define _KERNEL_TIMER_H

#include <stdint.h>

struct timer {
    uint64_t expire_jiffies;
    void (*func)(void *data);
    void *data;
    int active;
    int running;
    int type;
};

static uint64_t volatile jiffies = 0;

static inline void init_timer(struct timer *t, void (*func)(void *data),
                              void *data, uint64_t expire_jiffies)
{
    if (!t) return;
    t->func = func;
    t->data = data;
    t->expire_jiffies = jiffies + expire_jiffies;
    t->active = 0;
    t->running = 0;
    t->type = 0;
}

static inline void timer_mod(struct timer *t, uint64_t delay_ticks)
{
    if (!t) return;
    t->expire_jiffies = jiffies + delay_ticks;
    t->active = 1;
}

static inline void del_timer(struct timer *t)
{
    if (!t) return;
    t->active = 0;
}

static inline void del_timer_sync(struct timer *t)
{
    del_timer(t);
}

#endif
