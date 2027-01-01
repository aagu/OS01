#ifndef MBOX_INTERRUPTIBLE_RUNTIME_H
#define MBOX_INTERRUPTIBLE_RUNTIME_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

/* Skip real kernel headers that pull in arch/MM/PCI/etc. */
#define KERNEL_TASK_H
#define KERNEL_SCHED_SIGNAL_H
#define _KERNEL_PERCPU_H
#define _ARCH_SPINLOCK_H
#define _ARCH_IRQ_H
#define _ARCH_CPU_H
#define _KERNEL_H
#define _KERNEL_LOG_H
#define _KERNEL_TIMER_H
#define _KERNEL_WAIT_H
#define _KERNEL_SLAB_H
#define _ARCH_THREAD_H
#define _KERNEL_NET_DEVICE_H
#define _KERNEL_NET_LWIP_H

#include <list.h>
#include <config/limits.h>
#include "test_cpu_capacity.h"

#define TASK_RUNNING         0
#define TASK_INTERRUPTIBLE   1
#define TASK_UNINTERRUPTIBLE 2

typedef struct {
    volatile long lock;
} spinlock_T;

#ifndef SPINLOCK_INIT
#define SPINLOCK_INIT { .lock = 1UL }
#endif
static inline void raw_spin_init(spinlock_T *l) { l->lock = 1UL; }
static inline _Bool raw_spin_is_locked(const spinlock_T *l) { return __atomic_load_n(&l->lock, __ATOMIC_ACQUIRE) != 1UL; }
static inline _Bool spin_is_locked(const spinlock_T *l) { return raw_spin_is_locked(l); }
static inline void spin_init(spinlock_T *l) { l->lock = 1; }
extern void mock_on_spin_lock(spinlock_T *l);
extern void mock_on_spin_unlock(spinlock_T *l);
static inline void spin_lock(spinlock_T *l) { mock_on_spin_lock(l); }
static inline void spin_unlock(spinlock_T *l) { mock_on_spin_unlock(l); }
static inline uint64_t spin_lock_irqsave(spinlock_T *l) { mock_on_spin_lock(l); return 0x200ULL; }
static inline void spin_unlock_irqrestore(spinlock_T *l, uint64_t f) { (void)f; mock_on_spin_unlock(l); }

typedef uint64_t arch_irq_state_t;
extern void mock_on_irq_enable(void);
extern void mock_on_irq_restore(uint64_t f);
static inline arch_irq_state_t arch_local_irq_save(void) { return 0x200ULL; }
static inline void arch_local_irq_restore(arch_irq_state_t f) { mock_on_irq_restore(f); }
static inline void arch_local_irq_enable(void) { mock_on_irq_enable(); }
static inline void arch_cpu_pause(void) {}

typedef struct task_struct {
    volatile int64_t state;
    uint32_t cpu;
    int64_t pid;
    uint64_t signal;
    uint64_t blocked;
    list_t io_wait_node;
} task_t;

typedef struct {
    spinlock_T rq_lock;
    uint32_t cpu_id;
} percpu_t;

typedef struct {
    spinlock_T lock;
    list_t head;
} wait_queue_t;

typedef struct timer {
    list_t list;
    uint64_t expire_jiffies;
    void (*func)(void *data);
    void *data;
    int active;
    int running;
    int type;
} timer_t;

extern uint64_t volatile jiffies;
extern percpu_t percpu_data[TEST_MAX_CPUS];
extern spinlock_T task_list_lock;
extern task_t *mock_current;
#define current mock_current

void schedule(void);
bool signal_wait_should_abort(const struct task_struct *owner);
bool signal_pending_fatal(void);
task_t *create_kthread(uint64_t (*fn)(uint64_t), uint64_t arg, const char *name);
static inline uint32_t cpu_id(void) { return 0; }

static inline void wait_queue_init(wait_queue_t *wq)
{
    spin_init(&wq->lock);
    list_init(&wq->head);
}

void wait_queue_wake_one(wait_queue_t *wq);
void wait_queue_wake_all(wait_queue_t *wq);
void wait_queue_sleep(wait_queue_t *wq);

timer_t *create_timer(void (*func)(void *data), void *data, uint64_t expire_jiffies);
void init_timer(timer_t *timer, void (*func)(void *data), void *data, uint64_t expire_jiffies);
void add_timer(timer_t *timer);
void timer_rearm_if_idle(timer_t *timer, uint64_t delay_ticks);
void destroy_timer(timer_t *timer);

void net_poll_rx(void);
void *kmalloc(size_t sz);
void kfree(void *p);
/* P3 (remove-nr-cpus): sys_arch_protect_init() grows the per-CPU
 * protection state through kzalloc; the test TU provides the mock. */
void *kzalloc(size_t sz);
#define log_err(...)  do {} while (0)
#define log_warn(...) do {} while (0)
#define log_info(...) do {} while (0)

#include "lwip/sys.h"
#include "lwip/err.h"

#endif /* MBOX_INTERRUPTIBLE_RUNTIME_H */
