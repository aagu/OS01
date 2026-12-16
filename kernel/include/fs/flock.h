#ifndef _KERNEL_FS_FLOCK_H
#define _KERNEL_FS_FLOCK_H

#include <stdint.h>
#include <sys/types.h>
#include <fs/file.h>

#ifndef F_GETLK
#define F_GETLK   5
#endif
#ifndef F_SETLK
#define F_SETLK   6
#endif
#ifndef F_SETLKW
#define F_SETLKW  7
#endif

#ifndef F_RDLCK
#define F_RDLCK   0
#endif
#ifndef F_WRLCK
#define F_WRLCK   1
#endif
#ifndef F_UNLCK
#define F_UNLCK   2
#endif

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

// POSIX fcntl(F_GETLK / F_SETLK / F_SETLKW) advisory byte-range locking.
// `kfl` is a kernel-space copy of the user struct flock (in/out for F_GETLK).
// `owner` is the calling process's files_t*, `owner_pid` is its TGID/PID.
// Returns 0 on success or -errno on error.
int flock_fcntl(file_t *f, files_t *owner, pid_t owner_pid,
                int cmd, struct flock *kfl);

// Release all advisory record locks held by `owner` on `f`'s underlying inode.
// Per POSIX, closing ANY descriptor referencing an inode releases all fcntl
// locks held by that process on that inode.
void flock_release_file(files_t *owner, file_t *f);

#ifdef OS01_HOST_TEST
// Reset global lock table state between host test cases.
void flock_test_reset(void);
#endif

#endif // _KERNEL_FS_FLOCK_H
