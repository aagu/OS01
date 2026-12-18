#ifndef _HOSTTESTS_DET_CONC_RUNTIME_H
#define _HOSTTESTS_DET_CONC_RUNTIME_H

/* Unified host runtime for deterministic concurrency + mini-lockdep tests.
 *
 * Unlike legacy mutex_runtime.h / arch6_bcache_runtime.h, this header does NOT
 * hijack _ARCH_SPINLOCK_H or _ARCH_IRQ_H: production kernel TUs compile with
 * the REAL kernel/include/arch/x86_64/spinlock.h, kernel/include/arch/irq.h,
 * and kernel/include/sync/lockdep_spin.h under:
 *   -DOS01_HOST_TEST -DCONFIG_KERNEL_LOCKDEP=1 -DOS01_CONC_TEST=1
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

#include <list.h>
#include <arch/spinlock.h>
#include <arch/irq.h>
#include <sync/lockdep.h>
#include <sync/conc_point.h>
#include "det_sched.h"

/* Minimal task_t compatible with mutex.c, wait.c, futex.c, bcache.c, unix_socket.c */
#define _KERNEL_TASK_H
#define _KERNEL_H
#define _PERCPU_PERCPU_H
#define _ARCH_ATOMIC_H
#define _ARCH_CONTEXT_H

#define TASK_RUNNING         0
#define TASK_INTERRUPTIBLE   1
#define TASK_UNINTERRUPTIBLE 2
#define TASK_ZOMBIE          3

#ifndef container_of
#define container_of(ptr, type, member) \
    ((type *)((char *)(ptr) - offsetof(type, member)))
#endif

struct mm_struct;
typedef struct mm_struct mm_t;

typedef struct task_struct {
    int64_t            pid;
    volatile uint64_t  state;
    volatile uint64_t  signal;
    list_t             io_wait_node;
    mm_t              *mm;
    uint32_t           uid;
    uint32_t           gid;
    uint32_t           euid;
    uint32_t           egid;
} task_t;

#define current ((task_t *)det_sched_current_task())

static inline void schedule(void)
{
    det_sched_sleep();
}

static inline void task_wake(task_t *t)
{
    if (!t) {
        return;
    }
    t->state = TASK_RUNNING;
    det_sched_wake(t);
}

static inline int arch_atomic_cas(volatile uint64_t *ptr,
                                  uint64_t expected, uint64_t desired)
{
    return __atomic_compare_exchange_n(ptr, &expected, desired, 0,
                                       __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

static inline void arch_atomic_write(volatile uint64_t *ptr, uint64_t val)
{
    __atomic_store_n(ptr, val, __ATOMIC_SEQ_CST);
}

static inline uint64_t arch_atomic_xchg(volatile uint64_t *ptr, uint64_t val)
{
    return __atomic_exchange_n(ptr, val, __ATOMIC_SEQ_CST);
}

static inline uint64_t arch_atomic_read(const volatile uint64_t *ptr)
{
    return __atomic_load_n(ptr, __ATOMIC_ACQUIRE);
}

static inline void det_task_init(task_t *t, int64_t pid)
{
    memset(t, 0, sizeof(*t));
    t->pid = pid;
    t->state = TASK_RUNNING;
    list_init(&t->io_wait_node);
}

#endif /* _HOSTTESTS_DET_CONC_RUNTIME_H */
