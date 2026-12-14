#include <sys/mman.h>
#include <sys/syscall.h>
#include <errno.h>

int memfd_create(const char *name, unsigned int flags)
{
    int64_t ret = (int64_t)syscall(SYS_memfd_create, (uint64_t)(uintptr_t)name,
                                   (uint64_t)flags, 0UL);
    if (ret < 0) {
        errno = (int)(-ret);
        return -1;
    }
    return (int)ret;
}
