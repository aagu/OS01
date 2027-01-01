#ifndef _KERNEL_TIMER_H
#define _KERNEL_TIMER_H

#include <stdint.h>
#include <list.h>

struct task_struct;

extern uint64_t volatile jiffies;

enum timer_node_type {
    TIMER_TYPE_GENERIC = 0,
    TIMER_TYPE_ITIMER_REAL = 1,
};

struct timer
{
    list_t list;
    uint64_t expire_jiffies;
    void (* func)(void * data);
    void * data;
    int active;          // 1 while linked in the timer list
    int running;         // 1 while the callback is executing
    int type;            // enum timer_node_type
};

#if !defined(OS01_HOST_TEST) || !defined(__timer_t_defined)
typedef struct timer timer_t;
#endif

extern struct timer timer_list_head;

struct timer * create_timer(void (* func)(void * data), void * data, uint64_t expire_jiffies);
void init_timer(struct timer *timer, void (*func)(void *data), void *data,
                uint64_t expire_jiffies);
void timer_init();
void do_timer(void *data);
void add_timer(struct timer * timer);
void timer_rearm_if_idle(timer_t *timer, uint64_t delay_ticks);
void timer_mod(struct timer *timer, uint64_t delay_ticks);
void del_timer(struct timer * timer);
void del_timer_sync(struct timer *timer);
void destroy_timer(struct timer *timer);
int timer_has_expired(uint64_t now);
void timer_tick_advance_jiffies(void);
void timer_tick_check_sirq(void);
int itimer_real_set(struct task_struct *t, uint64_t delay_ns, uint64_t interval_ns,
                    uint64_t *old_ns, uint64_t *old_interval_ns);
void itimer_real_get(struct task_struct *t, uint64_t *remaining_ns,
                     uint64_t *interval_ns);
void itimer_real_disarm(struct task_struct *t);

#endif
