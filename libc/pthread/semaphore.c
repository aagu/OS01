#if !defined(__is_libk)

#include <semaphore.h>
#include <sys/futex.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <sys/time.h>

int sem_init(sem_t *sem, int pshared, unsigned int value)
{
    (void)pshared;
    if (!sem || value > (unsigned int)INT_MAX) {
        errno = EINVAL;
        return -1;
    }
    sem->value   = value;
    sem->waiters = 0;
    return 0;
}

int sem_destroy(sem_t *sem)
{
    if (!sem) {
        errno = EINVAL;
        return -1;
    }
    if (__atomic_load_n(&sem->waiters, __ATOMIC_ACQUIRE) > 0) {
        errno = EBUSY;
        return -1;
    }
    return 0;
}

int sem_trywait(sem_t *sem)
{
    if (!sem) {
        errno = EINVAL;
        return -1;
    }
    unsigned int v = __atomic_load_n(&sem->value, __ATOMIC_ACQUIRE);
    while (v > 0) {
        if (__atomic_compare_exchange_n(&sem->value, &v, v - 1, 0,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            return 0;
    }
    errno = EAGAIN;
    return -1;
}

int sem_wait(sem_t *sem)
{
    if (!sem) {
        errno = EINVAL;
        return -1;
    }
    for (;;) {
        unsigned int v = __atomic_load_n(&sem->value, __ATOMIC_ACQUIRE);
        if (v > 0) {
            if (__atomic_compare_exchange_n(&sem->value, &v, v - 1, 0,
                                            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
                return 0;
            continue;
        }
        __atomic_fetch_add(&sem->waiters, 1, __ATOMIC_SEQ_CST);
        v = __atomic_load_n(&sem->value, __ATOMIC_SEQ_CST);
        int rc = 0;
        if (v == 0)
            rc = futex((int *)&sem->value, FUTEX_WAIT, 0);
        __atomic_fetch_sub(&sem->waiters, 1, __ATOMIC_SEQ_CST);
        if (rc == -EINTR) {
            errno = EINTR;
            return -1;
        }
    }
}

int sem_timedwait(sem_t *sem, const struct timespec *abstime)
{
    if (!sem || !abstime || abstime->tv_nsec < 0 || abstime->tv_nsec >= 1000000000L) {
        errno = EINVAL;
        return -1;
    }
    for (;;) {
        unsigned int v = __atomic_load_n(&sem->value, __ATOMIC_ACQUIRE);
        if (v > 0) {
            if (__atomic_compare_exchange_n(&sem->value, &v, v - 1, 0,
                                            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
                return 0;
            continue;
        }

        struct timespec now;
        if (clock_gettime(CLOCK_REALTIME, &now) != 0) {
            errno = EINVAL;
            return -1;
        }
        int64_t sec_diff  = (int64_t)abstime->tv_sec - (int64_t)now.tv_sec;
        int64_t nsec_diff = (int64_t)abstime->tv_nsec - (int64_t)now.tv_nsec;
        if (sec_diff < 0 || (sec_diff == 0 && nsec_diff <= 0)) {
            errno = ETIMEDOUT;
            return -1;
        }
        uint64_t rem_ns;
        if (sec_diff > (int64_t)(UINT64_MAX / 1000000000ULL) - 1) {
            rem_ns = UINT64_MAX;
        } else {
            int64_t total = sec_diff * 1000000000LL + nsec_diff;
            rem_ns = total > 0 ? (uint64_t)total : 1ULL;
        }

        __atomic_fetch_add(&sem->waiters, 1, __ATOMIC_SEQ_CST);
        v = __atomic_load_n(&sem->value, __ATOMIC_SEQ_CST);
        int rc = 0;
        if (v == 0)
            rc = futex_wait_timeout((int *)&sem->value, 0, rem_ns);
        __atomic_fetch_sub(&sem->waiters, 1, __ATOMIC_SEQ_CST);

        if (rc == -ETIMEDOUT) {
            errno = ETIMEDOUT;
            return -1;
        }
        if (rc == -EINTR) {
            errno = EINTR;
            return -1;
        }
    }
}

int sem_post(sem_t *sem)
{
    if (!sem) {
        errno = EINVAL;
        return -1;
    }
    unsigned int v = __atomic_load_n(&sem->value, __ATOMIC_RELAXED);
    for (;;) {
        if (v >= (unsigned int)INT_MAX) {
            errno = EOVERFLOW;
            return -1;
        }
        if (__atomic_compare_exchange_n(&sem->value, &v, v + 1, 0,
                                        __ATOMIC_SEQ_CST, __ATOMIC_RELAXED))
            break;
    }
    if (__atomic_load_n(&sem->waiters, __ATOMIC_SEQ_CST) > 0)
        (void)futex((int *)&sem->value, FUTEX_WAKE, 1);
    return 0;
}

int sem_getvalue(sem_t *sem, int *sval)
{
    if (!sem || !sval) {
        errno = EINVAL;
        return -1;
    }
    *sval = (int)__atomic_load_n(&sem->value, __ATOMIC_ACQUIRE);
    return 0;
}

#endif /* !__is_libk */
