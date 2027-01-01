/*
 * user/files/files_cli.c — CLI & environment parser for /bin/files (GUI-6F)
 */
#include "files_cli.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void files_cli_defaults(files_cli_config_t *cfg)
{
    if (!cfg) {
        return;
    }
    memset(cfg, 0, sizeof(*cfg));
    (void)snprintf(cfg->socket_path, sizeof(cfg->socket_path), "%s",
                   app_cli_default_socket());
    cfg->title       = NULL;
    cfg->probe_path[0] = '\0';
    cfg->start_dir   = NULL;
    cfg->seed        = GFX_SEED_SAGE;
    cfg->dark_mode   = 1;
    cfg->scale_pct   = FILES_DEFAULT_SCALE_PCT;
    cfg->width       = FILES_DEFAULT_WIDTH;
    cfg->height      = FILES_DEFAULT_HEIGHT;
    cfg->instance    = 0u;

    const char *env_sock = getenv("WM_SOCKET");
    if (env_sock && env_sock[0] != '\0') {
        char path[APP_CLI_PATH_MAX];
        if (app_cli_normalize_socket(env_sock, path, sizeof(path)) == 0) {
            (void)snprintf(cfg->socket_path, sizeof(cfg->socket_path), "%s", path);
        }
    }
    const char *env_seed = getenv("OS01_THEME_SEED");
    uint32_t seed = 0u;
    if (env_seed && app_cli_parse_seed(env_seed, &seed)) {
        cfg->seed = (gfx_seed_t)seed;
    }
    const char *env_dark = getenv("OS01_THEME_DARK");
    bool dark = false;
    if (env_dark && app_cli_parse_bool(env_dark, &dark)) {
        cfg->dark_mode = dark ? 1 : 0;
    }
    const char *env_scale = getenv("OS01_SCALE");
    uint32_t scale = 0u;
    if (env_scale && app_cli_parse_u32(env_scale, 100u, 300u, &scale)) {
        cfg->scale_pct = scale;
    }
}

int files_cli_parse(int argc, char **argv, files_cli_config_t *cfg)
{
    if (!cfg) {
        return -1;
    }
    files_cli_defaults(cfg);

    static const app_cli_rules_t rules = {
        .allow_size = true,
        .allow_scale = true,
        .dark_optional_value = true,
        .width_min = FILES_MIN_WIDTH,
        .width_max = FILES_MAX_WIDTH,
        .height_min = FILES_MIN_HEIGHT,
        .height_max = FILES_MAX_HEIGHT,
        .scale_min = 100u,
        .scale_max = 300u,
    };

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (!arg) {
            continue;
        }
        app_cli_option_t opt;
        int common = app_cli_parse_common_option(argc, argv, &i, &rules, &opt, NULL, 0);
        if (common < 0) {
            return -1;
        }
        if (common > 0) {
            switch (opt.kind) {
            case APP_CLI_OPT_SOCKET:
                (void)snprintf(cfg->socket_path, sizeof(cfg->socket_path), "%s", opt.value);
                break;
            case APP_CLI_OPT_PROBE:
                (void)snprintf(cfg->probe_path, sizeof(cfg->probe_path), "%s", opt.value);
                break;
            case APP_CLI_OPT_WIDTH:
                cfg->width = opt.u32;
                break;
            case APP_CLI_OPT_HEIGHT:
                cfg->height = opt.u32;
                break;
            case APP_CLI_OPT_SCALE:
                cfg->scale_pct = opt.u32;
                break;
            case APP_CLI_OPT_SEED:
                cfg->seed = (gfx_seed_t)opt.u32;
                break;
            case APP_CLI_OPT_DARK:
                cfg->dark_mode = opt.flag ? 1 : 0;
                break;
            case APP_CLI_OPT_LIGHT:
                cfg->dark_mode = 0;
                break;
            default:
                break;
            }
            continue;
        }
        if (strcmp(arg, "--title") == 0) {
            if (i + 1 >= argc || argv[i + 1][0] == '\0') {
                return -1;
            }
            cfg->title = argv[++i];
        } else if (strcmp(arg, "--instance") == 0) {
            if (i + 1 >= argc ||
                !app_cli_parse_u32(argv[++i], 0u, 9999u, &cfg->instance)) {
                return -1;
            }
        } else if (arg[0] == '-') {
            return -1;
        } else if (!cfg->start_dir) {
            cfg->start_dir = arg;
        } else {
            return -1;
        }
    }
    return 0;
}

void files_cli_format_title(const files_cli_config_t *cfg, char *out, uint32_t cap)
{
    if (!out || cap == 0u) {
        return;
    }
    if (cfg && cfg->title && cfg->title[0] != '\0') {
        snprintf(out, cap, "%s", cfg->title);
    } else if (cfg && cfg->instance > 0u) {
        snprintf(out, cap, "文件 #%u", (unsigned)cfg->instance);
    } else {
        snprintf(out, cap, "文件");
    }
}
