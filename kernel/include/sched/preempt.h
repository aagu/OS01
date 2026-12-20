#ifndef OS01_SCHED_PREEMPT_H
#define OS01_SCHED_PREEMPT_H

#include <stdint.h>

/* The scheduler cannot switch CPUs between disable and the matching enable.
 * The last enable permits rescheduling at the next safe return point. It
 * must not yield here: callers may still be in IRQ or scheduler context. */
#if defined(OS01_HOST_TEST) || __STDC_HOSTED__
/* Hosted fixtures have no kernel CPU or interrupt-return scheduler. */
static inline void preempt_disable(void) {}
static inline void preempt_enable(void) {}
static inline uint32_t preempt_count(void) { return 0; }
#else
void preempt_disable(void);
void preempt_enable(void);
uint32_t preempt_count(void);
#endif

#endif
