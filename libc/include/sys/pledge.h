#ifndef _SYS_PLEDGE_H
#define _SYS_PLEDGE_H

#include <stdint.h>

/*
 * Monotonic syscall-permission allow-mask bits for os01_pledge() (v1).
 * Must match kernel/include/uapi/pledge.h.
 */
#define OS01_PLEDGE_STDIO     (1ULL << 0)
#define OS01_PLEDGE_PATH_OPEN (1ULL << 1)
#define OS01_PLEDGE_ALL       (OS01_PLEDGE_STDIO | OS01_PLEDGE_PATH_OPEN)

#ifdef __cplusplus
extern "C" {
#endif

int os01_pledge(uint64_t allow_mask, uint64_t flags);

#ifdef __cplusplus
}
#endif

#endif /* _SYS_PLEDGE_H */
