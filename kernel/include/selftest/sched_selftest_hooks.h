#ifndef _SELFTEST_SCHED_SELFTEST_HOOKS_H
#define _SELFTEST_SCHED_SELFTEST_HOOKS_H

/*
 * Architecture-neutral scheduler selftest observation hooks.
 *
 * When OS01_SELFTEST && __aarch64__ is active, these forward to the
 * aarch64 scheduler/observer selftest probes (and keep the live-SP
 * assembly probe out of kernel/sched/kthread.c).  In all other builds
 * they compile to empty no-ops.
 */

#include <stdbool.h>
#include <stdint.h>
#include <memory/slab.h>

struct task_struct;

#if defined(OS01_SELFTEST) && defined(__aarch64__)

#include <selftest/aarch64_scheduler.h>
#include <selftest/aarch64_ap_scheduler.h>
#include <selftest/aarch64_sched_observer.h>

static inline void sched_hook_observe_scan_wake(struct task_struct *t)
{
    aarch64_sched_observe_scan_wake(t);
}

static inline void sched_hook_before_block_switch(struct task_struct *self)
{
    aarch64_sched_before_block_switch(self);
}

static inline void sched_hook_observe_nested_schedule(void)
{
    aarch64_sched_observe_nested_schedule();
}

static inline void sched_hook_observe_block_enqueue(struct task_struct *t)
{
    aarch64_sched_observe_block_enqueue(t);
}

static inline void sched_hook_observe_switch_tasks(struct task_struct *prev,
                                                   struct task_struct *next)
{
    aarch64_sched_observe_switch_tasks(prev, next);
}

static inline void sched_hook_observe_resource(void *ptr, unsigned kind,
                                               bool alloc)
{
    aarch64_sched_observe_resource(ptr, kind, alloc);
}

static inline uint64_t sched_hook_observe_free_begin(void *ptr, unsigned kind)
{
    return ptr ? aarch64_sched_observe_free_begin(ptr, kind) : 0;
}

static inline void sched_hook_observe_free_complete(uint64_t token)
{
    aarch64_sched_observe_free_complete(token);
}

static inline void sched_hook_observe_free(void *ptr, unsigned kind)
{
    uint64_t token = aarch64_sched_observe_free_begin(ptr, kind);
    kfree(ptr);
    aarch64_sched_observe_free_complete(token);
}

static inline void sched_hook_observe_reap(struct task_struct *actual_prev,
                                           size_t stack_size)
{
    uintptr_t live_sp;
    __asm__ __volatile__("mov %0, sp" : "=r"(live_sp));
    bool next_stack = live_sp < (uintptr_t)actual_prev ||
                      live_sp >= (uintptr_t)actual_prev + stack_size;
    aarch64_sched_observe_reap(actual_prev, next_stack);
}

#else

static inline void sched_hook_observe_scan_wake(struct task_struct *t)
{
    (void)t;
}

static inline void sched_hook_before_block_switch(struct task_struct *self)
{
    (void)self;
}

static inline void sched_hook_observe_nested_schedule(void) {}

static inline void sched_hook_observe_block_enqueue(struct task_struct *t)
{
    (void)t;
}

static inline void sched_hook_observe_switch_tasks(struct task_struct *prev,
                                                   struct task_struct *next)
{
    (void)prev;
    (void)next;
}

static inline void sched_hook_observe_resource(void *ptr, unsigned kind,
                                               bool alloc)
{
    (void)ptr;
    (void)kind;
    (void)alloc;
}

static inline uint64_t sched_hook_observe_free_begin(void *ptr, unsigned kind)
{
    (void)ptr;
    (void)kind;
    return 0;
}

static inline void sched_hook_observe_free_complete(uint64_t token)
{
    (void)token;
}

static inline void sched_hook_observe_free(void *ptr, unsigned kind)
{
    (void)kind;
    kfree(ptr);
}

static inline void sched_hook_observe_reap(struct task_struct *actual_prev,
                                           size_t stack_size)
{
    (void)actual_prev;
    (void)stack_size;
}

#endif

#endif /* _SELFTEST_SCHED_SELFTEST_HOOKS_H */
