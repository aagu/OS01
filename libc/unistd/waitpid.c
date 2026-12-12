#include <unistd.h>
#include <errno.h>
#include <sys/syscall.h>
#include <sys/wait.h>

int64_t waitpid(int64_t pid, int *status, int options)
{
#if defined(__is_libk)
    (void)pid; (void)status; (void)options;
    return -1;
#else
    int64_t ret = syscall4(SYS_waitpid, (uint64_t)pid, (uint64_t)status,
                           (uint64_t)options, 0);
    if (ret < 0) {
        errno = (int)(-ret);
        return -1;
    }
    return ret;
#endif
}

pid_t wait4(pid_t pid, int *status, int options, struct rusage *rusage)
{
#if defined(__is_libk)
    (void)pid; (void)status; (void)options; (void)rusage;
    return -1;
#else
    int64_t ret = syscall4(SYS_waitpid, (uint64_t)pid, (uint64_t)status,
                           (uint64_t)options, (uint64_t)rusage);
    if (ret < 0) {
        errno = (int)(-ret);
        return -1;
    }
    return (pid_t)ret;
#endif
}

pid_t wait3(int *status, int options, struct rusage *rusage)
{
    return wait4(-1, status, options, rusage);
}

pid_t wait(int *status)
{
    return (pid_t)waitpid(-1, status, 0);
}
