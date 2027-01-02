#include "test_cpu_capacity.h"
/* Host-only runtime surface for compiling the REAL
 * kernel/sched/accounting.c (monitor plan Task 2).
 *
 * Pattern follows gfx_test_runtime.h / tlb_test_runtime.h: heavyweight
 * kernel headers are skipped via their include guards and a small
 * controlled surface is provided instead, so the fixture drives the
 * production accounting code, not a mock of it.
 *
 * Two compilation modes:
 *   - PRODUCTION OBJECT (kernel/sched/accounting.c): this header is the
 *     only preinclude; it provides the whole platform surface with a
 *     test-controlled cpu_id() / percpu_data[] / current.
 *   - TEST TU (test_accounting_suite.c): FRAMEWORK_INC preincludes
 *     test_platform.h FIRST (its TEST_PLATFORM_H guard is then set and
 *     its TEST_MAX_CPUS / spinlock stubs with the poll_test_spinlock_acquire
 *     observation hook / percpu_t are reused); this header then only
 *     adds the task_t fixture type and the test-control externs.
 */
#ifndef ACCOUNTING_TEST_RUNTIME_H
#define ACCOUNTING_TEST_RUNTIME_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

/* Minimal task surface (test_platform.h does not define task_t):
 * accounting.c touches runtime_ticks, flags, utime_ticks, stime_ticks,
 * and itimer_virt_prof_tick touches it_virt/prof_* and signal. */
#ifndef PF_KTHREAD
#define PF_KTHREAD (1 << 0)
#endif
typedef struct task_struct {
    uint64_t runtime_ticks;
    uint64_t flags;
    uint64_t signal;
    uint64_t utime_ticks;
    uint64_t stime_ticks;
    uint64_t it_virt_expire_ticks;
    uint64_t it_virt_interval_ticks;
    uint64_t it_prof_expire_ticks;
    uint64_t it_prof_interval_ticks;
} task_t;

#ifdef TEST_PLATFORM_H
/* ── Test TU: platform surface already provided by test_platform.h ──
 * (TEST_MAX_CPUS, spinlock_T + spin_* stubs, percpu_t with scheduler_ok /
 * online / idle fields, extern uint32_t num_cpus).  Only the control
 * externs are needed here. */
extern volatile uint32_t accounting_test_cpu;
#else
/* ── Production object: provide the whole surface ── */

/* Skip the real kernel headers via their include guards. */
#define KERNEL_TASK_H
#ifndef SIG_BIT
#define SIG_BIT(sig) (1ULL << ((unsigned)((sig) - 1)))
#endif
#define _KERNEL_PERCPU_H
#define _KERNEL_SLAB_H    /* P3: usage[] is heap-allocated now; the
                             test TU supplies kzalloc/kfree. */

/* P3 (remove-nr-cpus): sched_accounting_init() allocates the usage
 * table through the slab surface this mock short-circuits. */
void *kzalloc(size_t size);
size_t kfree(void *address);

#include <config/limits.h>

/* Spinlock stub — same shape/guard contract as test_platform.h. */
#ifndef OS01_HOST_SPINLOCK_T_PROVIDED
#define OS01_HOST_SPINLOCK_T_PROVIDED
typedef struct { unsigned long lock; } spinlock_T;
#ifndef SPINLOCK_INIT
#define SPINLOCK_INIT { .lock = 1UL }
#endif
static inline void raw_spin_init(spinlock_T *l) { l->lock = 1UL; }
static inline _Bool raw_spin_is_locked(const spinlock_T *l) { return __atomic_load_n(&l->lock, __ATOMIC_ACQUIRE) != 1UL; }
static inline _Bool spin_is_locked(const spinlock_T *l) { return raw_spin_is_locked(l); }
void poll_test_spinlock_acquire(spinlock_T *lock) __attribute__((weak));
void poll_test_spinlock_release(spinlock_T *lock) __attribute__((weak));
static inline void spin_init(spinlock_T *l) { l->lock = 1; }
static inline void spin_lock(spinlock_T *l) { (void)l; }
static inline void spin_unlock(spinlock_T *l) { (void)l; }
static inline uint64_t spin_lock_irqsave(spinlock_T *l)
{
    if (poll_test_spinlock_acquire) poll_test_spinlock_acquire(l);
    return 0;
}
static inline void spin_unlock_irqrestore(spinlock_T *l, uint64_t f)
{
    if (poll_test_spinlock_release) poll_test_spinlock_release(l);
    (void)f;
}
#endif /* OS01_HOST_SPINLOCK_T_PROVIDED */

typedef struct {
    /* MUST stay byte-identical to test_platform.h's percpu_t: the
     * percpu_data[] array is DEFINED in the test TU and indexed by the
     * production object, so both TUs must agree on the stride (this is
     * why the tail fields tsc_boot/tsc_offset, unused by accounting.c,
     * are still listed here). */
    uint64_t self, need_resched;
    uint32_t cpu_id, arch_processor_id, online, scheduler_ok;
    void *tss;
    void *run_queue, *idle;
    uint64_t schedule_count, tsc_boot;
    int64_t  tsc_offset;
} percpu_t;

extern percpu_t percpu_data[TEST_MAX_CPUS];
extern uint32_t num_cpus;

/* Which CPU the production code believes it is running on. */
extern volatile uint32_t accounting_test_cpu;
#define cpu_id() accounting_test_cpu

#endif /* TEST_PLATFORM_H */

/* ── Shared control surface (both modes) ── */

/* The "interrupted task": the fixture repoints this between ticks to
 * simulate idle vs busy samples. */
extern task_t *accounting_test_current;
#define current accounting_test_current

#endif /* ACCOUNTING_TEST_RUNTIME_H */
