#include <sys/event.h>
#include <sys/syscall.h>
#include <errno.h>

int kqueue(void)
{
    int64_t ret = (int64_t)syscall(SYS_kqueue, 0UL, 0UL, 0UL);
    if (ret < 0) {
        errno = (int)(-ret);
        return -1;
    }
    return (int)ret;
}

int kevent(int kq, const struct kevent *changelist, int nchanges,
           struct kevent *eventlist, int nevents,
           const struct timespec *timeout)
{
    int64_t ret = (int64_t)syscall6(
        SYS_kevent,
        (uint64_t)(int64_t)kq,
        (uint64_t)(uintptr_t)changelist,
        (uint64_t)(int64_t)nchanges,
        (uint64_t)(uintptr_t)eventlist,
        (uint64_t)(int64_t)nevents,
        (uint64_t)(uintptr_t)timeout);
    if (ret < 0) {
        errno = (int)(-ret);
        return -1;
    }
    return (int)ret;
}
