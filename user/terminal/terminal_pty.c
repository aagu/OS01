#define _GNU_SOURCE
#define _XOPEN_SOURCE 600
#define _DEFAULT_SOURCE

#include "terminal_pty.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pty.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

#define TERM_PTY_BUSYBOX_PATH    "/bin/busybox"
#define TERM_PTY_SH_PATH         "/bin/sh"
#define TERM_PTY_FD_SWEEP_MAX    64
#define TERM_PTY_EINTR_MAX       4
#define TERM_PTY_CLOSE_STEP_MS   10
#define TERM_PTY_CLOSE_WAIT_ITER 10 /* 100 ms per escalation step */

void term_pty_init(term_pty_t *pty)
{
    if (!pty) return;
    memset(pty, 0, sizeof(*pty));
    pty->master_fd = -1;
    pty->child_pid = -1;
}

int term_pty_resize(term_pty_t *pty, uint16_t cols, uint16_t rows,
                    uint16_t xpixel, uint16_t ypixel)
{
    if (!pty || pty->master_fd < 0) return -EINVAL;
    if (cols == 0u || rows == 0u) return -EINVAL;

    struct winsize ws;
    memset(&ws, 0, sizeof(ws));
    ws.ws_col = cols;
    ws.ws_row = rows;
    ws.ws_xpixel = xpixel;
    ws.ws_ypixel = ypixel;

    if (ioctl(pty->master_fd, TIOCSWINSZ, &ws) < 0) {
        int err = errno;
        return err > 0 ? -err : -EIO;
    }
    return 0;
}

int term_pty_spawn(const term_pty_opts_t *opts, term_pty_t *out)
{
    if (!opts || !out) return -EINVAL;
    term_pty_init(out);

    int open_flags = O_RDWR | O_NOCTTY;
#ifdef O_CLOEXEC
    open_flags |= O_CLOEXEC;
#endif
    int master_fd = open("/dev/ptmx", open_flags);
    if (master_fd < 0) {
        int err = errno;
        return err > 0 ? -err : -EIO;
    }

    (void)grantpt(master_fd);
    (void)unlockpt(master_fd);

    if (ptsname_r(master_fd, out->slave_path, sizeof(out->slave_path)) != 0) {
        int err = errno;
        close(master_fd);
        term_pty_init(out);
        return err > 0 ? -err : -EIO;
    }

    out->master_fd = master_fd;
    if (opts->cols > 0u && opts->rows > 0u) {
        (void)term_pty_resize(out, opts->cols, opts->rows,
                              opts->xpixel, opts->ypixel);
    }

    int sync_pipe[2] = { -1, -1 };
    if (pipe(sync_pipe) != 0) {
        int err = errno;
        close(master_fd);
        term_pty_init(out);
        return err > 0 ? -err : -EIO;
    }

    bool has_busybox = false;
    if (!opts->shell_path && !opts->exec_cmd) {
        struct stat st;
        has_busybox = (stat(TERM_PTY_BUSYBOX_PATH, &st) == 0);
    }

    pid_t pid = fork();
    if (pid < 0) {
        int err = errno;
        close(sync_pipe[0]);
        close(sync_pipe[1]);
        close(master_fd);
        term_pty_init(out);
        return err > 0 ? -err : -EAGAIN;
    }

    if (pid == 0) {
        close(sync_pipe[0]);
        close(master_fd);

        if (opts->before_exec) {
            opts->before_exec(opts->before_exec_ctx);
        }

        (void)setsid();
        int slave = open(out->slave_path, O_RDWR);
        if (slave < 0) {
            char err_tag = 'E';
            (void)write(sync_pipe[1], &err_tag, 1u);
            close(sync_pipe[1]);
            _exit(127);
        }

        (void)ioctl(slave, TIOCSCTTY, 0);
        (void)dup2(slave, 0);
        (void)dup2(slave, 1);
        (void)dup2(slave, 2);
        if (slave > 2) {
            close(slave);
        }

        char ok_tag = 'O';
        (void)write(sync_pipe[1], &ok_tag, 1u);
        close(sync_pipe[1]);

        /* Explicitly sweep fd 3..63 because OS01 exec may not enforce FD_CLOEXEC. */
        for (int fd = 3; fd < TERM_PTY_FD_SWEEP_MAX; ++fd) {
            close(fd);
        }

        sigset_t empty_mask;
        sigemptyset(&empty_mask);
        (void)sigprocmask(SIG_SETMASK, &empty_mask, NULL);

        signal(SIGINT, SIG_DFL);
        signal(SIGQUIT, SIG_DFL);
        signal(SIGTSTP, SIG_DFL);
        signal(SIGTTIN, SIG_DFL);
        signal(SIGTTOU, SIG_DFL);
        signal(SIGTERM, SIG_DFL);
        signal(SIGPIPE, SIG_DFL);
        signal(SIGHUP, SIG_DFL);

        if (opts->shell_path && opts->shell_argv) {
            execve(opts->shell_path, opts->shell_argv, environ);
        } else if (opts->exec_cmd && opts->exec_cmd[0] != '\0') {
            char *argv_cmd[] = { (char *)"sh", (char *)"-c", (char *)opts->exec_cmd, NULL };
            execve(TERM_PTY_SH_PATH, argv_cmd, environ);
        } else {
            const char *shell_path = has_busybox ? TERM_PTY_BUSYBOX_PATH : TERM_PTY_SH_PATH;
            char *argv_sh[] = { (char *)(has_busybox ? "-ash" : "-sh"), NULL };
            execve(shell_path, argv_sh, environ);
        }
        _exit(127);
    }

    /* Parent: wait for child setsid() + TIOCSCTTY handshake. */
    close(sync_pipe[1]);
    char sync_tag = 0;
    ssize_t sr = -1;
    for (int tries = 0; tries < TERM_PTY_EINTR_MAX; ++tries) {
        sr = read(sync_pipe[0], &sync_tag, 1u);
        if (sr >= 0 || errno != EINTR) break;
    }
    close(sync_pipe[0]);

    if (sr != 1 || sync_tag != 'O') {
        int wst = 0;
        (void)waitpid(pid, &wst, 0);
        close(master_fd);
        term_pty_init(out);
        return -EIO;
    }

    out->child_pid = pid;

    if (opts->nonblock) {
        int fl = fcntl(master_fd, F_GETFL, 0);
        if (fl >= 0) {
            (void)fcntl(master_fd, F_SETFL, fl | O_NONBLOCK);
        }
    }

    return 0;
}

