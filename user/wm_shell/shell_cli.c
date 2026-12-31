#include "shell_cli.h"
#include <ui/theme.h>

#include <limits.h>
#include <stdlib.h>
#include <string.h>

static int copy_bounded(char *dst, size_t dst_size, const char *src)
{
    size_t len;
    if (!dst || dst_size == 0 || !src) {
        return -1;
    }
    len = strlen(src);
    if (len == 0 || len >= dst_size) {
        return -1;
    }
    memcpy(dst, src, len + 1);
    return 0;
}

static bool valid_mode(const char *mode)
{
    return strcmp(mode, "cover") == 0 || strcmp(mode, "contain") == 0 ||
           strcmp(mode, "center") == 0 || strcmp(mode, "stretch") == 0;
}

static int parse_seed(const char *val, gfx_seed_t *out)
{
    if (!val || !out) {
        return -1;
    }
    if (strcmp(val, "sage") == 0) {
        *out = GFX_SEED_SAGE;
        return 0;
    }
    if (strcmp(val, "slate") == 0) {
        *out = GFX_SEED_SLATE;
        return 0;
    }
    if (strcmp(val, "orchid") == 0) {
        *out = GFX_SEED_ORCHID;
        return 0;
    }
    if (strcmp(val, "clay") == 0) {
        *out = GFX_SEED_CLAY;
        return 0;
    }
    return -1;
}

static int parse_fd_str(const char *s, int *out_fd)
{
    unsigned long val = 0;
    size_t i = 0;

    if (!s || s[0] == '\0' || !out_fd) {
        return -1;
    }
    for (i = 0; s[i] != '\0'; i++) {
        if (s[i] < '0' || s[i] > '9') {
            return -1;
        }
        val = val * 10ul + (unsigned long)(s[i] - '0');
        if (val > 65535ul) {
            return -1;
        }
    }
    if (val < 3ul) {
        return -1;
    }
    *out_fd = (int)val;
    return 0;
}

int shell_cli_parse(int argc, char **argv, shell_cli_config_t *out)
{
    if (!out) {
        return -1;
    }
    memset(out, 0, sizeof(*out));
    out->shell_fd = -1;
    out->seed = GFX_SEED_SAGE;
    (void)copy_bounded(out->wallpaper_path, sizeof(out->wallpaper_path),
                       "/usr/share/wallpapers/default.jpg");
    (void)copy_bounded(out->wallpaper_mode, sizeof(out->wallpaper_mode), "cover");

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (!arg) {
            return -1;
        }
        if (strcmp(arg, "--socket") == 0) {
            if (i + 1 >= argc) return -1;
            const char *val = argv[++i];
            if (strncmp(val, "tcp://", 6) == 0) return -1;
            if (copy_bounded(out->socket_path, sizeof(out->socket_path), val) != 0) {
                return -1;
            }
            out->socket_explicit = true;
        } else if (strcmp(arg, "--shell-fd") == 0) {
            int fd = -1;
            if (i + 1 >= argc) return -1;
            if (parse_fd_str(argv[++i], &fd) != 0) return -1;
            out->shell_fd = fd;
            out->shell_fd_explicit = true;
        } else if (strcmp(arg, "--wallpaper") == 0) {
            if (i + 1 >= argc) return -1;
            if (copy_bounded(out->wallpaper_path, sizeof(out->wallpaper_path), argv[++i]) != 0) {
                return -1;
            }
            out->wallpaper_explicit = true;
        } else if (strcmp(arg, "--no-wallpaper") == 0) {
            out->no_wallpaper = true;
        } else if (strcmp(arg, "--wallpaper-mode") == 0) {
            if (i + 1 >= argc) return -1;
            const char *val = argv[++i];
            if (!valid_mode(val)) return -1;
            if (copy_bounded(out->wallpaper_mode, sizeof(out->wallpaper_mode), val) != 0) {
                return -1;
            }
            out->mode_explicit = true;
        } else if (strcmp(arg, "--seed") == 0) {
            if (i + 1 >= argc) return -1;
            if (parse_seed(argv[++i], &out->seed) != 0) return -1;
        } else if (strcmp(arg, "--dark") == 0) {
            out->dark_mode = true;
            out->dark_explicit = true;
        } else if (strcmp(arg, "--light") == 0) {
            out->dark_mode = false;
            out->dark_explicit = true;
        } else if (strcmp(arg, "--high-contrast") == 0) {
            out->high_contrast = true;
        } else if (strcmp(arg, "--probe") == 0) {
            if (i + 1 >= argc) return -1;
            if (copy_bounded(out->probe_path, sizeof(out->probe_path), argv[++i]) != 0) {
                return -1;
            }
            out->probe_explicit = true;
        } else {
            return -1;
        }
    }

    if (out->shell_fd_explicit && out->socket_explicit) {
        return -1;
    }
    return 0;
}

int shell_cli_resolve_socket(const shell_cli_config_t *cfg, const char *env_socket,
                             char *out, size_t out_size)
{
    const char *raw = NULL;
    if (!out || out_size == 0) {
        return -1;
    }
    if (cfg && cfg->socket_explicit && cfg->socket_path[0] != '\0') {
        raw = cfg->socket_path;
    } else if (env_socket && env_socket[0] != '\0') {
        raw = env_socket;
    } else {
        raw = "/tmp/wm.sock";
    }
    if (strncmp(raw, "tcp://", 6) == 0) {
        return -1;
    }
    if (strncmp(raw, "unix://", 7) == 0) {
        raw += 7;
    }
    return copy_bounded(out, out_size, raw);
}

int shell_cli_resolve_shell_fd(const shell_cli_config_t *cfg, const char *env_shell_fd,
                               int *out_fd)
{
    if (!out_fd) {
        return -1;
    }
    *out_fd = -1;
    if (cfg && cfg->shell_fd_explicit) {
        if (cfg->shell_fd < 3) {
            return -1;
        }
        *out_fd = cfg->shell_fd;
        return 1;
    }
    if (env_shell_fd && env_shell_fd[0] != '\0') {
        int fd = -1;
        if (parse_fd_str(env_shell_fd, &fd) != 0) {
            return -1;
        }
        *out_fd = fd;
        return 1;
    }
    return 0;
}

uint32_t shell_cli_resolve_scale_pct(const char *env_scale)
{
    unsigned long val = 0;
    size_t i = 0;

    if (!env_scale || env_scale[0] == '\0') {
        return 100u;
    }
    for (i = 0; env_scale[i] != '\0'; i++) {
        if (env_scale[i] < '0' || env_scale[i] > '9') {
            return 100u;
        }
        val = val * 10ul + (unsigned long)(env_scale[i] - '0');
        if (val > 1000ul) {
            val = 1000ul;
            break;
        }
    }
    return ui_clamp_scale_pct((uint32_t)val);
}

bool shell_cli_wallpaper_enabled(const shell_cli_config_t *cfg)
{
    return cfg && !cfg->no_wallpaper && cfg->wallpaper_path[0] != '\0';
}
