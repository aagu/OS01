/*
 * config/sqlite3/os01_shell_compat.c — minimal POSIX compatibility shims for
 * SQLite3's CLI shell (shell.c) on OS01.
 *
 * Kept strictly out of upstream thirdpart/sqlite3/ and out of libsqlite3.a;
 * linked only into /bin/sqlite3.
 */

#include "sqlite3_os01_compat.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <utime.h>
#include <string.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

int gethostname(char *name, size_t len)
{
    if (!name || len == 0) {
        errno = EINVAL;
        return -1;
    }

    struct utsname u;
    const char *host = "os01";
    if (uname(&u) == 0 && u.nodename[0] != '\0') {
        host = u.nodename;
    }

    size_t n = strlen(host);
    if (n >= len) {
        memcpy(name, host, len - 1);
        name[len - 1] = '\0';
        errno = ENAMETOOLONG;
        return -1;
    }
    memcpy(name, host, n + 1);
    return 0;
}

int getrusage(int who, struct rusage *usage)
{
    if (!usage) {
        errno = EFAULT;
        return -1;
    }
    if (who != RUSAGE_SELF && who != RUSAGE_CHILDREN) {
        errno = EINVAL;
        return -1;
    }
    memset(usage, 0, sizeof(*usage));

    if (who == RUSAGE_SELF) {
        struct timespec ts;
        if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
            usage->ru_utime.tv_sec  = ts.tv_sec;
            usage->ru_utime.tv_usec = ts.tv_nsec / 1000;
        }
    }
    return 0;
}

int setvbuf(FILE *stream, char *buf, int mode, size_t size)
{
    (void)buf;
    (void)size;
    if (!stream) {
        errno = EBADF;
        return -1;
    }
    if (mode != _IOFBF && mode != _IOLBF && mode != _IONBF) {
        errno = EINVAL;
        return -1;
    }
    (void)fflush(stream);
    return 0;
}

int system(const char *command)
{
    if (!command) {
        struct stat st;
        return (stat("/bin/sh", &st) == 0 && (st.st_mode & 0111)) ? 1 : 0;
    }

    pid_t pid = fork();
    if (pid < 0) {
        return -1;
    }
    if (pid == 0) {
        execl("/bin/sh", "sh", "-c", command, (char *)NULL);
        _exit(127);
    }

    int status = 0;
    for (;;) {
        pid_t r = waitpid(pid, &status, 0);
        if (r == pid) {
            return status;
        }
        if (r < 0 && errno == EINTR) {
            continue;
        }
        return -1;
    }
}

#define OS01_POPEN_MAX 16

static struct {
    FILE *fp;
    pid_t pid;
} g_popen_slots[OS01_POPEN_MAX];

FILE *popen(const char *command, const char *type)
{
    if (!command || !type || (type[0] != 'r' && type[0] != 'w') || type[1] != '\0') {
        errno = EINVAL;
        return NULL;
    }

    int slot = -1;
    for (int i = 0; i < OS01_POPEN_MAX; i++) {
        if (!g_popen_slots[i].fp) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        errno = EMFILE;
        return NULL;
    }

    int pfd[2];
    if (pipe(pfd) < 0) {
        return NULL;
    }

    int reading = (type[0] == 'r');
    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return NULL;
    }

    if (pid == 0) {
        if (reading) {
            close(pfd[0]);
            if (pfd[1] != STDOUT_FILENO) {
                dup2(pfd[1], STDOUT_FILENO);
                close(pfd[1]);
            }
        } else {
            close(pfd[1]);
            if (pfd[0] != STDIN_FILENO) {
                dup2(pfd[0], STDIN_FILENO);
                close(pfd[0]);
            }
        }
        execl("/bin/sh", "sh", "-c", command, (char *)NULL);
        _exit(127);
    }

    int parent_fd = reading ? pfd[0] : pfd[1];
    close(reading ? pfd[1] : pfd[0]);

    FILE *fp = fdopen(parent_fd, type);
    if (!fp) {
        close(parent_fd);
        int status = 0;
        (void)waitpid(pid, &status, 0);
        return NULL;
    }

    g_popen_slots[slot].fp  = fp;
    g_popen_slots[slot].pid = pid;
    return fp;
}

int pclose(FILE *stream)
{
    if (!stream) {
        errno = EINVAL;
        return -1;
    }

    pid_t pid = -1;
    for (int i = 0; i < OS01_POPEN_MAX; i++) {
        if (g_popen_slots[i].fp == stream) {
            pid = g_popen_slots[i].pid;
            g_popen_slots[i].fp  = NULL;
            g_popen_slots[i].pid = 0;
            break;
        }
    }

    (void)fclose(stream);
    if (pid <= 0) {
        errno = ECHILD;
        return -1;
    }

    int status = 0;
    for (;;) {
        pid_t r = waitpid(pid, &status, 0);
        if (r == pid) {
            return status;
        }
        if (r < 0 && errno == EINTR) {
            continue;
        }
        return -1;
    }
}

int utime(const char *filename, const struct utimbuf *times)
{
    (void)times;
    if (!filename) {
        errno = EINVAL;
        return -1;
    }
    struct stat st;
    if (stat(filename, &st) < 0) {
        return -1;
    }
    return 0;
}
