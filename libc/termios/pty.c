#include <pty.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>

int posix_openpt(int flags) {
    return open("/dev/ptmx", flags);
}

int grantpt(int fd) {
    if (fd < 0) {
        errno = EBADF;
        return -1;
    }
    return 0;
}

int unlockpt(int fd) {
    int lock = 0;
    return ioctl(fd, TIOCSPTLCK, &lock);
}

int ptsname_r(int fd, char *buf, size_t buflen) {
    if (!buf) {
        errno = EINVAL;
        return EINVAL;
    }
    unsigned int ptn = 0;
    if (ioctl(fd, TIOCGPTN, &ptn) < 0) {
        return errno ? errno : ENOTTY;
    }
    int n = snprintf(buf, buflen, "/dev/pts%u", ptn);
    if (n < 0 || (size_t)n >= buflen) {
        errno = ERANGE;
        return ERANGE;
    }
    return 0;
}

char *ptsname(int fd) {
    static char pts_buf[32];
    if (ptsname_r(fd, pts_buf, sizeof(pts_buf)) != 0) {
        return NULL;
    }
    return pts_buf;
}

int openpty(int *amaster, int *aslave, char *name,
            const struct termios *termp, const struct winsize *winp) {
    if (!amaster || !aslave) {
        errno = EINVAL;
        return -1;
    }
    int master = posix_openpt(O_RDWR | O_NOCTTY);
    if (master < 0) {
        return -1;
    }
    if (grantpt(master) < 0 || unlockpt(master) < 0) {
        int saved = errno;
        close(master);
        errno = saved;
        return -1;
    }
    char slave_path[32];
    int rc = ptsname_r(master, slave_path, sizeof(slave_path));
    if (rc != 0) {
        close(master);
        errno = rc;
        return -1;
    }
    int slave = open(slave_path, O_RDWR | O_NOCTTY);
    if (slave < 0) {
        int saved = errno;
        close(master);
        errno = saved;
        return -1;
    }
    if (termp) {
        tcsetattr(slave, TCSANOW, termp);
    }
    if (winp) {
        ioctl(slave, TIOCSWINSZ, winp);
    }
    if (name) {
        strcpy(name, slave_path);
    }
    *amaster = master;
    *aslave = slave;
    return 0;
}
