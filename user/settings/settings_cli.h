/*
 * user/settings/settings_cli.h — CLI argument parser for /bin/settings (GUI-6G)
 */
#ifndef OS01_SETTINGS_CLI_H
#define OS01_SETTINGS_CLI_H

#include "desktop_config.h"
#include "gfx_tokens.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SETTINGS_SOCKET_MAX 128u
#define SETTINGS_PATH_MAX   256u

typedef enum settings_section {
    SETTINGS_SEC_APPEARANCE = 0,
    SETTINGS_SEC_DISPLAY    = 1,
    SETTINGS_SEC_SERVICES   = 2,
    SETTINGS_SEC_SYSTEM     = 3,
    SETTINGS_SEC_COUNT      = 4
} settings_section_t;

typedef struct settings_cli_config {
    char               socket_path[SETTINGS_SOCKET_MAX];
    bool               socket_explicit;
    char               probe_path[SETTINGS_PATH_MAX];
    bool               probe_explicit;
    char               config_path[SETTINGS_PATH_MAX];
    bool               config_explicit;
    uint32_t           width;
    uint32_t           height;
    uint32_t           scale_pct;
    bool               scale_explicit;
    gfx_seed_t         seed;
    bool               seed_explicit;
    bool               dark_mode;
    bool               dark_explicit;
    settings_section_t initial_section;
} settings_cli_config_t;

void settings_cli_defaults(settings_cli_config_t *out);
int settings_cli_parse(int argc, char **argv, settings_cli_config_t *out);
const char *settings_section_name(settings_section_t sec);

#ifdef __cplusplus
}
#endif

#endif /* OS01_SETTINGS_CLI_H */
