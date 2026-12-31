#ifndef OS01_SCHED_PREEMPT_H
#define OS01_SCHED_PREEMPT_H

#include <stdbool.h>
#include <stdint.h>

/* The scheduler cannot switch CPUs between disable and the matching enable.
 * The last enable permits rescheduling at the next safe return point. It
 * must not yield here: callers may still be in IRQ or scheduler context. */
#if (defined(OS01_HOST_TEST) || __STDC_HOSTED__) && !defined(CONFIG_KERNEL_LOCKDEP)
/* Non-lockdep hosted fixtures have no kernel CPU or interrupt-return scheduler. */
static inline void preempt_disable(void) {}
static inline void preempt_enable(void) {}
static inline uint32_t preempt_count(void) { return 0; }
static inline void irq_enter(void) {}
static inline void irq_exit(void) {}
static inline uint32_t irq_depth(void) { return 0; }
static inline void softirq_enter(void) {}
static inline void softirq_exit(void) {}
static inline uint32_t softirq_depth(void) { return 0; }
#else
void preempt_disable(void);
void preempt_enable(void);
uint32_t preempt_count(void);
void irq_enter(void);
void irq_exit(void);
uint32_t irq_depth(void);
void softirq_enter(void);
void softirq_exit(void);
uint32_t softirq_depth(void);
#endif

static inline bool in_hardirq(void)
{
    return irq_depth() != 0u;
}

static inline bool in_softirq(void)
{
    return softirq_depth() != 0u;
}

static inline bool in_atomic(void)
{
    return preempt_count() != 0u || in_hardirq() || in_softirq();
}

#endif
