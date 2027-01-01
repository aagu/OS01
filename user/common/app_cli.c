/*
 * user/common/app_cli.c — Shared CLI & environment helpers for libui desktop apps
 */
#include "app_cli.h"

#include <stdio.h>
#include <string.h>
#include <wm/wm_proto.h>

const char *app_cli_default_socket(void)
{
    return WM_DEFAULT_SOCKET_PATH;
}

int app_cli_copy_path(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0u || !src)
        return -1;
    size_t len = strlen(src);
    if (len == 0u || len >= cap)
        return -1;
    memcpy(dst, src, len + 1u);
    return 0;
}

int app_cli_normalize_socket(const char *raw, char *out, size_t out_size)
{
    if (!raw || !out || out_size == 0u)
        return -1;
    if (strncmp(raw, "tcp://", 6) == 0)
        return -1;
    if (strncmp(raw, "unix://", 7) == 0)
        raw += 7;
    return app_cli_copy_path(out, out_size, raw);
}

int app_cli_resolve_socket(const char *explicit_value, const char *env_value,
                           char *out, size_t out_size)
{
    if (!out || out_size == 0u)
        return -1;
    const char *raw = NULL;
    if (explicit_value && explicit_value[0] != '\0')
        raw = explicit_value;
    else if (env_value && env_value[0] != '\0')
        raw = env_value;
    else
        raw = app_cli_default_socket();
    return app_cli_normalize_socket(raw, out, out_size);
}

bool app_cli_parse_u32(const char *s, uint32_t lo, uint32_t hi, uint32_t *out)
{
    if (!s || s[0] == '\0' || !out || lo > hi)
        return false;
    uint64_t v = 0u;
    for (const char *p = s; *p != '\0'; p++) {
        if (*p < '0' || *p > '9')
            return false;
        v = v * 10u + (uint64_t)(*p - '0');
        if (v > UINT32_MAX)
            return false;
    }
    if (v < lo || v > hi)
        return false;
    *out = (uint32_t)v;
    return true;
}

static bool name_eq_ci(const char *a, const char *b)
{
    if (!a || !b)
        return false;
    while (*a != '\0' && *b != '\0') {
        char ca = *a++;
        char cb = *b++;
        if (ca >= 'A' && ca <= 'Z')
            ca = (char)(ca + ('a' - 'A'));
        if (cb >= 'A' && cb <= 'Z')
            cb = (char)(cb + ('a' - 'A'));
        if (ca != cb)
            return false;
    }
    return *a == '\0' && *b == '\0';
}

bool app_cli_parse_seed(const char *s, uint32_t *out_seed)
{
    if (!s || !out_seed)
        return false;
    if (name_eq_ci(s, "sage") || strcmp(s, "0") == 0) {
        *out_seed = 0u;
        return true;
    }
    if (name_eq_ci(s, "slate") || strcmp(s, "1") == 0) {
        *out_seed = 1u;
        return true;
    }
    if (name_eq_ci(s, "orchid") || strcmp(s, "2") == 0) {
        *out_seed = 2u;
        return true;
    }
    if (name_eq_ci(s, "clay") || strcmp(s, "3") == 0) {
        *out_seed = 3u;
        return true;
    }
    return false;
}

const char *app_cli_seed_name(uint32_t seed)
{
    switch (seed) {
    case 1u: return "slate";
    case 2u: return "orchid";
    case 3u: return "clay";
    default: return "sage";
    }
}

bool app_cli_parse_bool(const char *s, bool *out)
{
    if (!s || s[0] == '\0' || !out)
        return false;
    if (strcmp(s, "1") == 0 || name_eq_ci(s, "true")) {
        *out = true;
        return true;
    }
    if (strcmp(s, "0") == 0 || name_eq_ci(s, "false")) {
        *out = false;
        return true;
    }
    return false;
}

static void set_opt_error(char *err_buf, size_t err_cap, const char *msg,
                          const char *arg)
{
    if (!err_buf || err_cap == 0u)
        return;
    if (arg)
        snprintf(err_buf, err_cap, "%s %s", msg, arg);
    else
        snprintf(err_buf, err_cap, "%s", msg);
}

static int take_value(int argc, char **argv, int *i, const char *arg,
                      char *err_buf, size_t err_cap, const char **out)
{
    if (*i + 1 >= argc) {
        set_opt_error(err_buf, err_cap, "missing value for", arg);
        return -1;
    }
    *out = argv[++(*i)];
    return 0;
}

