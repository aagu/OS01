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

const shell_app_desc_t g_shell_apps[SHELL_APP_COUNT] = {
    {
        .id = SHELL_APP_TERMINAL,
        .label = "终端",
        .alias1 = "terminal",
        .alias2 = "sh",
        .exec_path = "/bin/terminal",
        .icon = GFX_ICON_TERMINAL,
        .pin_mask = SHELL_PIN_DESKTOP | SHELL_PIN_COMPACT | SHELL_PIN_MOBILE,
    },
    {
        .id = SHELL_APP_MONITOR,
        .label = "系统监控",
        .alias1 = "monitor",
        .alias2 = "cpu",
        .exec_path = "/bin/pulse",
        .icon = GFX_ICON_MONITOR,
        .pin_mask = SHELL_PIN_DESKTOP | SHELL_PIN_COMPACT | SHELL_PIN_MOBILE,
    },
    {
        .id = SHELL_APP_FILES,
        .label = "文件",
        .alias1 = "files",
        .alias2 = "folder",
        .exec_path = "/bin/files",
        .icon = GFX_ICON_FILES,
        .pin_mask = SHELL_PIN_DESKTOP | SHELL_PIN_COMPACT | SHELL_PIN_MOBILE,
    },
    {
        .id = SHELL_APP_PACKAGES,
        .label = "软件包",
        .alias1 = "packages",
        .alias2 = "ospkg",
        .exec_path = "/bin/packages",
        .icon = GFX_ICON_PACKAGES,
        .pin_mask = SHELL_PIN_COMPACT,
    },
    {
        .id = SHELL_APP_SETTINGS,
        .label = "系统设置",
        .alias1 = "settings",
        .alias2 = "config",
        .exec_path = "/bin/settings",
        .icon = GFX_ICON_SETTINGS,
        .pin_mask = SHELL_PIN_COMPACT,
    },
    {
        .id = SHELL_APP_EDITOR,
        .label = "编辑器",
        .alias1 = "editor",
        .alias2 = "code",
        .exec_path = "/bin/editor",
        .icon = GFX_ICON_EDITOR,
        .pin_mask = 0u,
    },
};

static char ascii_lower(char c)
{
    if (c >= 'A' && c <= 'Z') {
        return (char)(c + ('a' - 'A'));
    }
    return c;
}

static bool str_contains_ci(const char *haystack, const char *needle)
{
    size_t nlen;
    size_t hlen;
    if (!haystack || !needle) {
        return false;
    }
    nlen = strlen(needle);
    if (nlen == 0) {
        return true;
    }
    hlen = strlen(haystack);
    if (nlen > hlen) {
        return false;
    }
    for (size_t i = 0; i + nlen <= hlen; i++) {
        size_t j = 0;
        while (j < nlen && ascii_lower(haystack[i + j]) == ascii_lower(needle[j])) {
            j++;
        }
        if (j == nlen) {
            return true;
        }
    }
    return false;
}

const shell_app_desc_t *shell_app_get(shell_app_id_t id)
{
    if ((uint32_t)id >= (uint32_t)SHELL_APP_COUNT) {
        return NULL;
    }
    return &g_shell_apps[id];
}

shell_app_id_t shell_app_match_title(const char *title)
{
    if (!title || title[0] == '\0') {
        return SHELL_APP_UNKNOWN;
    }
    for (size_t i = 0; i < SHELL_APP_COUNT; i++) {
        const shell_app_desc_t *a = &g_shell_apps[i];
        if (str_contains_ci(title, a->label) ||
            str_contains_ci(title, a->alias1) ||
            (a->alias2 && str_contains_ci(title, a->alias2))) {
            return a->id;
        }
    }
    return SHELL_APP_UNKNOWN;
}

size_t shell_app_filter(const char *query, shell_app_id_t *out_ids, size_t max_ids)
{
    size_t count = 0;
    if (!out_ids || max_ids == 0) {
        return 0;
    }
    for (size_t i = 0; i < SHELL_APP_COUNT && count < max_ids; i++) {
        const shell_app_desc_t *a = &g_shell_apps[i];
        if (!query || query[0] == '\0' ||
            str_contains_ci(a->label, query) ||
            str_contains_ci(a->alias1, query) ||
            (a->alias2 && str_contains_ci(a->alias2, query))) {
            out_ids[count++] = a->id;
        }
    }
    return count;
}

size_t shell_app_pinned(uint32_t pin_bit, shell_app_id_t *out_ids, size_t max_ids)
{
    size_t count = 0;
    if (!out_ids || max_ids == 0) {
        return 0;
    }
    for (size_t i = 0; i < SHELL_APP_COUNT && count < max_ids; i++) {
        if ((g_shell_apps[i].pin_mask & pin_bit) != 0u) {
            out_ids[count++] = g_shell_apps[i].id;
        }
    }
    return count;
}

bool shell_app_exists(shell_app_id_t id)
{
    const shell_app_desc_t *a = shell_app_get(id);
    if (!a || !a->exec_path) {
        return false;
    }
    return access(a->exec_path, X_OK) == 0;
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

int shell_app_launch(shell_app_id_t id, const char *wm_socket, uint32_t scale_pct,
                     pid_t *out_pid)
{
    const shell_app_desc_t *a = shell_app_get(id);
    if (!a || !a->exec_path) {
        errno = EINVAL;
        return -1;
    }
    char *const argv[] = { (char *)a->exec_path, NULL };
    return spawn_clean(argv, wm_socket, scale_pct, false, GFX_SEED_SAGE, 1, out_pid);
}

int shell_app_launch_themed(shell_app_id_t id, const char *wm_socket,
                            uint32_t scale_pct, gfx_seed_t seed, int dark,
                            pid_t *out_pid)
{
    const shell_app_desc_t *a = shell_app_get(id);
    if (!a || !a->exec_path) {
        errno = EINVAL;
        return -1;
    }
    char *const argv[] = { (char *)a->exec_path, NULL };
    return spawn_clean(argv, wm_socket, scale_pct, true, seed, dark, out_pid);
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
