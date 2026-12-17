#ifndef _PTHREAD_FUTEX_LOCK_H
#define _PTHREAD_FUTEX_LOCK_H

#include <sys/futex.h>

/*
 * Shared 3-state (0 = unlocked, 1 = locked uncontended, 2 = locked contended)
 * futex mutex primitives used across libc (pthread_mutex, stdio, malloc).
 *
 * Uses Clang standard __atomic_* builtins directly so ARMv8.0-A compiles down
 * to LL/SC (ldaxr/stlxr/stlr) without requiring LSE extensions or per-arch
 * inline assembly wrappers.
 */
static inline int __libc_futex_trylock(int *m)
{
    int expected = 0;
    return __atomic_compare_exchange_n(m, &expected, 1, 0,
                                       __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
}

static inline void __libc_futex_lock(int *m)
{
    int expected = 0;
    if (__atomic_compare_exchange_n(m, &expected, 1, 0,
                                    __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
        return;
    for (;;) {
        if (__atomic_exchange_n(m, 2, __ATOMIC_ACQ_REL) == 0)
            return;
        futex(m, FUTEX_WAIT, 2);
    }
}

static inline void __libc_futex_unlock(int *m)
{
    int expected = 1;
    if (__atomic_compare_exchange_n(m, &expected, 0, 0,
                                    __ATOMIC_RELEASE, __ATOMIC_RELAXED))
        return;
    __atomic_store_n(m, 0, __ATOMIC_RELEASE);
    futex(m, FUTEX_WAKE, 1);
}

#endif /* _PTHREAD_FUTEX_LOCK_H */
