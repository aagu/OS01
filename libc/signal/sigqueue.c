#include <signal.h>
#include <errno.h>
#include <sys/syscall.h>

int sigqueue(pid_t pid, int sig, const union sigval value) {
    int64_t ret = syscall(SYS_sigqueue, (uint64_t)pid, (uint64_t)sig,
                          (uint64_t)(uintptr_t)value.sival_ptr);
    if (ret < 0) {
        errno = (int)(-ret);
        return -1;
    }
    return 0;
}
