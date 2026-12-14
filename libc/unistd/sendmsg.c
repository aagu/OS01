#include <sys/socket.h>
#include <sys/syscall.h>
#include <errno.h>

ssize_t sendmsg(int sockfd, const struct msghdr *msg, int flags)
{
    int64_t ret = (int64_t)syscall(SYS_sendmsg, (uint64_t)(int64_t)sockfd,
                                   (uint64_t)(uintptr_t)msg,
                                   (uint64_t)(int64_t)flags);
    if (ret < 0) {
        errno = (int)(-ret);
        return -1;
    }
    return (ssize_t)ret;
}
