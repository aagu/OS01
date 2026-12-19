/* config/dte/dte_os01_compat.c — Small POSIX compatibility helpers for dte on OS01. */

#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

void *memccpy(void *dest, const void *src, int c, size_t n)
{
    unsigned char *d = (unsigned char *)dest;
    const unsigned char *s = (const unsigned char *)src;
    unsigned char target = (unsigned char)c;
    for (size_t i = 0; i < n; i++) {
        d[i] = s[i];
        if (s[i] == target) {
            return d + i + 1;
        }
    }
    return NULL;
}

int ffs(int i)
{
    if (i == 0) {
        return 0;
    }
    unsigned int u = (unsigned int)i;
    int bit = 1;
    while ((u & 1u) == 0) {
        u >>= 1;
        bit++;
    }
    return bit;
}

static int check_stat_mode(const struct stat *st, int mode)
{
    if (mode == F_OK) {
        return 0;
    }
    /* OS01 runs as root (uid 0) in single-user mode; honor execute bit for X_OK. */
    if ((mode & X_OK) && !(st->st_mode & 0111)) {
        errno = EACCES;
        return -1;
    }
    if ((mode & R_OK) && !(st->st_mode & 0444)) {
        errno = EACCES;
        return -1;
    }
    if ((mode & W_OK) && !(st->st_mode & 0222)) {
        errno = EACCES;
        return -1;
    }
    return 0;
}

int faccessat(int dirfd, const char *path, int mode, int flags)
{
    struct stat st;
    if (fstatat(dirfd, path, &st, flags) != 0) {
        return -1;
    }
    return check_stat_mode(&st, mode);
}

int access(const char *path, int mode)
{
    return faccessat(AT_FDCWD, path, mode, 0);
}

int utimensat(int dirfd, const char *pathname, const struct timespec times[2], int flags)
{
    (void)flags;
    if (dirfd != AT_FDCWD) {
        errno = ENOSYS;
        return -1;
    }
    if (!times) {
        return utimes(pathname, NULL);
    }
    struct timeval tv[2];
    tv[0].tv_sec = times[0].tv_sec;
    tv[0].tv_usec = times[0].tv_nsec / 1000;
    tv[1].tv_sec = times[1].tv_sec;
    tv[1].tv_usec = times[1].tv_nsec / 1000;
    return utimes(pathname, tv);
}
