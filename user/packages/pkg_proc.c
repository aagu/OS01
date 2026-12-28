#include "pkg_proc.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static void copy_str(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0u) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1u;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static void set_nonblock(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
}

void pkg_proc_init(pkg_proc_t *p, pkg_proc_line_cb on_line,
                   pkg_proc_done_cb on_done, void *user) {
    if (!p) return;
    memset(p, 0, sizeof(*p));
    p->pid = -1;
    p->stdout_fd = -1;
    p->stderr_fd = -1;
    p->on_line = on_line;
    p->on_done = on_done;
    p->user = user;
}

void pkg_proc_destroy(pkg_proc_t *p) {
    if (!p) return;
    pkg_proc_cancel(p);
    free(p->stdout_buf);
    p->stdout_buf = NULL;
    p->stdout_len = 0u;
    p->stdout_cap = 0u;
}

static void flush_partial_line(pkg_proc_t *p, bool is_stderr) {
    char *lbuf = is_stderr ? p->err_line : p->out_line;
    size_t *llen = is_stderr ? &p->err_line_len : &p->out_line_len;
    if (*llen > 0u) {
        lbuf[*llen] = '\0';
        if (p->on_line) p->on_line(p->user, lbuf, is_stderr);
        *llen = 0u;
    }
}

static void feed_stream(pkg_proc_t *p, const char *data, size_t n, bool is_stderr) {
    if (!is_stderr && p->stdout_buf && p->stdout_cap > 1u) {
        size_t avail = (p->stdout_cap - 1u) - p->stdout_len;
        size_t take = n < avail ? n : avail;
        if (take > 0u) {
            memcpy(p->stdout_buf + p->stdout_len, data, take);
            p->stdout_len += take;
            p->stdout_buf[p->stdout_len] = '\0';
        }
    }

    char *lbuf = is_stderr ? p->err_line : p->out_line;
    size_t *llen = is_stderr ? &p->err_line_len : &p->out_line_len;
    size_t lcap = is_stderr ? sizeof(p->err_line) : sizeof(p->out_line);

    for (size_t i = 0; i < n; i++) {
        char ch = data[i];
        if (ch == '\r') continue;
        if (ch == '\n') {
            lbuf[*llen] = '\0';
            if (p->on_line) p->on_line(p->user, lbuf, is_stderr);
            *llen = 0u;
        } else {
            if (*llen + 1u < lcap) {
                lbuf[(*llen)++] = ch;
            }
        }
    }
}

int pkg_proc_spawn(pkg_proc_t *p, const char *ospkg_bin, const char *root_dir,
                   pkg_job_kind_t kind, const char *target_pkg) {
    if (!p || p->running || !ospkg_bin || !ospkg_bin[0]) return -1;

    const char *subcmd = NULL;
    bool needs_pkg = false;
    switch (kind) {
    case PKG_JOB_LIST:        subcmd = "list"; break;
    case PKG_JOB_FILES:       subcmd = "files"; needs_pkg = true; break;
    case PKG_JOB_UPDATE:      subcmd = "update"; break;
    case PKG_JOB_INSTALL:     subcmd = "install"; needs_pkg = true; break;
    case PKG_JOB_UPGRADE:     subcmd = "upgrade"; needs_pkg = true; break;
    case PKG_JOB_UPGRADE_ALL: subcmd = "upgrade"; break;
    case PKG_JOB_REMOVE:      subcmd = "remove"; needs_pkg = true; break;
    case PKG_JOB_ROLLBACK:    subcmd = "rollback"; break;
    case PKG_JOB_VERIFY:      subcmd = "verify"; break;
    default:                  return -1;
    }
    if (needs_pkg && (!target_pkg || !target_pkg[0])) return -1;
    /* ospkg does not support '--' and rejects leading '-' as an unknown option. */
    if (needs_pkg && target_pkg[0] == '-') return -1;

    if (!p->stdout_buf) {
        p->stdout_buf = (char *)malloc(PKG_PROC_STDOUT_CAP);
        if (!p->stdout_buf) return -1;
        p->stdout_cap = PKG_PROC_STDOUT_CAP;
    }
    p->stdout_len = 0u;
    p->stdout_buf[0] = '\0';
    p->out_line_len = 0u;
    p->err_line_len = 0u;

    int out_pipe[2] = {-1, -1};
    int err_pipe[2] = {-1, -1};
    if (pipe(out_pipe) != 0) return -1;
    if (pipe(err_pipe) != 0) {
        close(out_pipe[0]);
        close(out_pipe[1]);
        return -1;
    }

    char *argv[8];
    int argc = 0;
    argv[argc++] = (char *)ospkg_bin;
    if (root_dir && root_dir[0]) {
        argv[argc++] = (char *)"--root";
        argv[argc++] = (char *)root_dir;
    }
    argv[argc++] = (char *)subcmd;
    if (needs_pkg) {
        argv[argc++] = (char *)target_pkg;
    }
    argv[argc] = NULL;

    pid_t pid = fork();
    if (pid < 0) {
        close(out_pipe[0]); close(out_pipe[1]);
        close(err_pipe[0]); close(err_pipe[1]);
        return -1;
    }
    if (pid == 0) {
        /* Child: redirect stdout & stderr to separate pipes, close >= 3. */
        (void)dup2(out_pipe[1], STDOUT_FILENO);
        (void)dup2(err_pipe[1], STDERR_FILENO);
        int devnull = open("/dev/null", O_RDONLY);
        if (devnull >= 0) {
            (void)dup2(devnull, STDIN_FILENO);
            if (devnull >= 3) close(devnull);
        }
        if (out_pipe[0] >= 3) close(out_pipe[0]);
        if (out_pipe[1] >= 3) close(out_pipe[1]);
        if (err_pipe[0] >= 3) close(err_pipe[0]);
        if (err_pipe[1] >= 3) close(err_pipe[1]);
        long max_fd = 1024;
#ifdef _SC_OPEN_MAX
        max_fd = sysconf(_SC_OPEN_MAX);
        if (max_fd <= 0 || max_fd > 1024) max_fd = 1024;
#endif
        for (int fd = 3; fd < (int)max_fd; fd++) {
            (void)close(fd);
        }
        execv(ospkg_bin, argv);
        _exit(127);
    }

    /* Parent */
    close(out_pipe[1]);
    close(err_pipe[1]);
    (void)fcntl(out_pipe[0], F_SETFD, FD_CLOEXEC);
    (void)fcntl(err_pipe[0], F_SETFD, FD_CLOEXEC);
    set_nonblock(out_pipe[0]);
    set_nonblock(err_pipe[0]);

    p->running = true;
    p->child_exited = false;
    p->stdout_eof = false;
    p->stderr_eof = false;
    p->pid = pid;
    p->stdout_fd = out_pipe[0];
    p->stderr_fd = err_pipe[0];
    p->exit_code = 0;
    p->kind = kind;
    copy_str(p->target_pkg, sizeof(p->target_pkg), target_pkg ? target_pkg : "");
    if (needs_pkg) {
        snprintf(p->cmd_label, sizeof(p->cmd_label), "ospkg %s %s", subcmd, target_pkg);
    } else {
        snprintf(p->cmd_label, sizeof(p->cmd_label), "ospkg %s", subcmd);
    }
    return 0;
}

