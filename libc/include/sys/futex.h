#ifndef _SYS_FUTEX_H
#define _SYS_FUTEX_H

#include <stdint.h>
#include <sys/syscall.h>

#define FUTEX_WAIT         0
#define FUTEX_WAKE         1
#define FUTEX_WAIT_TIMEOUT 2

static inline int futex(int *uaddr, int op, int val)
{
    return (int)syscall(SYS_futex, (uint64_t)uaddr, (uint64_t)op, (uint64_t)(uint32_t)val);
}

static inline int futex_wait_timeout(int *uaddr, int val, uint64_t timeout_ns)
{
    return (int)syscall4(SYS_futex, (uint64_t)uaddr, (uint64_t)FUTEX_WAIT_TIMEOUT,
                         (uint64_t)(uint32_t)val, timeout_ns);
}

#endif
