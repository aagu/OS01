/*
 * user/packages/pkg_cli.c — CLI argument parser for /bin/packages
 */
#include "pkg_cli.h"
#include "app_cli.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void pkg_set_error(char *err_buf, size_t err_cap, const char *msg,
                          const char *arg)
{
    if (!err_buf || err_cap == 0u)
        return;
    if (arg)
        snprintf(err_buf, err_cap, "%s %s", msg, arg);
    else
        snprintf(err_buf, err_cap, "%s", msg);
}

void pkg_cli_defaults(pkg_cli_config_t *cfg)
{
    if (!cfg) return;
    memset(cfg, 0, sizeof(*cfg));
    (void)app_cli_copy_path(cfg->socket_path, sizeof(cfg->socket_path),
                            app_cli_default_socket());
    (void)app_cli_copy_path(cfg->ospkg_bin, sizeof(cfg->ospkg_bin), PKG_DEFAULT_OSPKG);
    cfg->width = PKG_DEFAULT_WIDTH;
    cfg->height = PKG_DEFAULT_HEIGHT;
    cfg->scale_pct = 100u;

    const char *env_sock = getenv("WM_SOCKET");
    if (env_sock && env_sock[0]) {
        char path[APP_CLI_PATH_MAX];
        if (app_cli_normalize_socket(env_sock, path, sizeof(path)) == 0) {
            (void)app_cli_copy_path(cfg->socket_path, sizeof(cfg->socket_path), path);
        }
    }
    const char *env_scale = getenv("OS01_SCALE");
    uint32_t sc = 0u;
    if (env_scale && app_cli_parse_u32(env_scale, 50u, 400u, &sc)) {
        cfg->scale_pct = sc;
    }
    const char *env_seed = getenv("OS01_THEME_SEED");
    uint32_t sd = 0u;
    if (env_seed && app_cli_parse_seed(env_seed, &sd)) {
        cfg->theme_seed = sd;
        cfg->theme_seed_set = true;
    }
    const char *env_dark = getenv("OS01_THEME_DARK");
    bool dm = false;
    if (env_dark && app_cli_parse_bool(env_dark, &dm)) {
        cfg->dark_mode = dm;
        cfg->dark_mode_set = true;
    }
}

int pkg_cli_parse(int argc, char **argv, pkg_cli_config_t *cfg,
                  char *err_buf, size_t err_cap)
{
    if (!cfg) return -1;
    pkg_cli_defaults(cfg);

    static const app_cli_rules_t rules = {
        .allow_size = true,
        .allow_scale = true,
        .dark_optional_value = false,
        .width_min = PKG_MIN_WIDTH,
        .width_max = 4096u,
        .height_min = PKG_MIN_HEIGHT,
        .height_max = 4096u,
        .scale_min = 50u,
        .scale_max = 400u,
    };

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            cfg->show_help = true;
            return 0;
        }
        app_cli_option_t opt;
        int common = app_cli_parse_common_option(argc, argv, &i, &rules, &opt,
                                                 err_buf, err_cap);
        if (common < 0) return -1;
        if (common > 0) {
            switch (opt.kind) {
            case APP_CLI_OPT_SOCKET:
                (void)app_cli_copy_path(cfg->socket_path, sizeof(cfg->socket_path),
                                        opt.value);
                break;
            case APP_CLI_OPT_PROBE:
                (void)app_cli_copy_path(cfg->probe_path, sizeof(cfg->probe_path),
                                        opt.value);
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
                cfg->theme_seed = opt.u32;
                cfg->theme_seed_set = true;
                break;
            case APP_CLI_OPT_DARK:
                cfg->dark_mode = true;
                cfg->dark_mode_set = true;
                break;
            case APP_CLI_OPT_LIGHT:
                cfg->dark_mode = false;
                cfg->dark_mode_set = true;
                break;
            default:
                break;
            }
            continue;
        }
        if (strcmp(a, "--ospkg-bin") == 0) {
            if (i + 1 >= argc) {
                pkg_set_error(err_buf, err_cap, "missing value for", "--ospkg-bin");
                return -1;
            }
            (void)app_cli_copy_path(cfg->ospkg_bin, sizeof(cfg->ospkg_bin), argv[++i]);
        } else if (strcmp(a, "--root") == 0) {
            if (i + 1 >= argc) {
                pkg_set_error(err_buf, err_cap, "missing value for", "--root");
                return -1;
            }
            (void)app_cli_copy_path(cfg->root_dir, sizeof(cfg->root_dir), argv[++i]);
            cfg->has_root_dir = (cfg->root_dir[0] != '\0');
        } else {
            pkg_set_error(err_buf, err_cap, "unknown option", a);
            return -1;
        }
    }

    return 0;
}

void pkg_cli_format_title(const pkg_cli_config_t *cfg, char *buf, size_t cap)
{
    if (!buf || cap == 0u) return;
    if (cfg && cfg->has_root_dir && cfg->root_dir[0]) {
        snprintf(buf, cap, "Packages - %s", cfg->root_dir);
    } else {
        snprintf(buf, cap, "Packages");
    }
}
