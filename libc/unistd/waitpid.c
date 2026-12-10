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
    int64_t ret = syscall(SYS_waitpid, (uint64_t)pid, (uint64_t)status, (uint64_t)options);
    if (ret < 0) {
        errno = (int)(-ret);
        return -1;
    }
    return ret;
#endif
}

pid_t wait(int *status)
{
    return (pid_t)waitpid(-1, status, 0);
}
