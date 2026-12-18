#include <sync/mutex.h>
#include <sched/task.h>
#include <arch/atomic.h>
#include <errno.h>
#include <arch/irq.h>
#include <sync/conc_point.h>

#ifdef CONFIG_KERNEL_LOCKDEP
void __mutex_init_impl(mutex_t *m)
{
    m->owner = 0;
    __wait_queue_init_impl(&m->wq);
}
#else
void mutex_init(mutex_t *m)
{
    m->owner = 0;
    wait_queue_init(&m->wq);
}
#endif

static int mutex_acquire(mutex_t *m, int interruptible)
{
    for (;;) {
        if (arch_atomic_cas((volatile uint64_t *)&m->owner, 0,
                            (uint64_t)current->pid))
            return 0;

        // Arm before retrying: an unlock between the failed CAS and
        // enqueue may have woken an empty queue. Keep local IRQs off so
        // preemption cannot sleep us before the condition recheck.
        CONC_SCHED_POINT("mutex_pre_arm");
        uint64_t irq_flags = arch_local_irq_save();
        wait_queue_arm(&m->wq);
        CONC_SCHED_POINT("mutex_post_arm");
        int acquired = arch_atomic_cas((volatile uint64_t *)&m->owner, 0,
                                      (uint64_t)current->pid);
        if (!acquired &&
            !(interruptible &&
              __atomic_load_n(&current->signal, __ATOMIC_ACQUIRE)))
            schedule();

        // Wake-one may remove this same node on another CPU.
        uint64_t flags = spin_lock_irqsave(&m->wq.lock);
        wait_queue_disarm();
        spin_unlock_irqrestore(&m->wq.lock, flags);
        arch_local_irq_restore(irq_flags);
        if (acquired)
            return 0;
        if (interruptible &&
            __atomic_load_n(&current->signal, __ATOMIC_ACQUIRE)) {
            // We may have consumed unlock's wake-one before cancellation.
            // Let the next waiter retry rather than leave a free lock idle.
            wait_queue_wake_one(&m->wq);
            return -EINTR;
        }
    }
}

#ifdef CONFIG_KERNEL_LOCKDEP

void __mutex_lock_lockdep(mutex_t *m, const char *name,
                          const char *file, uint32_t line)
{
    lockdep_pre_acquire(m, LOCKDEP_KIND_MUTEX, 0, 0, name, file, line);
    (void)mutex_acquire(m, 0);
    lockdep_post_acquire(m, LOCKDEP_KIND_MUTEX, 0, 0, name, file, line);
}

int __mutex_trylock_lockdep(mutex_t *m, const char *name,
                            const char *file, uint32_t line)
{
    int ok = arch_atomic_cas((volatile uint64_t *)&m->owner, 0,
                             (uint64_t)current->pid);
    if (ok) {
        lockdep_post_acquire(m, LOCKDEP_KIND_MUTEX, 0, 0, name, file, line);
    }
    return ok;
}

void __mutex_unlock_lockdep(mutex_t *m, const char *file, uint32_t line)
{
    lockdep_release(m, LOCKDEP_KIND_MUTEX, file, line);
    arch_atomic_write((volatile uint64_t *)&m->owner, 0);  // xchgq provides full barrier
    CONC_SCHED_POINT("mutex_pre_wake");
    wait_queue_wake_one(&m->wq);
}

int __mutex_lock_interruptible_lockdep(mutex_t *m, const char *name,
                                       const char *file, uint32_t line)
{
    lockdep_pre_acquire(m, LOCKDEP_KIND_MUTEX, 0, 0, name, file, line);
    int rc = mutex_acquire(m, 1);
    if (rc == 0) {
        lockdep_post_acquire(m, LOCKDEP_KIND_MUTEX, 0, 0, name, file, line);
    }
    return rc;
}

#else /* !CONFIG_KERNEL_LOCKDEP */

void mutex_lock(mutex_t *m)
{
    (void)mutex_acquire(m, 0);
}

int mutex_trylock(mutex_t *m)
{
    return arch_atomic_cas((volatile uint64_t *)&m->owner, 0, (uint64_t)current->pid);
}

void mutex_unlock(mutex_t *m)
{
    arch_atomic_write((volatile uint64_t *)&m->owner, 0);  // xchgq provides full barrier
    CONC_SCHED_POINT("mutex_pre_wake");
    wait_queue_wake_one(&m->wq);
}

int mutex_lock_interruptible(mutex_t *m)
{
    return mutex_acquire(m, 1);
}

#endif /* CONFIG_KERNEL_LOCKDEP */
