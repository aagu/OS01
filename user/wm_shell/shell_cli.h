#ifndef OS01_WM_SHELL_CLI_H
#define OS01_WM_SHELL_CLI_H

#include "gfx_tokens.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SHELL_SOCKET_MAX 128
#define SHELL_WALLPAPER_PATH_MAX 256
#define SHELL_PROBE_PATH_MAX 256

typedef struct shell_cli_config {
    char socket_path[SHELL_SOCKET_MAX];
    bool socket_explicit;
    char wallpaper_path[SHELL_WALLPAPER_PATH_MAX];
    bool wallpaper_explicit;
    bool no_wallpaper;
    char wallpaper_mode[16];
    bool mode_explicit;
    /* GUI-6D extensions */
    int shell_fd;
    bool shell_fd_explicit;
    gfx_seed_t seed;
    bool dark_mode;
    bool dark_explicit;
    bool high_contrast;
    char probe_path[SHELL_PROBE_PATH_MAX];
    bool probe_explicit;
} shell_cli_config_t;

/* Parses shell arguments; returns 0 on success, -1 on invalid argument/option. */
int shell_cli_parse(int argc, char **argv, shell_cli_config_t *out);

/* Resolves socket: non-empty --socket > non-empty env WM_SOCKET > WM_DEFAULT_SOCKET_PATH.
 * Strips a leading unix:// prefix. Rejects TCP endpoints and empty values. */
int shell_cli_resolve_socket(const shell_cli_config_t *cfg, const char *env_socket,
                             char *out, size_t out_size);

/* Resolves privileged shell fd: --shell-fd > env WM_SHELL_FD > none (-1).
 * Returns:
 *   1 if a valid fd >= 3 was resolved (*out_fd set),
 *   0 if neither --shell-fd nor WM_SHELL_FD was provided (*out_fd = -1),
 *  -1 if an explicit --shell-fd or non-empty WM_SHELL_FD is malformed or < 3. */
int shell_cli_resolve_shell_fd(const shell_cli_config_t *cfg, const char *env_shell_fd,
                               int *out_fd);

/* Parses OS01_SCALE env string and clamps to [100, 300] via gui_clamp_scale_pct(). */
uint32_t shell_cli_resolve_scale_pct(const char *env_scale);

bool shell_cli_wallpaper_enabled(const shell_cli_config_t *cfg);

#endif /* OS01_WM_SHELL_CLI_H */