int app_cli_parse_common_option(int argc, char **argv, int *i,
                                const app_cli_rules_t *rules,
                                app_cli_option_t *out,
                                char *err_buf, size_t err_cap)
{
    if (!argv || !i || !rules || !out || *i < 0 || *i >= argc)
        return 0;
    const char *arg = argv[*i];
    if (!arg)
        return 0;
    memset(out, 0, sizeof(*out));
    out->kind = APP_CLI_OPT_NONE;

    if (strcmp(arg, "--socket") == 0) {
        const char *v = NULL;
        if (take_value(argc, argv, i, arg, err_buf, err_cap, &v) != 0)
            return -1;
        if (app_cli_normalize_socket(v, out->value, sizeof(out->value)) != 0) {
            set_opt_error(err_buf, err_cap, "invalid value for", arg);
            return -1;
        }
        out->kind = APP_CLI_OPT_SOCKET;
        return 1;
    }
    if (strcmp(arg, "--probe") == 0) {
        const char *v = NULL;
        if (take_value(argc, argv, i, arg, err_buf, err_cap, &v) != 0)
            return -1;
        if (app_cli_copy_path(out->value, sizeof(out->value), v) != 0) {
            set_opt_error(err_buf, err_cap, "invalid value for", arg);
            return -1;
        }
        out->kind = APP_CLI_OPT_PROBE;
        return 1;
    }
    if (rules->allow_size && strcmp(arg, "--width") == 0) {
        const char *v = NULL;
        if (take_value(argc, argv, i, arg, err_buf, err_cap, &v) != 0)
            return -1;
        if (!app_cli_parse_u32(v, rules->width_min, rules->width_max, &out->u32)) {
            set_opt_error(err_buf, err_cap, "invalid value for", arg);
            return -1;
        }
        out->kind = APP_CLI_OPT_WIDTH;
        return 1;
    }
    if (rules->allow_size && strcmp(arg, "--height") == 0) {
        const char *v = NULL;
        if (take_value(argc, argv, i, arg, err_buf, err_cap, &v) != 0)
            return -1;
        if (!app_cli_parse_u32(v, rules->height_min, rules->height_max, &out->u32)) {
            set_opt_error(err_buf, err_cap, "invalid value for", arg);
            return -1;
        }
        out->kind = APP_CLI_OPT_HEIGHT;
        return 1;
    }
    if (rules->allow_scale && strcmp(arg, "--scale") == 0) {
        const char *v = NULL;
        if (take_value(argc, argv, i, arg, err_buf, err_cap, &v) != 0)
            return -1;
        uint32_t sc = 0u;
        bool ok = false;
        if (rules->scale_valid) {
            ok = app_cli_parse_u32(v, 0u, UINT32_MAX, &sc) && rules->scale_valid(sc);
        } else {
            ok = app_cli_parse_u32(v, rules->scale_min, rules->scale_max, &sc);
        }
        if (!ok) {
            set_opt_error(err_buf, err_cap, "invalid value for", arg);
            return -1;
        }
        out->u32 = sc;
        out->kind = APP_CLI_OPT_SCALE;
        return 1;
    }
    if (strcmp(arg, "--seed") == 0) {
        const char *v = NULL;
        if (take_value(argc, argv, i, arg, err_buf, err_cap, &v) != 0)
            return -1;
        if (!app_cli_parse_seed(v, &out->u32)) {
            set_opt_error(err_buf, err_cap, "invalid value for", arg);
            return -1;
        }
        out->kind = APP_CLI_OPT_SEED;
        return 1;
    }
    if (strcmp(arg, "--dark") == 0) {
        out->flag = true;
        if (rules->dark_optional_value && *i + 1 < argc && argv[*i + 1] &&
            (strcmp(argv[*i + 1], "0") == 0 || strcmp(argv[*i + 1], "1") == 0)) {
            out->flag = strcmp(argv[++(*i)], "0") != 0;
        }
        out->kind = APP_CLI_OPT_DARK;
        return 1;
    }
    if (strcmp(arg, "--light") == 0) {
        out->flag = false;
        out->kind = APP_CLI_OPT_LIGHT;
        return 1;
    }
    return 0;
}