ssize_t term_pty_read(term_pty_t *pty, void *buf, size_t cap)
{
    if (!pty || pty->master_fd < 0 || !buf || cap == 0u) return -EINVAL;

    for (int tries = 0; tries < TERM_PTY_EINTR_MAX; ++tries) {
        ssize_t n = read(pty->master_fd, buf, cap);
        if (n > 0) return n;
        if (n == 0) return -EPIPE;
        int err = errno;
        if (err == EINTR) continue;
        if (err == EAGAIN
#ifdef EWOULDBLOCK
            || err == EWOULDBLOCK
#endif
            ) return 0;
        if (err == EIO) return -EPIPE;
        return err > 0 ? -err : -EIO;
    }
    return 0;
}

ssize_t term_pty_write(term_pty_t *pty, const void *buf, size_t len)
{
    if (!pty || pty->master_fd < 0 || !buf || len == 0u) return -EINVAL;

    for (int tries = 0; tries < TERM_PTY_EINTR_MAX; ++tries) {
        ssize_t n = write(pty->master_fd, buf, len);
        if (n > 0) return n;
        if (n == 0) return 0;
        int err = errno;
        if (err == EINTR) continue;
        if (err == EAGAIN
#ifdef EWOULDBLOCK
            || err == EWOULDBLOCK
#endif
            ) return 0;
        if (err == EPIPE || err == EIO) return -EPIPE;
        return err > 0 ? -err : -EIO;
    }
    return 0;
}

bool term_pty_poll_exit(term_pty_t *pty, int *exit_status)
{
    if (!pty) return true;
    if (pty->exited) {
        if (exit_status) *exit_status = pty->exit_status;
        return true;
    }
    if (pty->child_pid <= 0) {
        pty->exited = true;
        pty->exit_status = 0;
        if (exit_status) *exit_status = 0;
        return true;
    }

    int st = 0;
    pid_t w = waitpid(pty->child_pid, &st, WNOHANG);
    if (w == pty->child_pid || (w < 0 && errno == ECHILD)) {
        pty->exited = true;
        pty->exit_status = (w == pty->child_pid) ? st : 0;
        pty->child_pid = -1;
        if (exit_status) *exit_status = pty->exit_status;
        return true;
    }
    return false;
}

static bool wait_child_bounded(term_pty_t *pty)
{
    for (int i = 0; i < TERM_PTY_CLOSE_WAIT_ITER; ++i) {
        if (term_pty_poll_exit(pty, NULL)) return true;
        (void)poll(NULL, 0, TERM_PTY_CLOSE_STEP_MS);
    }
    return term_pty_poll_exit(pty, NULL);
}

void term_pty_close(term_pty_t *pty)
{
    if (!pty) return;

    if (pty->master_fd >= 0) {
        close(pty->master_fd);
        pty->master_fd = -1;
    }

    if (pty->child_pid > 0 && !pty->exited) {
        if (!wait_child_bounded(pty)) {
            (void)kill(-pty->child_pid, SIGHUP);
            if (!wait_child_bounded(pty)) {
                (void)kill(-pty->child_pid, SIGKILL);
                (void)wait_child_bounded(pty);
            }
        }
    }
}
