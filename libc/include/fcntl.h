#ifndef _FCNTL_H
#define _FCNTL_H 1

#include <sys/cdefs.h>
#include <sys/types.h>

#define O_RDONLY    0
#define O_WRONLY    1
#define O_RDWR      2
#define O_CREAT     0100
#define O_TRUNC     01000
#define O_APPEND    02000
#define O_EXCL      0200
#define O_NONBLOCK  04000
#define O_NOCTTY    0400
#define O_CLOEXEC   02000000

#define F_DUPFD     0
#define F_GETFD     1
#define F_SETFD     2
#define F_GETFL     3
#define F_SETFL     4
#define F_GETLK     5
#define F_SETLK     6
#define F_SETLKW    7
#define F_DUPFD_CLOEXEC 1030
#define F_ADD_SEALS     1033
#define F_GET_SEALS     1034

#define F_SEAL_SEAL         0x0001u
#define F_SEAL_SHRINK       0x0002u
#define F_SEAL_GROW         0x0004u
#define F_SEAL_WRITE        0x0008u
#define F_SEAL_FUTURE_WRITE 0x0010u

#define FD_CLOEXEC  1

#define F_RDLCK     0
#define F_WRLCK     1
#define F_UNLCK     2

#ifndef _OS01_STRUCT_FLOCK_DEFINED
#define _OS01_STRUCT_FLOCK_DEFINED 1
struct flock {
    short l_type;
    short l_whence;
    off_t l_start;
    off_t l_len;
    pid_t l_pid;
};
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* File-descriptor control.  F_GETFL/F_GETFD take no third argument;
 * F_SETFL/F_SETFD/F_DUPFD/F_DUPFD_CLOEXEC take an int.  Every other
 * command is rejected with EINVAL without a syscall.  Returns the
 * command's value, or -1 with errno set. */
int fcntl(int fd, int cmd, ...);
int openat(int dirfd, const char *path, int flags, ...);

#ifdef __cplusplus
}
#endif

#endif
