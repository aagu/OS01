#ifndef _KERNEL_MUTEX_H
#define _KERNEL_MUTEX_H

#include <sync/wait.h>
#include <sync/lockdep.h>
#include <stdint.h>

typedef struct {
    volatile int64_t owner;  // 0=free, >0=holder PID
    wait_queue_t wq;
} mutex_t;

#ifdef CONFIG_KERNEL_LOCKDEP

void __mutex_init_impl(mutex_t *m);
void __mutex_lock_lockdep(mutex_t *m, const char *name,
                          const char *file, uint32_t line);
int  __mutex_trylock_lockdep(mutex_t *m, const char *name,
                             const char *file, uint32_t line);
void __mutex_unlock_lockdep(mutex_t *m, const char *file, uint32_t line);
int  __mutex_lock_interruptible_lockdep(mutex_t *m, const char *name,
                                        const char *file, uint32_t line);

#define mutex_init(m)                                                    \
    do {                                                                 \
        __mutex_init_impl((m));                                          \
        LOCKDEP_INIT_LOCK((m), LOCKDEP_KIND_MUTEX, #m);                  \
        LOCKDEP_INIT_LOCK(&(m)->wq.lock, LOCKDEP_KIND_SPIN, #m ".wq.lock"); \
    } while (0)

#define mutex_lock(m) \
    __mutex_lock_lockdep((m), #m, __FILE__, (uint32_t)__LINE__)

#define mutex_trylock(m) \
    __mutex_trylock_lockdep((m), #m, __FILE__, (uint32_t)__LINE__)

#define mutex_unlock(m) \
    __mutex_unlock_lockdep((m), __FILE__, (uint32_t)__LINE__)

#define mutex_lock_interruptible(m) \
    __mutex_lock_interruptible_lockdep((m), #m, __FILE__, (uint32_t)__LINE__)

#else /* !CONFIG_KERNEL_LOCKDEP */

void mutex_init(mutex_t *m);
void mutex_lock(mutex_t *m);
int  mutex_trylock(mutex_t *m);       // returns 1 on success
void mutex_unlock(mutex_t *m);
int  mutex_lock_interruptible(mutex_t *m);  // returns -EINTR on signal

#endif /* CONFIG_KERNEL_LOCKDEP */

#endif
