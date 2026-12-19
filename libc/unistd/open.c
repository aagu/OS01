#include <unistd.h>
#include <fcntl.h>
#include <stdarg.h>
#include <errno.h>
#include <sys/syscall.h>

int open(const char *path, int flags, ...)
{
#if defined(__is_libk)
    (void)path; (void)flags;
    return -1;
#else
    uint64_t mode = 0;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = (uint64_t)(unsigned int)va_arg(ap, int);
        va_end(ap);
    }
    int64_t ret = syscall(SYS_open, (uint64_t)path, (uint64_t)(int64_t)flags, mode);
    if (ret < 0) {
        errno = (int)(-ret);
        return -1;
    }
    return (int)ret;
#endif
}
