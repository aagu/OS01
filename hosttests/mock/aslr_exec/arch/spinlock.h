#ifndef __SPINLOCK_H__
#define __SPINLOCK_H__

#include <arch/irq.h>
#include <stdint.h>

typedef struct {
    volatile long lock;
} spinlock_T;

#ifndef SPINLOCK_INIT
#define SPINLOCK_INIT { .lock = 1UL }
#endif
static inline void raw_spin_init(spinlock_T *l) { l->lock = 1UL; }
static inline _Bool raw_spin_is_locked(const spinlock_T *l) { return __atomic_load_n(&l->lock, __ATOMIC_ACQUIRE) != 1UL; }
static inline _Bool spin_is_locked(const spinlock_T *l) { return raw_spin_is_locked(l); }
static inline void spin_init(spinlock_T *lock)
{
    lock->lock = 1L;
}

static inline void spin_lock(spinlock_T *lock)
{
    lock->lock = 0L;
}

static inline void spin_unlock(spinlock_T *lock)
{
    lock->lock = 1L;
}

static inline uint64_t spin_lock_irqsave(spinlock_T *lock)
{
    uint64_t flags = (uint64_t)arch_local_irq_save();
    spin_lock(lock);
    return flags;
}

static inline void spin_unlock_irqrestore(spinlock_T *lock, uint64_t flags)
{
    spin_unlock(lock);
    arch_local_irq_restore((arch_irq_state_t)flags);
}

#endif /* __SPINLOCK_H__ */
