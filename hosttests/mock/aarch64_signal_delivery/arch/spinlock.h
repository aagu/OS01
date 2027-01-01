#ifndef _HOSTTEST_AARCH64_SIGDELIV_ARCH_SPINLOCK_H
#define _HOSTTEST_AARCH64_SIGDELIV_ARCH_SPINLOCK_H

/*
 * Host-test shim for <arch/spinlock.h>.
 *
 * Matches the 8-byte production spinlock_T layout required by percpu.h
 * _Static_assert(sizeof(percpu_t) == PERCPU_DATA_SIZE) while avoiding
 * architecture-specific inline assembly on the host.
 */

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    unsigned long lock;
} spinlock_T;

#define SPINLOCK_INIT { 0 }

static inline void spin_init(spinlock_T *lock)
{
    if (lock)
        lock->lock = 0;
}

static inline void spin_lock(spinlock_T *lock)
{
    if (lock)
        lock->lock = 1;
}

static inline void spin_unlock(spinlock_T *lock)
{
    if (lock)
        lock->lock = 0;
}

static inline bool spin_is_locked(const spinlock_T *lock)
{
    return lock && lock->lock != 0;
}

static inline bool spin_trylock(spinlock_T *lock)
{
    if (!lock || lock->lock)
        return false;
    lock->lock = 1;
    return true;
}

static inline uint64_t spin_lock_irqsave(spinlock_T *lock)
{
    spin_lock(lock);
    return 0;
}

static inline void spin_unlock_irqrestore(spinlock_T *lock, uint64_t flags)
{
    (void)flags;
    spin_unlock(lock);
}

#endif /* _HOSTTEST_AARCH64_SIGDELIV_ARCH_SPINLOCK_H */
