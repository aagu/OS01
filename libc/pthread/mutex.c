#include <pthread.h>
#include <sys/futex.h>
#include <errno.h>
#include <libc_arch/atomic.h>

int pthread_mutex_init(pthread_mutex_t *m, const pthread_mutexattr_t *attr)
{
    if (!m)
        return EINVAL;
    m->state = 0;
    m->type  = attr ? attr->type : PTHREAD_MUTEX_DEFAULT;
    m->count = 0;
    m->owner = NULL;
    return 0;
}

int pthread_mutex_lock(pthread_mutex_t *m)
{
    if (!m)
        return EINVAL;

    if (m->type == PTHREAD_MUTEX_RECURSIVE || m->type == PTHREAD_MUTEX_ERRORCHECK) {
        void *self = (void *)pthread_self();
        if (__atomic_load_n(&m->owner, __ATOMIC_RELAXED) == self) {
            if (m->type == PTHREAD_MUTEX_RECURSIVE) {
                m->count++;
                return 0;
            }
            return EDEADLK;
        }
    }

    if (libc_atomic_cas32(&m->state, 0, 1) != 0) {
        do {
            int old = libc_atomic_xchg32(&m->state, 2);
            if (old == 0)
                break;
            futex(&m->state, FUTEX_WAIT, 2);
        } while (1);
    }

    if (m->type != PTHREAD_MUTEX_NORMAL) {
        __atomic_store_n(&m->owner, (void *)pthread_self(), __ATOMIC_RELAXED);
        m->count = 1;
    }
    return 0;
}

int pthread_mutex_unlock(pthread_mutex_t *m)
{
    if (!m)
        return EINVAL;

    if (m->type == PTHREAD_MUTEX_RECURSIVE || m->type == PTHREAD_MUTEX_ERRORCHECK) {
        void *self = (void *)pthread_self();
        if (__atomic_load_n(&m->owner, __ATOMIC_RELAXED) != self)
            return EPERM;
        if (m->type == PTHREAD_MUTEX_RECURSIVE && m->count > 1) {
            m->count--;
            return 0;
        }
        m->count = 0;
        __atomic_store_n(&m->owner, NULL, __ATOMIC_RELAXED);
    }

    if (libc_atomic_cas32(&m->state, 1, 0) == 1)
        return 0;

    libc_atomic_store32_release(&m->state, 0);
    futex(&m->state, FUTEX_WAKE, 1);
    return 0;
}

int pthread_mutex_trylock(pthread_mutex_t *m)
{
    if (!m)
        return EINVAL;

    if (m->type == PTHREAD_MUTEX_RECURSIVE) {
        void *self = (void *)pthread_self();
        if (__atomic_load_n(&m->owner, __ATOMIC_RELAXED) == self) {
            m->count++;
            return 0;
        }
    }

    if (libc_atomic_cas32(&m->state, 0, 1) != 0)
        return EBUSY;

    if (m->type != PTHREAD_MUTEX_NORMAL) {
        __atomic_store_n(&m->owner, (void *)pthread_self(), __ATOMIC_RELAXED);
        m->count = 1;
    }
    return 0;
}

int pthread_mutex_destroy(pthread_mutex_t *m)
{
    if (!m)
        return EINVAL;
    return 0;
}

int pthread_mutexattr_init(pthread_mutexattr_t *attr)
{
    if (!attr)
        return EINVAL;
    attr->type = PTHREAD_MUTEX_DEFAULT;
    return 0;
}

int pthread_mutexattr_destroy(pthread_mutexattr_t *attr)
{
    if (!attr)
        return EINVAL;
    return 0;
}

int pthread_mutexattr_settype(pthread_mutexattr_t *attr, int type)
{
    if (!attr)
        return EINVAL;
    if (type != PTHREAD_MUTEX_NORMAL &&
        type != PTHREAD_MUTEX_RECURSIVE &&
        type != PTHREAD_MUTEX_ERRORCHECK)
        return EINVAL;
    attr->type = type;
    return 0;
}

int pthread_mutexattr_gettype(const pthread_mutexattr_t *attr, int *type)
{
    if (!attr || !type)
        return EINVAL;
    *type = attr->type;
    return 0;
}
