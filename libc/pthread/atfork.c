#if !defined(__is_libk)

#include <pthread.h>
#include <pthread/futex_lock.h>
#include <errno.h>

#define OS01_ATFORK_MAX 32

struct atfork_entry {
    void (*prepare)(void);
    void (*parent)(void);
    void (*child)(void);
};

static int                 g_atfork_lock  = 0;
static int                 g_atfork_count = 0;
static struct atfork_entry g_atfork_table[OS01_ATFORK_MAX];

int pthread_atfork(void (*prepare)(void), void (*parent)(void), void (*child)(void))
{
    __libc_futex_lock(&g_atfork_lock);
    if (g_atfork_count >= OS01_ATFORK_MAX) {
        __libc_futex_unlock(&g_atfork_lock);
        return ENOMEM;
    }
    struct atfork_entry *e = &g_atfork_table[g_atfork_count++];
    e->prepare = prepare;
    e->parent  = parent;
    e->child   = child;
    __libc_futex_unlock(&g_atfork_lock);
    return 0;
}

/* Prepare runs in LIFO order before SYS_fork; lock is held across fork
 * (Wait: only if prepare callbacks don't call pthread_atfork — standard
 * POSIX behavior is to snapshot count and release or hold cleanly). */
void __pthread_atfork_prepare(void)
{
    __libc_futex_lock(&g_atfork_lock);
    int n = g_atfork_count;
    __libc_futex_unlock(&g_atfork_lock);
    for (int i = n - 1; i >= 0; i--) {
        if (g_atfork_table[i].prepare)
            g_atfork_table[i].prepare();
    }
}

void __pthread_atfork_parent(void)
{
    __libc_futex_lock(&g_atfork_lock);
    int n = g_atfork_count;
    __libc_futex_unlock(&g_atfork_lock);
    for (int i = 0; i < n; i++) {
        if (g_atfork_table[i].parent)
            g_atfork_table[i].parent();
    }
}

void __pthread_atfork_child(void)
{
    /* Child starts single-threaded with a fresh lock state. */
    __atomic_store_n(&g_atfork_lock, 0, __ATOMIC_RELEASE);
    int n = g_atfork_count;
    for (int i = 0; i < n; i++) {
        if (g_atfork_table[i].child)
            g_atfork_table[i].child();
    }
}

#endif /* !__is_libk */
