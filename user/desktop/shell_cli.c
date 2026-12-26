#include "shell_cli.h"

#include <stdio.h>
#include <string.h>

#include <wm/wm_proto.h>

static bool valid_mode(const char *mode)
{
    return mode && (strcmp(mode, "cover") == 0 ||
                    strcmp(mode, "contain") == 0 ||
                    strcmp(mode, "stretch") == 0 ||
                    strcmp(mode, "center") == 0);
}

int shell_cli_parse(int argc, char **argv, shell_cli_config_t *out)
{
    if (!out) {
        return -1;
    }
    memset(out, 0, sizeof(*out));
    snprintf(out->wallpaper_path, sizeof(out->wallpaper_path),
             "/usr/share/wallpapers/default.jpg");
    snprintf(out->wallpaper_mode, sizeof(out->wallpaper_mode), "cover");

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--socket") == 0) {
            if (i + 1 >= argc) return -1;
            const char *v = argv[++i];
            if (v[0] == '\0' || strlen(v) >= sizeof(out->socket_path)) return -1;
            snprintf(out->socket_path, sizeof(out->socket_path), "%s", v);
            out->socket_explicit = true;
        } else if (strcmp(argv[i], "--wallpaper") == 0) {
            if (i + 1 >= argc) return -1;
            const char *v = argv[++i];
            if (strlen(v) >= sizeof(out->wallpaper_path)) return -1;
            snprintf(out->wallpaper_path, sizeof(out->wallpaper_path), "%s", v);
            out->wallpaper_explicit = true;
            out->no_wallpaper = false;
        } else if (strcmp(argv[i], "--no-wallpaper") == 0) {
            out->no_wallpaper = true;
        } else if (strcmp(argv[i], "--wallpaper-mode") == 0) {
            if (i + 1 >= argc) return -1;
            const char *v = argv[++i];
            if (!valid_mode(v)) return -1;
            snprintf(out->wallpaper_mode, sizeof(out->wallpaper_mode), "%s", v);
            out->mode_explicit = true;
        } else {
            return -1;
        }
    }
    return 0;
}

int shell_cli_resolve_socket(const shell_cli_config_t *cfg, const char *env_socket,
                             char *out, size_t out_size)
{
    if (!cfg || !out || out_size == 0) {
        return -1;
    }
    const char *pick = NULL;
    if (cfg->socket_explicit) {
        pick = cfg->socket_path;
    } else if (env_socket != NULL && env_socket[0] != '\0') {
        pick = env_socket;
    } else {
        pick = WM_DEFAULT_SOCKET_PATH;
    }
    if (!pick || pick[0] == '\0') {
        return -1;
    }
    if (strncmp(pick, "tcp://", 6) == 0) {
        return -1;
    }
    if (strncmp(pick, "unix://", 7) == 0) {
        pick += 7;
        if (pick[0] == '\0') {
            return -1;
        }
    }
    if (strlen(pick) >= out_size) {
        return -1;
    }
    snprintf(out, out_size, "%s", pick);
    return 0;
}

bool shell_cli_wallpaper_enabled(const shell_cli_config_t *cfg)
{
    return cfg && !cfg->no_wallpaper && cfg->wallpaper_path[0] != '\0';
}
