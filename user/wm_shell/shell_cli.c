#include "shell_cli.h"
#include "app_cli.h"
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

    static const app_cli_rules_t rules = {
        .allow_size = false,
        .allow_scale = false,
        .dark_optional_value = false,
    };

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (!arg) {
            return -1;
        }
        app_cli_option_t opt;
        int common = app_cli_parse_common_option(argc, argv, &i, &rules, &opt, NULL, 0);
        if (common < 0) return -1;
        if (common > 0) {
            switch (opt.kind) {
            case APP_CLI_OPT_SOCKET:
                if (copy_bounded(out->socket_path, sizeof(out->socket_path),
                                 opt.value) != 0) {
                    return -1;
                }
                out->socket_explicit = true;
                break;
            case APP_CLI_OPT_PROBE:
                if (copy_bounded(out->probe_path, sizeof(out->probe_path),
                                 opt.value) != 0) {
                    return -1;
                }
                out->probe_explicit = true;
                break;
            case APP_CLI_OPT_SEED:
                out->seed = (gfx_seed_t)opt.u32;
                break;
            case APP_CLI_OPT_DARK:
                out->dark_mode = true;
                out->dark_explicit = true;
                break;
            case APP_CLI_OPT_LIGHT:
                out->dark_mode = false;
                out->dark_explicit = true;
                break;
            default:
                return -1;
            }
            continue;
        }
        if (strcmp(arg, "--shell-fd") == 0) {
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
        } else if (strcmp(arg, "--high-contrast") == 0) {
            out->high_contrast = true;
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
    if (!out || out_size == 0) {
        return -1;
    }
    const char *explicit_value = NULL;
    if (cfg && cfg->socket_explicit && cfg->socket_path[0] != '\0') {
        explicit_value = cfg->socket_path;
    }
    return app_cli_resolve_socket(explicit_value, env_socket, out, out_size);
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
    uint32_t raw = 0u;
    if (!env_scale || !app_cli_parse_u32(env_scale, 0u, UINT32_MAX, &raw)) {
        return 100u;
    }
    return ui_clamp_scale_pct(raw);
}

bool shell_cli_wallpaper_enabled(const shell_cli_config_t *cfg)
{
    return cfg && !cfg->no_wallpaper && cfg->wallpaper_path[0] != '\0';
}
