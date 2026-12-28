#ifndef OS01_PACKAGES_PROC_H
#define OS01_PACKAGES_PROC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define PKG_PROC_STDOUT_CAP  (256u * 1024u)

typedef enum {
    PKG_JOB_NONE = 0,
    PKG_JOB_LIST,
    PKG_JOB_FILES,
    PKG_JOB_UPDATE,
    PKG_JOB_INSTALL,
    PKG_JOB_UPGRADE,
    PKG_JOB_UPGRADE_ALL,
    PKG_JOB_REMOVE,
    PKG_JOB_ROLLBACK,
    PKG_JOB_VERIFY,
} pkg_job_kind_t;

typedef void (*pkg_proc_line_cb)(void *user, const char *line, bool is_stderr);
typedef void (*pkg_proc_done_cb)(void *user, pkg_job_kind_t kind,
                                 const char *target_pkg, int exit_code,
                                 const char *stdout_buf, size_t stdout_len);

typedef struct {
    bool running;
    bool child_exited;
    bool stdout_eof;
    bool stderr_eof;
    pid_t pid;
    int stdout_fd;
    int stderr_fd;
    int exit_code;
    pkg_job_kind_t kind;
    char target_pkg[64];
    char cmd_label[128];

    /* Accumulated stdout for structured parsing (list/files/verify). */
    char *stdout_buf;
    size_t stdout_len;
    size_t stdout_cap;

    /* Partial line accumulators for real-time log streaming. */
    char out_line[512];
    size_t out_line_len;
    char err_line[512];
    size_t err_line_len;

    pkg_proc_line_cb on_line;
    pkg_proc_done_cb on_done;
    void *user;
} pkg_proc_t;

void pkg_proc_init(pkg_proc_t *p, pkg_proc_line_cb on_line,
                   pkg_proc_done_cb on_done, void *user);
void pkg_proc_destroy(pkg_proc_t *p);

/* Spawn ospkg asynchronously with separate non-blocking stdout and stderr pipes.
 * Returns 0 on success, -1 on failure (e.g., already running or fork/pipe error). */
int pkg_proc_spawn(pkg_proc_t *p, const char *ospkg_bin, const char *root_dir,
                   pkg_job_kind_t kind, const char *target_pkg);

/* Drain non-blocking stdout/stderr pipes and reap child.
 * Fires on_done ONLY after child_exited AND stdout_eof AND stderr_eof.
 * Returns true if any progress (data read or completion) occurred. */
bool pkg_proc_poll_io(pkg_proc_t *p);

/* Kill any running child (used on app exit). */
void pkg_proc_cancel(pkg_proc_t *p);

#endif
