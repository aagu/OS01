#ifndef OS01_PACKAGES_CLI_H
#define OS01_PACKAGES_CLI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PKG_DEFAULT_WIDTH    760u
#define PKG_DEFAULT_HEIGHT   520u
#define PKG_MIN_WIDTH        320u
#define PKG_MIN_HEIGHT       240u
#define PKG_DEFAULT_OSPKG    "/bin/ospkg"
#define PKG_PATH_MAX         256u

typedef struct {
    char socket_path[PKG_PATH_MAX];
    char probe_path[PKG_PATH_MAX];
    char ospkg_bin[PKG_PATH_MAX];
    char root_dir[PKG_PATH_MAX];
    uint32_t width;
    uint32_t height;
    uint32_t scale_pct;
    uint32_t theme_seed;
    bool theme_seed_set;
    bool dark_mode;
    bool dark_mode_set;
    bool has_root_dir;
    bool show_help;
} pkg_cli_config_t;

void pkg_cli_defaults(pkg_cli_config_t *cfg);
int pkg_cli_parse(int argc, char **argv, pkg_cli_config_t *cfg,
                  char *err_buf, size_t err_cap);
void pkg_cli_format_title(const pkg_cli_config_t *cfg, char *buf, size_t cap);

#endif
