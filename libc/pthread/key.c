#if !defined(__is_libk)

#include <pthread.h>
#include <pthread/tcb.h>
#include <errno.h>
#include <stddef.h>

struct pthread_key_entry {
    int    used;
    void (*destructor)(void *);
};

static pthread_mutex_t          g_key_lock = PTHREAD_MUTEX_INITIALIZER;
static struct pthread_key_entry g_keys[OS01_PTHREAD_KEYS_MAX];

int pthread_key_create(pthread_key_t *key, void (*destructor)(void *))
{
    if (!key)
        return EINVAL;

    pthread_mutex_lock(&g_key_lock);
    for (pthread_key_t i = 0; i < OS01_PTHREAD_KEYS_MAX; i++) {
        if (!g_keys[i].used) {
            g_keys[i].used       = 1;
            g_keys[i].destructor = destructor;
            pthread_mutex_unlock(&g_key_lock);
            *key = i;
            return 0;
        }
    }
    pthread_mutex_unlock(&g_key_lock);
    return EAGAIN;
}

int pthread_key_delete(pthread_key_t key)
{
    if (key >= OS01_PTHREAD_KEYS_MAX)
        return EINVAL;

    pthread_mutex_lock(&g_key_lock);
    if (!g_keys[key].used) {
        pthread_mutex_unlock(&g_key_lock);
        return EINVAL;
    }
    g_keys[key].used       = 0;
    g_keys[key].destructor = NULL;
    pthread_mutex_unlock(&g_key_lock);
    return 0;
}

void *pthread_getspecific(pthread_key_t key)
{
    if (key >= OS01_PTHREAD_KEYS_MAX)
        return NULL;
    os01_tcb_t *tcb = __libc_tcb_current();
    return tcb->tsd[key];
}

int pthread_setspecific(pthread_key_t key, const void *value)
{
    if (key >= OS01_PTHREAD_KEYS_MAX)
        return EINVAL;
    os01_tcb_t *tcb = __libc_tcb_current();
    tcb->tsd[key] = (void *)value;
    return 0;
}

void __pthread_tsd_run_destructors(os01_tcb_t *tcb)
{
    if (!tcb)
        return;

    for (int iter = 0; iter < OS01_PTHREAD_DESTRUCTOR_ITERATIONS; iter++) {
        int any = 0;
        for (pthread_key_t k = 0; k < OS01_PTHREAD_KEYS_MAX; k++) {
            void *val = tcb->tsd[k];
            if (!val)
                continue;

            void (*dtor)(void *) = NULL;
            pthread_mutex_lock(&g_key_lock);
            if (g_keys[k].used)
                dtor = g_keys[k].destructor;
            pthread_mutex_unlock(&g_key_lock);

            if (dtor) {
                tcb->tsd[k] = NULL;
                dtor(val);
                any = 1;
            }
        }
        if (!any)
            break;
    }
}

#endif /* !__is_libk */
