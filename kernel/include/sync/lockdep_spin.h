#ifndef _KERNEL_SYNC_LOCKDEP_SPIN_H
#define _KERNEL_SYNC_LOCKDEP_SPIN_H

/* Single-source spinlock wrapper included at the end of both
 * kernel/include/arch/x86_64/spinlock.h and
 * kernel/include/arch/aarch64/spinlock.h.
 *
 * Public spin locks always inhibit preemption. The raw primitives used by
 * lockdep itself stay outside both accounting and dependency tracking.
 */
#include <stdbool.h>
#include <sched/preempt.h>

static inline bool __attribute__((always_inline))
spin_is_locked(const spinlock_T *lock)
{
    return raw_spin_is_locked(lock);
}

#ifndef CONFIG_KERNEL_LOCKDEP

static inline void __attribute__((always_inline))
spin_init(spinlock_T *lock)
{
    raw_spin_init(lock);
}

static inline void __attribute__((always_inline))
spin_lock(spinlock_T *lock)
{
    preempt_disable();
    raw_spin_lock(lock);
}

static inline void __attribute__((always_inline))
spin_lock_nested(spinlock_T *lock, unsigned int subclass)
{
    (void)subclass;
    preempt_disable();
    raw_spin_lock(lock);
}

static inline void __attribute__((always_inline))
spin_unlock(spinlock_T *lock)
{
    raw_spin_unlock(lock);
    preempt_enable();
}

static inline long __attribute__((always_inline))
spin_trylock(spinlock_T *lock)
{
    preempt_disable();
    long ok = raw_spin_trylock(lock);
    if (!ok)
        preempt_enable();
    return ok;
}

static inline uint64_t __attribute__((always_inline))
spin_lock_irqsave(spinlock_T *lock)
{
    preempt_disable();
    return raw_spin_lock_irqsave(lock);
}

static inline uint64_t __attribute__((always_inline))
spin_lock_irqsave_nested(spinlock_T *lock, unsigned int subclass)
{
    (void)subclass;
    preempt_disable();
    return raw_spin_lock_irqsave(lock);
}

static inline void __attribute__((always_inline))
spin_unlock_irqrestore(spinlock_T *lock, uint64_t flags)
{
    raw_spin_unlock_irqrestore(lock, flags);
    preempt_enable();
}

#else /* CONFIG_KERNEL_LOCKDEP */

#include <sync/lockdep.h>

static inline void
__lockdep_spin_init(spinlock_T *lock, lockdep_class_key_t *key)
{
    raw_spin_init(lock);
    lockdep_init_lock(lock, key);
}

static inline void
__lockdep_spin_lock(spinlock_T *lock, uint8_t subclass,
                    const char *name, const char *file, uint32_t line)
{
    lockdep_pre_acquire(lock, LOCKDEP_KIND_SPIN, subclass, 0,
                        name, file, line);
    preempt_disable();
    raw_spin_lock(lock);
    lockdep_post_acquire(lock, LOCKDEP_KIND_SPIN, subclass, 0,
                         name, file, line);
}

static inline void
__lockdep_spin_unlock(spinlock_T *lock, const char *file, uint32_t line)
{
    lockdep_release(lock, LOCKDEP_KIND_SPIN, file, line);
    raw_spin_unlock(lock);
    preempt_enable();
}

static inline long
__lockdep_spin_trylock(spinlock_T *lock, const char *name,
                       const char *file, uint32_t line)
{
    preempt_disable();
    long ok = raw_spin_trylock(lock);
    if (ok) {
        lockdep_post_acquire(lock, LOCKDEP_KIND_SPIN, 0, 0,
                             name, file, line);
    } else {
        preempt_enable();
    }
    return ok;
}

static inline uint64_t
__lockdep_spin_lock_irqsave(spinlock_T *lock, uint8_t subclass,
                            const char *name, const char *file, uint32_t line)
{
    lockdep_pre_acquire(lock, LOCKDEP_KIND_SPIN, subclass, 1,
                        name, file, line);
    preempt_disable();
    uint64_t flags = raw_spin_lock_irqsave(lock);
    lockdep_post_acquire(lock, LOCKDEP_KIND_SPIN, subclass, 1,
                         name, file, line);
    return flags;
}

static inline void
__lockdep_spin_unlock_irqrestore(spinlock_T *lock, uint64_t flags,
                                 const char *file, uint32_t line)
{
    lockdep_release(lock, LOCKDEP_KIND_SPIN, file, line);
    raw_spin_unlock_irqrestore(lock, flags);
    preempt_enable();
}

#define spin_init(lock)                                                  \
    do {                                                                 \
        static lockdep_class_key_t __ld_spin_key = {                     \
            #lock, __FILE__, (uint32_t)__LINE__, 0,                      \
            LOCKDEP_KIND_SPIN, 0                                         \
        };                                                               \
        __lockdep_spin_init((lock), &__ld_spin_key);                     \
    } while (0)

#define spin_lock(lock) \
    __lockdep_spin_lock((lock), 0, #lock, __FILE__, (uint32_t)__LINE__)

#define spin_lock_nested(lock, subclass) \
    __lockdep_spin_lock((lock), (uint8_t)(subclass), #lock, __FILE__, (uint32_t)__LINE__)

#define spin_unlock(lock) \
    __lockdep_spin_unlock((lock), __FILE__, (uint32_t)__LINE__)

#define spin_trylock(lock) \
    __lockdep_spin_trylock((lock), #lock, __FILE__, (uint32_t)__LINE__)

#define spin_lock_irqsave(lock) \
    __lockdep_spin_lock_irqsave((lock), 0, #lock, __FILE__, (uint32_t)__LINE__)

#define spin_lock_irqsave_nested(lock, subclass) \
    __lockdep_spin_lock_irqsave((lock), (uint8_t)(subclass), #lock, __FILE__, (uint32_t)__LINE__)

#define spin_unlock_irqrestore(lock, flags) \
    __lockdep_spin_unlock_irqrestore((lock), (flags), __FILE__, (uint32_t)__LINE__)

#endif /* CONFIG_KERNEL_LOCKDEP */

#endif /* _KERNEL_SYNC_LOCKDEP_SPIN_H */
