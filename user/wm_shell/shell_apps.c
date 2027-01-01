#include "shell_apps.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef S_IXUGO
#define S_IXUGO (S_IXUSR | S_IXGRP | S_IXOTH)
#endif

#define SHELL_APP_CHILD_MAX 64u

typedef struct shell_app_child {
    bool used;
    pid_t pid;
} shell_app_child_t;

static shell_app_child_t s_app_children[SHELL_APP_CHILD_MAX];

static int app_child_reserve(void)
{
    for (size_t i = 0; i < SHELL_APP_CHILD_MAX; i++) {
        if (!s_app_children[i].used) {
            s_app_children[i].used = true;
            s_app_children[i].pid = 0;
            return (int)i;
        }
    }
    errno = EAGAIN;
    return -1;
}

static void app_child_release(int slot)
{
    if (slot >= 0 && (size_t)slot < SHELL_APP_CHILD_MAX) {
        s_app_children[slot].used = false;
        s_app_children[slot].pid = 0;
    }
}

static void app_child_assign(int slot, pid_t pid)
{
    if (slot >= 0 && (size_t)slot < SHELL_APP_CHILD_MAX) {
        s_app_children[slot].used = true;
        s_app_children[slot].pid = pid;
    }
}

static bool app_child_take(pid_t pid)
{
    for (size_t i = 0; i < SHELL_APP_CHILD_MAX; i++) {
        if (s_app_children[i].used && s_app_children[i].pid == pid) {
            s_app_children[i].used = false;
            s_app_children[i].pid = 0;
            return true;
        }
    }
    return false;
}

static const char *seed_to_name(gfx_seed_t seed)
{
    switch (seed) {
    case GFX_SEED_SLATE:  return "slate";
    case GFX_SEED_ORCHID: return "orchid";
    case GFX_SEED_CLAY:   return "clay";
    case GFX_SEED_SAGE:
    default:              return "sage";
    }
}

static int validate_exec_path(const char *path)
{
    struct stat st;

    if (!path || path[0] == '\0') {
        errno = EINVAL;
        return -1;
    }
    if (stat(path, &st) != 0) {
        int saved = errno;
        errno = (saved == ENOENT) ? ENOENT : EACCES;
        return -1;
    }
    if (!S_ISREG(st.st_mode) || (st.st_mode & S_IXUGO) == 0u) {
        errno = EACCES;
        return -1;
    }
    return 0;
}

static int spawn_clean(char *const argv[], const char *wm_socket, uint32_t scale_pct,
                       bool set_theme, gfx_seed_t seed, int dark, pid_t *out_pid)
{
    pid_t pid;
    char scale_buf[16];

    if (!argv || !argv[0] || argv[0][0] == '\0') {
        errno = EINVAL;
        return -1;
    }
    if (validate_exec_path(argv[0]) != 0) {
        return -1;
    }

    snprintf(scale_buf, sizeof(scale_buf), "%u", (unsigned)scale_pct);

    pid = fork();
    if (pid < 0) {
        return -1;
    }
    if (pid == 0) {
        sigset_t empty;
        sigemptyset(&empty);
        (void)sigprocmask(SIG_SETMASK, &empty, NULL);
        (void)signal(SIGINT, SIG_DFL);
        (void)signal(SIGTERM, SIG_DFL);
        (void)signal(SIGCHLD, SIG_DFL);
        (void)signal(SIGPIPE, SIG_DFL);

        /* Close every descriptor >= 3 so WM_SHELL_FD can never leak to children. */
        for (int fd = 3; fd < 256; fd++) {
            (void)close(fd);
        }
        (void)unsetenv("WM_SHELL_FD");
        if (wm_socket && wm_socket[0] != '\0') {
            (void)setenv("WM_SOCKET", wm_socket, 1);
        }
        if (scale_pct >= 100u && scale_pct <= 300u) {
            (void)setenv("OS01_SCALE", scale_buf, 1);
        }
        if (set_theme) {
            (void)setenv("OS01_THEME_SEED", seed_to_name(seed), 1);
            (void)setenv("OS01_THEME_DARK", dark ? "1" : "0", 1);
        }

        execv(argv[0], argv);
        _exit(127);
    }

    if (out_pid) {
        *out_pid = pid;
    }
    return 0;
}

int shell_launch_entry(const app_catalog_t *catalog, const char *id,
                       const char *wm_socket, uint32_t scale_pct,
                       gfx_seed_t seed, int dark, pid_t *out_pid)
{
    if (!catalog || !id || id[0] == '\0') {
        errno = EINVAL;
        return -1;
    }
    const app_entry_t *entry = app_catalog_find(catalog, id);
    if (!entry || !entry->argv || !entry->argv[0] || entry->argv[0][0] == '\0') {
        errno = ENOENT;
        return -1;
    }

    int slot = app_child_reserve();
    if (slot < 0) {
        return -1;
    }
    pid_t pid = 0;
    if (spawn_clean(entry->argv, wm_socket, scale_pct, true, seed, dark, &pid) != 0) {
        int saved = errno;
        app_child_release(slot);
        errno = saved;
        return -1;
    }
    app_child_assign(slot, pid);
    if (out_pid) {
        *out_pid = pid;
    }
    return 0;
}

int shell_app_poweroff(void)
{
    char *const argv[] = { (char *)"/bin/poweroff", NULL };
    return spawn_clean(argv, NULL, 0u, false, GFX_SEED_SAGE, 1, NULL);
}

int shell_apps_reap_children(bool *app_exit_127)
{
    if (app_exit_127) {
        *app_exit_127 = false;
    }
    int reaped = 0;
    for (;;) {
        int status = 0;
        pid_t p = waitpid(-1, &status, WNOHANG);
        if (p < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (p == 0) {
            break;
        }
        reaped++;
        bool was_app = app_child_take(p);
        if (was_app && app_exit_127 && WIFEXITED(status) &&
            WEXITSTATUS(status) == 127) {
            *app_exit_127 = true;
        }
    }
    return reaped;
}
