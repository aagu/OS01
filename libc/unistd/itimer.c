#include <errno.h>
#include <stdint.h>
#include <sys/syscall.h>
#include <sys/time.h>

int setitimer(int which, const struct itimerval *restrict new_value,
              struct itimerval *restrict old_value)
{
#if defined(__is_libk)
    (void)which; (void)new_value; (void)old_value;
    return -1;
#else
    int64_t ret = syscall(SYS_setitimer, (uint64_t)(int64_t)which,
                          (uint64_t)new_value, (uint64_t)old_value);
    if (ret < 0) {
        errno = (int)(-ret);
        return -1;
    }
    return 0;
#endif
}

int getitimer(int which, struct itimerval *cur)
{
#if defined(__is_libk)
    (void)which; (void)cur;
    return -1;
#else
    int64_t ret = syscall(SYS_getitimer, (uint64_t)(int64_t)which,
                          (uint64_t)cur, 0);
    if (ret < 0) {
        errno = (int)(-ret);
        return -1;
    }
    return 0;
#endif
}
