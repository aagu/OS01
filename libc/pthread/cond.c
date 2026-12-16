#if !defined(__is_libk)

#include <pthread.h>
#include <sys/futex.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <sys/time.h>

int pthread_cond_init(pthread_cond_t *cond, const pthread_condattr_t *attr)
{
    (void)attr;
    if (!cond)
        return EINVAL;
    cond->seq     = 0;
    cond->waiters = 0;
    return 0;
}

int pthread_cond_destroy(pthread_cond_t *cond)
{
    if (!cond)
        return EINVAL;
    return 0;
}

int pthread_cond_wait(pthread_cond_t *cond, pthread_mutex_t *mutex)
{
    if (!cond || !mutex)
        return EINVAL;

    int seq = __atomic_load_n(&cond->seq, __ATOMIC_ACQUIRE);
    __atomic_fetch_add(&cond->waiters, 1, __ATOMIC_ACQ_REL);
    pthread_mutex_unlock(mutex);

    for (;;) {
        int rc = futex(&cond->seq, FUTEX_WAIT, seq);
        if (rc == 0 || rc == -EAGAIN)
            break;
        if (rc == -EINTR)
            continue;
        break;
    }

    __atomic_fetch_sub(&cond->waiters, 1, __ATOMIC_ACQ_REL);
    pthread_mutex_lock(mutex);
    return 0;
}

int pthread_cond_timedwait(pthread_cond_t *cond, pthread_mutex_t *mutex,
                           const struct timespec *abstime)
{
    if (!cond || !mutex || !abstime)
        return EINVAL;
    if (abstime->tv_nsec < 0 || abstime->tv_nsec >= 1000000000L)
        return EINVAL;

    int seq = __atomic_load_n(&cond->seq, __ATOMIC_ACQUIRE);
    __atomic_fetch_add(&cond->waiters, 1, __ATOMIC_ACQ_REL);
    pthread_mutex_unlock(mutex);

    int ret = 0;
    for (;;) {
        struct timespec now;
        if (clock_gettime(CLOCK_REALTIME, &now) != 0) {
            ret = EINVAL;
            break;
        }
        int64_t sec_diff  = (int64_t)abstime->tv_sec - (int64_t)now.tv_sec;
        int64_t nsec_diff = (int64_t)abstime->tv_nsec - (int64_t)now.tv_nsec;
        if (sec_diff < 0 || (sec_diff == 0 && nsec_diff <= 0)) {
            ret = ETIMEDOUT;
            break;
        }
        uint64_t rem_ns;
        if (sec_diff > (int64_t)(UINT64_MAX / 1000000000ULL) - 1) {
            rem_ns = UINT64_MAX;
        } else {
            int64_t total = sec_diff * 1000000000LL + nsec_diff;
            rem_ns = total > 0 ? (uint64_t)total : 1ULL;
        }

        int rc = futex_wait_timeout(&cond->seq, seq, rem_ns);
        if (rc == 0 || rc == -EAGAIN) {
            ret = 0;
            break;
        }
        if (rc == -ETIMEDOUT) {
            ret = ETIMEDOUT;
            break;
        }
        if (rc == -EINTR)
            continue;
        ret = (rc < 0) ? -rc : 0;
        break;
    }

    __atomic_fetch_sub(&cond->waiters, 1, __ATOMIC_ACQ_REL);
    pthread_mutex_lock(mutex);
    return ret;
}

int pthread_cond_signal(pthread_cond_t *cond)
{
    if (!cond)
        return EINVAL;
    __atomic_fetch_add(&cond->seq, 1, __ATOMIC_ACQ_REL);
    if (__atomic_load_n(&cond->waiters, __ATOMIC_ACQUIRE) > 0)
        (void)futex(&cond->seq, FUTEX_WAKE, 1);
    return 0;
}

int pthread_cond_broadcast(pthread_cond_t *cond)
{
    if (!cond)
        return EINVAL;
    __atomic_fetch_add(&cond->seq, 1, __ATOMIC_ACQ_REL);
    if (__atomic_load_n(&cond->waiters, __ATOMIC_ACQUIRE) > 0)
        (void)futex(&cond->seq, FUTEX_WAKE, INT_MAX);
    return 0;
}

int pthread_condattr_init(pthread_condattr_t *attr)
{
    if (!attr)
        return EINVAL;
    attr->clock_id = CLOCK_REALTIME;
    return 0;
}

int pthread_condattr_destroy(pthread_condattr_t *attr)
{
    if (!attr)
        return EINVAL;
    return 0;
}

#endif /* !__is_libk */
