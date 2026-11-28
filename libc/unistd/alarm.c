#include <unistd.h>
#include <stdint.h>
#include <sys/syscall.h>

unsigned int alarm(unsigned int s)
{
#if defined(__is_libk)
    (void)s;
    return 0;
#else
    int64_t ret = syscall(SYS_alarm, (uint64_t)s, 0, 0);
    if (ret < 0)
        return 0;
    return (unsigned int)ret;
#endif
}
