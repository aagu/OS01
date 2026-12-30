#ifndef OS01_TERMINAL_PTY_H
#define OS01_TERMINAL_PTY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TERM_PTY_PATH_MAX 64u

typedef void (*term_pty_before_exec_cb_t)(void *ctx);

typedef struct {
    uint16_t cols;
    uint16_t rows;
    uint16_t xpixel;
    uint16_t ypixel;
    const char *exec_cmd;           /* NULL => login shell (/bin/busybox -ash or /bin/sh) */
    const char *shell_path;         /* optional explicit executable path */
    char *const *shell_argv;        /* optional explicit argv (used with shell_path) */
    bool nonblock;                  /* set O_NONBLOCK on master_fd after handshake */
    term_pty_before_exec_cb_t before_exec;
    void *before_exec_ctx;
} term_pty_opts_t;

typedef struct {
    int   master_fd;
    pid_t child_pid;
    char  slave_path[TERM_PTY_PATH_MAX];
    bool  exited;
    int   exit_status;
} term_pty_t;

void term_pty_init(term_pty_t *pty);

/* Spawn a child process attached to a fresh PTY session with sync_pipe
 * handshake (setsid + TIOCSCTTY + TIOCSWINSZ + fd/signal hygiene).
 * Returns 0 on success, negative -errno on failure. */
int term_pty_spawn(const term_pty_opts_t *opts, term_pty_t *out);

/* Update PTY window size via TIOCSWINSZ. Returns 0 or -errno. */
int term_pty_resize(term_pty_t *pty, uint16_t cols, uint16_t rows,
                    uint16_t xpixel, uint16_t ypixel);

/* Non-blocking/bounded-EINTR read from PTY master:
 *   > 0     : bytes read
 *     0     : EAGAIN / EWOULDBLOCK (no data ready right now)
 *   -EPIPE  : EOF (read == 0) or EIO (slave closed)
 *   -errno  : other error */
ssize_t term_pty_read(term_pty_t *pty, void *buf, size_t cap);

/* Non-blocking/bounded-EINTR write to PTY master:
 *   > 0     : bytes written
 *     0     : EAGAIN / EWOULDBLOCK
 *   -EPIPE  : EPIPE or EIO
 *   -errno  : other error */
ssize_t term_pty_write(term_pty_t *pty, const void *buf, size_t len);

/* Non-blocking child exit check via waitpid(WNOHANG).
 * Returns true once the child has exited (sets *exit_status if non-NULL). */
bool term_pty_poll_exit(term_pty_t *pty, int *exit_status);

/* Close master fd (triggering SIGHUP), escalate SIGHUP -> SIGKILL to -child_pid
 * if still alive past deadline, and reap child to avoid zombies. */
void term_pty_close(term_pty_t *pty);

#ifdef __cplusplus
}
#endif

#endif /* OS01_TERMINAL_PTY_H */
