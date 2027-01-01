/*
 * user/settings/settings_cli.c — CLI argument parser for /bin/settings (GUI-6G)
 */
#include "settings_cli.h"
#include "app_cli.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void settings_cli_defaults(settings_cli_config_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    (void)snprintf(out->socket_path, sizeof(out->socket_path), "%s",
                   app_cli_default_socket());
    out->width = 860u;
    out->height = 560u;
    out->scale_pct = 100u;
    out->seed = GFX_SEED_SAGE;
    out->dark_mode = false;
    out->initial_section = SETTINGS_SEC_APPEARANCE;

    const char *env_sock = getenv("WM_SOCKET");
    if (env_sock && env_sock[0] != '\0') {
        char path[APP_CLI_PATH_MAX];
        if (app_cli_normalize_socket(env_sock, path, sizeof(path)) == 0 &&
            strlen(path) < sizeof(out->socket_path)) {
            (void)snprintf(out->socket_path, sizeof(out->socket_path), "%s", path);
        }
    }
}

const char *settings_section_name(settings_section_t sec)
{
    switch (sec) {
    case SETTINGS_SEC_APPEARANCE: return "appearance";
    case SETTINGS_SEC_DISPLAY:    return "display";
    case SETTINGS_SEC_SERVICES:   return "services";
    case SETTINGS_SEC_SYSTEM:     return "system";
    default:                      return "appearance";
    }
}

static int set_section(settings_cli_config_t *out, const char *sec)
{
    if (strcmp(sec, "appearance") == 0) {
        out->initial_section = SETTINGS_SEC_APPEARANCE;
    } else if (strcmp(sec, "display") == 0) {
        out->initial_section = SETTINGS_SEC_DISPLAY;
    } else if (strcmp(sec, "services") == 0) {
        out->initial_section = SETTINGS_SEC_SERVICES;
    } else if (strcmp(sec, "system") == 0) {
        out->initial_section = SETTINGS_SEC_SYSTEM;
    } else {
        return -1;
    }
    return 0;
}

int settings_cli_parse(int argc, char **argv, settings_cli_config_t *out)
{
    if (!out) return -1;
    settings_cli_defaults(out);

    static const app_cli_rules_t rules = {
        .allow_size = true,
        .allow_scale = true,
        .dark_optional_value = false,
        .width_min = 240u,
        .width_max = 3840u,
        .height_min = 240u,
        .height_max = 2160u,
        .scale_valid = desktop_config_scale_is_valid,
    };

    for (int i = 1; i < argc; i++) {
        app_cli_option_t opt;
        int common = app_cli_parse_common_option(argc, argv, &i, &rules, &opt, NULL, 0);
        if (common < 0) return -1;
        if (common > 0) {
            switch (opt.kind) {
            case APP_CLI_OPT_SOCKET:
                if (strlen(opt.value) >= sizeof(out->socket_path)) return -1;
                (void)snprintf(out->socket_path, sizeof(out->socket_path), "%s", opt.value);
                out->socket_explicit = true;
                break;
            case APP_CLI_OPT_PROBE:
                if (strlen(opt.value) >= sizeof(out->probe_path)) return -1;
                (void)snprintf(out->probe_path, sizeof(out->probe_path), "%s", opt.value);
                out->probe_explicit = true;
                break;
            case APP_CLI_OPT_WIDTH:
                out->width = opt.u32;
                break;
            case APP_CLI_OPT_HEIGHT:
                out->height = opt.u32;
                break;
            case APP_CLI_OPT_SCALE:
                out->scale_pct = opt.u32;
                out->scale_explicit = true;
                break;
            case APP_CLI_OPT_SEED:
                out->seed = (gfx_seed_t)opt.u32;
                out->seed_explicit = true;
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
                break;
            }
            continue;
        }
        const char *arg = argv[i];
        if (strcmp(arg, "--config") == 0) {
            if (i + 1 >= argc) return -1;
            const char *v = argv[++i];
            if (v[0] == '\0' || strlen(v) >= sizeof(out->config_path)) return -1;
            (void)snprintf(out->config_path, sizeof(out->config_path), "%s", v);
            out->config_explicit = true;
        } else if (strcmp(arg, "--section") == 0) {
            if (i + 1 >= argc) return -1;
            if (set_section(out, argv[++i]) != 0) return -1;
        } else {
            return -1;
        }
    }
    return 0;
}
