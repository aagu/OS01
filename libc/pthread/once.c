#if !defined(__is_libk)

#include <pthread.h>
#include <sys/futex.h>
#include <errno.h>
#include <limits.h>

#define ONCE_UNINIT 0
#define ONCE_INPROG 1
#define ONCE_DONE   2

int pthread_once(pthread_once_t *once_control, void (*init_routine)(void))
{
    if (!once_control || !init_routine)
        return EINVAL;

    if (__atomic_load_n(once_control, __ATOMIC_ACQUIRE) == ONCE_DONE)
        return 0;

    for (;;) {
        int expected = ONCE_UNINIT;
        if (__atomic_compare_exchange_n(once_control, &expected, ONCE_INPROG,
                                        0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            init_routine();
            __atomic_store_n(once_control, ONCE_DONE, __ATOMIC_RELEASE);
            (void)futex(once_control, FUTEX_WAKE, INT_MAX);
            return 0;
        }
        if (expected == ONCE_DONE)
            return 0;
        (void)futex(once_control, FUTEX_WAIT, ONCE_INPROG);
    }
}

#endif /* !__is_libk */
