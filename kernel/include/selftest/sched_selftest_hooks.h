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

/* ── AP scheduler wake-variant timing hooks (AARCH64_AP_SCHED_WAKE_TEST) ── */
#if defined(OS01_SELFTEST) && defined(__aarch64__) && defined(AARCH64_AP_SCHED_WAKE_TEST)

static inline void sched_hook_before_finish_switch(struct task_struct *prev)
{
    aarch64_ap_sched_before_finish(prev);
}

static inline void sched_hook_finish_enqueued(struct task_struct *prev)
{
    aarch64_ap_sched_finish_enqueued(prev);
}

static inline bool sched_hook_skip_blocker_scan(struct task_struct *t)
{
    return aarch64_ap_sched_skip_scan(t);
}

static inline void sched_hook_ap_scan_woke(struct task_struct *t)
{
    aarch64_ap_sched_scan_woke(t);
}

static inline void sched_hook_after_dequeue(struct task_struct *t)
{
    aarch64_ap_sched_after_dequeue(t);
}

#else

static inline void sched_hook_before_finish_switch(struct task_struct *prev)
{
    (void)prev;
}

static inline void sched_hook_finish_enqueued(struct task_struct *prev)
{
    (void)prev;
}

static inline bool sched_hook_skip_blocker_scan(struct task_struct *t)
{
    (void)t;
    return false;
}

static inline void sched_hook_ap_scan_woke(struct task_struct *t)
{
    (void)t;
}

static inline void sched_hook_after_dequeue(struct task_struct *t)
{
    (void)t;
}

#endif

/* ── User runtime / migration selftest hooks (AARCH64_USER_RUNTIME_TEST) ── */
#ifdef AARCH64_USER_RUNTIME_TEST

#include <selftest/aarch64_user_runtime.h>

static inline bool sched_hook_migration_veto(const struct task_struct *t)
{
    return aarch64_user_runtime_test_migration_veto(t);
}

#else

static inline bool sched_hook_migration_veto(const struct task_struct *t)
{
    (void)t;
    return false;
}

#endif

#ifdef AARCH64_USER_RUNTIME_CASE_MIGRATION

static inline void sched_hook_note_mig_commit(const struct task_struct *t,
                                              uint32_t src_cpu,
                                              uint32_t dst_cpu)
{
    aarch64_user_mig_note_commit(t, src_cpu, dst_cpu);
}

static inline void sched_hook_note_mig_tail(const struct task_struct *prev)
{
    aarch64_user_mig_note_tail(prev);
}

static inline void sched_hook_note_sched_entry(uint32_t cpu, bool is_idle,
                                               uint32_t need_resched)
{
    aarch64_user_mig_note_sched_entry(cpu, is_idle, need_resched);
}

static inline void sched_hook_note_mig_pick(const struct task_struct *next,
                                            uint32_t cpu)
{
    aarch64_user_mig_note_pick(next, cpu);
}

static inline void sched_hook_note_wait_status(int req_pid, int child_pid,
                                               int exit_code, int copy_rc)
{
    aarch64_user_mig_note_wait_status(req_pid, child_pid, exit_code, copy_rc);
}

#else

static inline void sched_hook_note_mig_commit(const struct task_struct *t,
                                              uint32_t src_cpu,
                                              uint32_t dst_cpu)
{
    (void)t;
    (void)src_cpu;
    (void)dst_cpu;
}

static inline void sched_hook_note_mig_tail(const struct task_struct *prev)
{
    (void)prev;
}

static inline void sched_hook_note_sched_entry(uint32_t cpu, bool is_idle,
                                               uint32_t need_resched)
{
    (void)cpu;
    (void)is_idle;
    (void)need_resched;
}

static inline void sched_hook_note_mig_pick(const struct task_struct *next,
                                            uint32_t cpu)
{
    (void)next;
    (void)cpu;
}

static inline void sched_hook_note_wait_status(int req_pid, int child_pid,
                                               int exit_code, int copy_rc)
{
    (void)req_pid;
    (void)child_pid;
    (void)exit_code;
    (void)copy_rc;
}

#endif

#endif /* _SELFTEST_SCHED_SELFTEST_HOOKS_H */