static bool drain_fd(pkg_proc_t *p, int *fd_ptr, bool *eof_ptr, bool is_stderr) {
    if (*fd_ptr < 0 || *eof_ptr) return false;
    bool progress = false;
    char tmp[1024];
    for (;;) {
        ssize_t n = read(*fd_ptr, tmp, sizeof(tmp));
        if (n > 0) {
            progress = true;
            feed_stream(p, tmp, (size_t)n, is_stderr);
        } else if (n == 0) {
            flush_partial_line(p, is_stderr);
            close(*fd_ptr);
            *fd_ptr = -1;
            *eof_ptr = true;
            progress = true;
            break;
        } else {
            if (errno == EINTR) continue;
#ifdef EWOULDBLOCK
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
#else
            if (errno == EAGAIN) break;
#endif
            /* Hard read error: treat as EOF */
            flush_partial_line(p, is_stderr);
            close(*fd_ptr);
            *fd_ptr = -1;
            *eof_ptr = true;
            progress = true;
            break;
        }
    }
    return progress;
}

bool pkg_proc_poll_io(pkg_proc_t *p) {
    if (!p || !p->running) return false;
    bool progress = false;

    if (drain_fd(p, &p->stdout_fd, &p->stdout_eof, false)) progress = true;
    if (drain_fd(p, &p->stderr_fd, &p->stderr_eof, true)) progress = true;

    if (!p->child_exited && p->pid > 0) {
        int st = 0;
        pid_t r = waitpid(p->pid, &st, WNOHANG);
        if (r == p->pid) {
            p->child_exited = true;
            p->pid = -1;
            if (WIFEXITED(st)) {
                p->exit_code = WEXITSTATUS(st);
            } else if (WIFSIGNALED(st)) {
                p->exit_code = 128 + WTERMSIG(st);
            } else {
                p->exit_code = 1;
            }
            progress = true;
        } else if (r == -1 && errno == ECHILD) {
            p->child_exited = true;
            p->pid = -1;
            p->exit_code = 1;
            progress = true;
        }
    }

    /* EOF drain contract: only fire on_done after child_exited AND both pipes EOF. */
    if (p->child_exited && p->stdout_eof && p->stderr_eof) {
        pkg_job_kind_t done_kind = p->kind;
        char done_pkg[64];
        copy_str(done_pkg, sizeof(done_pkg), p->target_pkg);
        int done_code = p->exit_code;

        p->running = false;
        p->kind = PKG_JOB_NONE;
        if (p->on_done) {
            p->on_done(p->user, done_kind, done_pkg, done_code,
                       p->stdout_buf ? p->stdout_buf : "", p->stdout_len);
        }
        return true;
    }

    return progress;
}

void pkg_proc_cancel(pkg_proc_t *p) {
    if (!p) return;
    if (p->pid > 0) {
        (void)kill(p->pid, SIGTERM);
        int st = 0;
        pid_t r = 0;
        for (int i = 0; i < 50; i++) {
            r = waitpid(p->pid, &st, WNOHANG);
            if (r == p->pid || (r == -1 && errno == ECHILD)) break;
            if (r == -1 && errno == EINTR) continue;
            struct timespec ts = { 0, 5000000L };
            (void)nanosleep(&ts, NULL);
        }
        if (r == 0) {
            (void)kill(p->pid, SIGKILL);
            do {
                r = waitpid(p->pid, &st, 0);
            } while (r == -1 && errno == EINTR);
        }
        p->pid = -1;
    }
    if (p->stdout_fd >= 0) {
        close(p->stdout_fd);
        p->stdout_fd = -1;
    }
    if (p->stderr_fd >= 0) {
        close(p->stderr_fd);
        p->stderr_fd = -1;
    }
    p->running = false;
    p->child_exited = false;
    p->stdout_eof = true;
    p->stderr_eof = true;
    p->kind = PKG_JOB_NONE;
}
