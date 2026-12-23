#include <sys/mount.h>
#include <sys/syscall.h>
#include <errno.h>
#include <stdint.h>

int mount(const char *source, const char *target,
          const char *filesystemtype, unsigned long mountflags,
          const void *data)
{
    int64_t ret = syscall6(SYS_mount,
                           (uint64_t)(uintptr_t)source,
                           (uint64_t)(uintptr_t)target,
                           (uint64_t)(uintptr_t)filesystemtype,
                           (uint64_t)mountflags,
                           (uint64_t)(uintptr_t)data,
                           0);
    if (ret < 0) {
        errno = (int)(-ret);
        return -1;
    }
    return 0;
}

int umount2(const char *target, int flags)
{
    int64_t ret = syscall2(SYS_umount2,
                           (uint64_t)(uintptr_t)target,
                           (uint64_t)(unsigned int)flags);
    if (ret < 0) {
        errno = (int)(-ret);
        return -1;
    }
    return 0;
}

int umount(const char *target)
{
    return umount2(target, 0);
}
