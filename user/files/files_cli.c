/*
 * user/files/files_cli.c — CLI & environment parser for /bin/files (GUI-6F)
 */
#include "files_cli.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wm/wm_proto.h>

static bool parse_u32_range(const char *s, uint32_t lo, uint32_t hi, uint32_t *out)
{
    if (!s || s[0] == '\0' || !out) {
        return false;
    }
    char *end = NULL;
    unsigned long v = strtoul(s, &end, 10);
    if (!end || *end != '\0' || v < lo || v > hi) {
        return false;
    }
    *out = (uint32_t)v;
    return true;
}

bool files_cli_parse_seed(const char *name, gfx_seed_t *out)
{
    if (!name || !out) {
        return false;
    }
    if (strcmp(name, "sage") == 0) {
        *out = GFX_SEED_SAGE;
        return true;
    }
    if (strcmp(name, "slate") == 0) {
        *out = GFX_SEED_SLATE;
        return true;
    }
    if (strcmp(name, "orchid") == 0) {
        *out = GFX_SEED_ORCHID;
        return true;
    }
    if (strcmp(name, "clay") == 0) {
        *out = GFX_SEED_CLAY;
        return true;
    }
    return false;
}

const char *files_cli_seed_name(gfx_seed_t seed)
{
    switch (seed) {
    case GFX_SEED_SLATE:  return "slate";
    case GFX_SEED_ORCHID: return "orchid";
    case GFX_SEED_CLAY:   return "clay";
    case GFX_SEED_SAGE:
    default:              return "sage";
    }
}

void files_cli_defaults(files_cli_config_t *cfg)
{
    if (!cfg) {
        return;
    }
    memset(cfg, 0, sizeof(*cfg));
    cfg->socket_path = WM_DEFAULT_SOCKET_PATH;
    cfg->title       = NULL;
    cfg->probe_path  = NULL;
    cfg->start_dir   = NULL;
    cfg->seed        = GFX_SEED_SAGE;
    cfg->dark_mode   = 1;
    cfg->scale_pct   = FILES_DEFAULT_SCALE_PCT;
    cfg->width       = FILES_DEFAULT_WIDTH;
    cfg->height      = FILES_DEFAULT_HEIGHT;
    cfg->instance    = 0u;

    const char *env_sock = getenv("WM_SOCKET");
    if (env_sock && env_sock[0] != '\0') {
        cfg->socket_path = env_sock;
    }
    const char *env_seed = getenv("OS01_THEME_SEED");
    if (env_seed) {
        (void)files_cli_parse_seed(env_seed, &cfg->seed);
    }
    const char *env_dark = getenv("OS01_THEME_DARK");
    if (env_dark && env_dark[0] != '\0') {
        cfg->dark_mode = (strcmp(env_dark, "0") == 0) ? 0 : 1;
    }
    const char *env_scale = getenv("OS01_SCALE");
    if (env_scale) {
        uint32_t sc = 0u;
        if (parse_u32_range(env_scale, 100u, 300u, &sc)) {
            cfg->scale_pct = sc;
        }
    }
}

int files_cli_parse(int argc, char **argv, files_cli_config_t *cfg)
{
    if (!cfg) {
        return -1;
    }
    files_cli_defaults(cfg);

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (!arg) {
            continue;
        }
        if (strcmp(arg, "--seed") == 0) {
            if (i + 1 >= argc || !files_cli_parse_seed(argv[++i], &cfg->seed)) {
                return -1;
            }
        } else if (strcmp(arg, "--dark") == 0) {
            if (i + 1 < argc && (strcmp(argv[i + 1], "0") == 0 || strcmp(argv[i + 1], "1") == 0)) {
                cfg->dark_mode = (strcmp(argv[++i], "0") == 0) ? 0 : 1;
            } else {
                cfg->dark_mode = 1;
            }
        } else if (strcmp(arg, "--light") == 0) {
            cfg->dark_mode = 0;
        } else if (strcmp(arg, "--scale") == 0) {
            if (i + 1 >= argc || !parse_u32_range(argv[++i], 100u, 300u, &cfg->scale_pct)) {
                return -1;
            }
        } else if (strcmp(arg, "--socket") == 0) {
            if (i + 1 >= argc || argv[i + 1][0] == '\0') {
                return -1;
            }
            cfg->socket_path = argv[++i];
        } else if (strcmp(arg, "--width") == 0) {
            if (i + 1 >= argc || !parse_u32_range(argv[++i], FILES_MIN_WIDTH, FILES_MAX_WIDTH, &cfg->width)) {
                return -1;
            }
        } else if (strcmp(arg, "--height") == 0) {
            if (i + 1 >= argc || !parse_u32_range(argv[++i], FILES_MIN_HEIGHT, FILES_MAX_HEIGHT, &cfg->height)) {
                return -1;
            }
        } else if (strcmp(arg, "--title") == 0) {
            if (i + 1 >= argc || argv[i + 1][0] == '\0') {
                return -1;
            }
            cfg->title = argv[++i];
        } else if (strcmp(arg, "--instance") == 0) {
            if (i + 1 >= argc || !parse_u32_range(argv[++i], 0u, 9999u, &cfg->instance)) {
                return -1;
            }
        } else if (strcmp(arg, "--probe") == 0) {
            if (i + 1 >= argc || argv[i + 1][0] == '\0') {
                return -1;
            }
            cfg->probe_path = argv[++i];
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
