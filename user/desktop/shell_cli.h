#ifndef OS01_SHELL_CLI_H
#define OS01_SHELL_CLI_H

#include <stdbool.h>
#include <stddef.h>

#define SHELL_SOCKET_MAX 128
#define SHELL_WALLPAPER_PATH_MAX 256

typedef struct shell_cli_config {
    char socket_path[SHELL_SOCKET_MAX];
    bool socket_explicit;
    char wallpaper_path[SHELL_WALLPAPER_PATH_MAX];
    bool wallpaper_explicit;
    bool no_wallpaper;
    char wallpaper_mode[16];
    bool mode_explicit;
} shell_cli_config_t;

/* Parses shell arguments; returns 0 on success, -1 on invalid argument/option. */
int shell_cli_parse(int argc, char **argv, shell_cli_config_t *out);
/* Resolves socket: non-empty --socket > non-empty env WM_SOCKET > /tmp/wm.sock.
 * Strips a leading unix:// prefix. Rejects TCP endpoints and empty values. */
int shell_cli_resolve_socket(const shell_cli_config_t *cfg, const char *env_socket,
                             char *out, size_t out_size);
bool shell_cli_wallpaper_enabled(const shell_cli_config_t *cfg);

#endif /* OS01_SHELL_CLI_H */
