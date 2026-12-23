#include <sys/pledge.h>
#include <sys/syscall.h>
#include <errno.h>

int os01_pledge(uint64_t allow_mask, uint64_t flags)
{
    int64_t ret = syscall2(SYS_pledge, allow_mask, flags);
    if (ret < 0) {
        errno = (int)(-ret);
        return -1;
    }
    return 0;
}
