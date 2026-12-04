#ifndef _PTY_H
#define _PTY_H 1

#include <sys/cdefs.h>
#include <termios.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

int posix_openpt(int flags);
int grantpt(int fd);
int unlockpt(int fd);
char *ptsname(int fd);
int ptsname_r(int fd, char *buf, size_t buflen);
int openpty(int *amaster, int *aslave, char *name,
            const struct termios *termp, const struct winsize *winp);

#ifdef __cplusplus
}
#endif

#endif /* _PTY_H */
