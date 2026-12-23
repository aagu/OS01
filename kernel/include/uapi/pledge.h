#ifndef _UAPI_OS01_PLEDGE_H
#define _UAPI_OS01_PLEDGE_H

/*
 * Monotonic syscall-permission allow-mask bits for SYS_pledge (v1).
 *
 * A process starts with all bits allowed (internal deny mask == 0).
 * Calling SYS_pledge(allow_mask, 0) permanently drops any privilege bit
 * cleared in allow_mask. Attempting to re-enable a previously dropped bit
 * fails with -EPERM; unknown bits or non-zero flags fail with -EINVAL.
 */
#define OS01_PLEDGE_STDIO     (1ULL << 0)
#define OS01_PLEDGE_PATH_OPEN (1ULL << 1)
#define OS01_PLEDGE_ALL       (OS01_PLEDGE_STDIO | OS01_PLEDGE_PATH_OPEN)

#endif /* _UAPI_OS01_PLEDGE_H */
