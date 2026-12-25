#if !defined(__is_libk)

#include <pthread.h>
#include <pthread/futex_lock.h>
#include <sys/futex.h>
#include <errno.h>
#include <limits.h>

int pthread_barrier_init(pthread_barrier_t *barrier,
                         const pthread_barrierattr_t *attr,
                         unsigned int count)
{
    (void)attr;
    if (!barrier || count == 0)
        return EINVAL;
    barrier->count   = count;
    barrier->waiting = 0;
    barrier->phase   = 0;
    barrier->lock    = 0;
    return 0;
}

int pthread_barrier_destroy(pthread_barrier_t *barrier)
{
    if (!barrier)
        return EINVAL;
    if (barrier->waiting > 0)
        return EBUSY;
    return 0;
}

int pthread_barrier_wait(pthread_barrier_t *barrier)
{
    if (!barrier || barrier->count == 0)
        return EINVAL;

    __libc_futex_lock(&barrier->lock);
    int phase = barrier->phase;
    if (++barrier->waiting == barrier->count) {
        barrier->waiting = 0;
        __atomic_fetch_add(&barrier->phase, 1, __ATOMIC_ACQ_REL);
        __libc_futex_unlock(&barrier->lock);
        (void)futex(&barrier->phase, FUTEX_WAKE, INT_MAX);
        return PTHREAD_BARRIER_SERIAL_THREAD;
    }
    __libc_futex_unlock(&barrier->lock);

    while (__atomic_load_n(&barrier->phase, __ATOMIC_ACQUIRE) == phase)
        (void)futex(&barrier->phase, FUTEX_WAIT, phase);

    return 0;
}

int pthread_barrierattr_init(pthread_barrierattr_t *attr)
{
    if (!attr)
        return EINVAL;
    attr->pshared = PTHREAD_PROCESS_PRIVATE;
    return 0;
}

int pthread_barrierattr_destroy(pthread_barrierattr_t *attr)
{
    if (!attr)
        return EINVAL;
    return 0;
}

int pthread_barrierattr_getpshared(const pthread_barrierattr_t *attr, int *pshared)
{
    if (!attr || !pshared)
        return EINVAL;
    *pshared = attr->pshared;
    return 0;
}

int pthread_barrierattr_setpshared(pthread_barrierattr_t *attr, int pshared)
{
    if (!attr || (pshared != PTHREAD_PROCESS_PRIVATE && pshared != PTHREAD_PROCESS_SHARED))
        return EINVAL;
    attr->pshared = pshared;
    return 0;
}

#endif /* !__is_libk */
