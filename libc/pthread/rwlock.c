#if !defined(__is_libk)

#include <pthread.h>
#include <pthread/futex_lock.h>
#include <sys/futex.h>
#include <errno.h>
#include <limits.h>

int pthread_rwlock_init(pthread_rwlock_t *rwlock, const pthread_rwlockattr_t *attr)
{
    (void)attr;
    if (!rwlock)
        return EINVAL;
    rwlock->lock         = 0;
    rwlock->readers      = 0;
    rwlock->writer       = 0;
    rwlock->wait_writers = 0;
    rwlock->wait_readers = 0;
    rwlock->wake_r       = 0;
    rwlock->wake_w       = 0;
    return 0;
}

int pthread_rwlock_destroy(pthread_rwlock_t *rwlock)
{
    if (!rwlock)
        return EINVAL;
    if (rwlock->readers > 0 || rwlock->writer ||
        rwlock->wait_readers > 0 || rwlock->wait_writers > 0)
        return EBUSY;
    return 0;
}

int pthread_rwlock_rdlock(pthread_rwlock_t *rwlock)
{
    if (!rwlock)
        return EINVAL;

    __libc_futex_lock(&rwlock->lock);
    while (rwlock->writer || rwlock->wait_writers > 0) {
        int seq = rwlock->wake_r;
        rwlock->wait_readers++;
        __libc_futex_unlock(&rwlock->lock);
        (void)futex(&rwlock->wake_r, FUTEX_WAIT, seq);
        __libc_futex_lock(&rwlock->lock);
        rwlock->wait_readers--;
    }
    rwlock->readers++;
    __libc_futex_unlock(&rwlock->lock);
    return 0;
}

int pthread_rwlock_tryrdlock(pthread_rwlock_t *rwlock)
{
    if (!rwlock)
        return EINVAL;

    __libc_futex_lock(&rwlock->lock);
    if (rwlock->writer || rwlock->wait_writers > 0) {
        __libc_futex_unlock(&rwlock->lock);
        return EBUSY;
    }
    rwlock->readers++;
    __libc_futex_unlock(&rwlock->lock);
    return 0;
}

int pthread_rwlock_wrlock(pthread_rwlock_t *rwlock)
{
    if (!rwlock)
        return EINVAL;

    __libc_futex_lock(&rwlock->lock);
    rwlock->wait_writers++;
    while (rwlock->writer || rwlock->readers > 0) {
        int seq = rwlock->wake_w;
        __libc_futex_unlock(&rwlock->lock);
        (void)futex(&rwlock->wake_w, FUTEX_WAIT, seq);
        __libc_futex_lock(&rwlock->lock);
    }
    rwlock->wait_writers--;
    rwlock->writer = 1;
    __libc_futex_unlock(&rwlock->lock);
    return 0;
}

int pthread_rwlock_trywrlock(pthread_rwlock_t *rwlock)
{
    if (!rwlock)
        return EINVAL;

    __libc_futex_lock(&rwlock->lock);
    if (rwlock->writer || rwlock->readers > 0) {
        __libc_futex_unlock(&rwlock->lock);
        return EBUSY;
    }
    rwlock->writer = 1;
    __libc_futex_unlock(&rwlock->lock);
    return 0;
}

int pthread_rwlock_unlock(pthread_rwlock_t *rwlock)
{
    if (!rwlock)
        return EINVAL;

    __libc_futex_lock(&rwlock->lock);
    if (rwlock->writer) {
        rwlock->writer = 0;
    } else if (rwlock->readers > 0) {
        rwlock->readers--;
    } else {
        __libc_futex_unlock(&rwlock->lock);
        return EPERM;
    }

    int wake_writer = 0;
    int wake_reader = 0;
    if (!rwlock->writer && rwlock->readers == 0) {
        if (rwlock->wait_writers > 0) {
            __atomic_fetch_add(&rwlock->wake_w, 1, __ATOMIC_RELEASE);
            wake_writer = 1;
        } else if (rwlock->wait_readers > 0) {
            __atomic_fetch_add(&rwlock->wake_r, 1, __ATOMIC_RELEASE);
            wake_reader = 1;
        }
    }
    __libc_futex_unlock(&rwlock->lock);

    if (wake_writer)
        (void)futex(&rwlock->wake_w, FUTEX_WAKE, 1);
    else if (wake_reader)
        (void)futex(&rwlock->wake_r, FUTEX_WAKE, INT_MAX);
    return 0;
}

int pthread_rwlockattr_init(pthread_rwlockattr_t *attr)
{
    if (!attr)
        return EINVAL;
    attr->pshared = PTHREAD_PROCESS_PRIVATE;
    return 0;
}

int pthread_rwlockattr_destroy(pthread_rwlockattr_t *attr)
{
    if (!attr)
        return EINVAL;
    return 0;
}

int pthread_rwlockattr_getpshared(const pthread_rwlockattr_t *attr, int *pshared)
{
    if (!attr || !pshared)
        return EINVAL;
    *pshared = attr->pshared;
    return 0;
}

int pthread_rwlockattr_setpshared(pthread_rwlockattr_t *attr, int pshared)
{
    if (!attr || (pshared != PTHREAD_PROCESS_PRIVATE && pshared != PTHREAD_PROCESS_SHARED))
        return EINVAL;
    attr->pshared = pshared;
    return 0;
}

#endif /* !__is_libk */
