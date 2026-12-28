#include "pkg_cli.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PKG_DEFAULT_SOCKET "/tmp/wm.sock"

static void copy_str(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0u) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1u;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static bool parse_u32(const char *s, uint32_t *out) {
    if (!s || !*s || s[0] == '-' || isspace((unsigned char)s[0])) return false;
    errno = 0;
    char *end = NULL;
    unsigned long v = strtoul(s, &end, 0);
    if (errno != 0 || !end || *end != '\0' || v > 0xFFFFFFFFUL) return false;
    *out = (uint32_t)v;
    return true;
}

static bool parse_bool01(const char *s, bool *out) {
    if (!s || !*s) return false;
    if (strcmp(s, "1") == 0 || strcmp(s, "true") == 0) {
        *out = true;
        return true;
    }
    if (strcmp(s, "0") == 0 || strcmp(s, "false") == 0) {
        *out = false;
        return true;
    }
    return false;
}

void pkg_cli_defaults(pkg_cli_config_t *cfg) {
    if (!cfg) return;
    memset(cfg, 0, sizeof(*cfg));
    copy_str(cfg->socket_path, sizeof(cfg->socket_path), PKG_DEFAULT_SOCKET);
    copy_str(cfg->ospkg_bin, sizeof(cfg->ospkg_bin), PKG_DEFAULT_OSPKG);
    cfg->width = PKG_DEFAULT_WIDTH;
    cfg->height = PKG_DEFAULT_HEIGHT;
    cfg->scale_pct = 100u;

    const char *env_sock = getenv("WM_SOCKET");
    if (env_sock && env_sock[0]) {
        copy_str(cfg->socket_path, sizeof(cfg->socket_path), env_sock);
    }
    const char *env_scale = getenv("OS01_SCALE");
    if (env_scale && env_scale[0]) {
        uint32_t sc = 100u;
        if (parse_u32(env_scale, &sc) && sc >= 50u && sc <= 400u) {
            cfg->scale_pct = sc;
        }
    }
    const char *env_seed = getenv("OS01_THEME_SEED");
    if (env_seed && env_seed[0]) {
        uint32_t sd = 0u;
        if (parse_u32(env_seed, &sd)) {
            cfg->theme_seed = sd;
            cfg->theme_seed_set = true;
        }
    }
    const char *env_dark = getenv("OS01_THEME_DARK");
    if (env_dark && env_dark[0]) {
        bool dm = false;
        if (parse_bool01(env_dark, &dm)) {
            cfg->dark_mode = dm;
            cfg->dark_mode_set = true;
        }
    }
}

int pkg_cli_parse(int argc, char **argv, pkg_cli_config_t *cfg,
                  char *err_buf, size_t err_cap) {
    if (!cfg) return -1;
    pkg_cli_defaults(cfg);

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            cfg->show_help = true;
            return 0;
        }
        if (strcmp(a, "--socket") == 0) {
            if (i + 1 >= argc) {
                if (err_buf && err_cap) snprintf(err_buf, err_cap, "missing value for --socket");
                return -1;
            }
            copy_str(cfg->socket_path, sizeof(cfg->socket_path), argv[++i]);
        } else if (strcmp(a, "--probe") == 0) {
            if (i + 1 >= argc) {
                if (err_buf && err_cap) snprintf(err_buf, err_cap, "missing value for --probe");
                return -1;
            }
            copy_str(cfg->probe_path, sizeof(cfg->probe_path), argv[++i]);
        } else if (strcmp(a, "--ospkg-bin") == 0) {
            if (i + 1 >= argc) {
                if (err_buf && err_cap) snprintf(err_buf, err_cap, "missing value for --ospkg-bin");
                return -1;
            }
            copy_str(cfg->ospkg_bin, sizeof(cfg->ospkg_bin), argv[++i]);
        } else if (strcmp(a, "--root") == 0) {
            if (i + 1 >= argc) {
                if (err_buf && err_cap) snprintf(err_buf, err_cap, "missing value for --root");
                return -1;
            }
            copy_str(cfg->root_dir, sizeof(cfg->root_dir), argv[++i]);
            cfg->has_root_dir = (cfg->root_dir[0] != '\0');
        } else if (strcmp(a, "--width") == 0) {
            uint32_t v = 0u;
            if (i + 1 >= argc || !parse_u32(argv[++i], &v) || v < PKG_MIN_WIDTH || v > 4096u) {
                if (err_buf && err_cap) snprintf(err_buf, err_cap, "invalid --width");
                return -1;
            }
            cfg->width = v;
        } else if (strcmp(a, "--height") == 0) {
            uint32_t v = 0u;
            if (i + 1 >= argc || !parse_u32(argv[++i], &v) || v < PKG_MIN_HEIGHT || v > 4096u) {
                if (err_buf && err_cap) snprintf(err_buf, err_cap, "invalid --height");
                return -1;
            }
            cfg->height = v;
        } else if (strcmp(a, "--scale") == 0) {
            uint32_t v = 0u;
            if (i + 1 >= argc || !parse_u32(argv[++i], &v) || v < 50u || v > 400u) {
                if (err_buf && err_cap) snprintf(err_buf, err_cap, "invalid --scale");
                return -1;
            }
            cfg->scale_pct = v;
        } else if (strcmp(a, "--seed") == 0) {
            uint32_t v = 0u;
            if (i + 1 >= argc || !parse_u32(argv[++i], &v)) {
                if (err_buf && err_cap) snprintf(err_buf, err_cap, "invalid --seed");
                return -1;
            }
            cfg->theme_seed = v;
            cfg->theme_seed_set = true;
        } else if (strcmp(a, "--dark") == 0) {
            cfg->dark_mode = true;
            cfg->dark_mode_set = true;
        } else if (strcmp(a, "--light") == 0) {
            cfg->dark_mode = false;
            cfg->dark_mode_set = true;
        } else {
            if (err_buf && err_cap) snprintf(err_buf, err_cap, "unknown option: %s", a);
            return -1;
        }
    }

    return 0;
}

void pkg_cli_format_title(const pkg_cli_config_t *cfg, char *buf, size_t cap) {
    if (!buf || cap == 0u) return;
    if (cfg && cfg->has_root_dir && cfg->root_dir[0]) {
        snprintf(buf, cap, "Packages - %s", cfg->root_dir);
    } else {
        snprintf(buf, cap, "Packages");
    }
}
