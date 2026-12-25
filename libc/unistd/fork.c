#if !defined(__is_libk)

#include <unistd.h>
#include <sys/syscall.h>

extern void __pthread_atfork_prepare(void) __attribute__((weak));
extern void __pthread_atfork_parent(void) __attribute__((weak));
extern void __pthread_atfork_child(void) __attribute__((weak));

int64_t fork(void)
{
    if (__pthread_atfork_prepare)
        __pthread_atfork_prepare();

    int64_t pid = syscall(SYS_fork, 0, 0, 0);
    if (pid == 0) {
        if (__pthread_atfork_child)
            __pthread_atfork_child();
    } else if (pid > 0) {
        if (__pthread_atfork_parent)
            __pthread_atfork_parent();
    }
    return pid;
}

#endif /* !__is_libk */
