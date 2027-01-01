/*
 * user/common/app_cli.h — Shared CLI & environment helpers for libui desktop apps
 *
 * Used by /bin/files, /bin/settings, /bin/packages and /bin/wm_shell so the
 * common options (--socket/--probe/--width/--height/--scale/--seed/--dark/
 * --light), environment parsing and WM socket normalization have one source.
 * Pure C11, zero floating-point, bounded paths.
 */
#ifndef OS01_APP_CLI_H
#define OS01_APP_CLI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define APP_CLI_PATH_MAX 256u

typedef enum app_cli_opt_kind {
    APP_CLI_OPT_NONE = 0,
    APP_CLI_OPT_SOCKET,
    APP_CLI_OPT_PROBE,
    APP_CLI_OPT_WIDTH,
    APP_CLI_OPT_HEIGHT,
    APP_CLI_OPT_SCALE,
    APP_CLI_OPT_SEED,
    APP_CLI_OPT_DARK,
    APP_CLI_OPT_LIGHT,
} app_cli_opt_kind_t;

typedef bool (*app_cli_scale_valid_fn)(uint32_t scale_pct);

typedef struct app_cli_rules {
    bool allow_size;
    bool allow_scale;
    bool dark_optional_value;
    uint32_t width_min;
    uint32_t width_max;
    uint32_t height_min;
    uint32_t height_max;
    uint32_t scale_min;
    uint32_t scale_max;
    app_cli_scale_valid_fn scale_valid; /* optional; overrides scale_min/max */
} app_cli_rules_t;

typedef struct app_cli_option {
    app_cli_opt_kind_t kind;
    char value[APP_CLI_PATH_MAX]; /* normalized socket or bounded path */
    uint32_t u32;                 /* width/height/scale/seed */
    bool flag;                    /* dark/light */
} app_cli_option_t;

/* Canonical default WM socket path (WM_DEFAULT_SOCKET_PATH). */
const char *app_cli_default_socket(void);

/* Copy a non-empty bounded string; returns 0 on success, -1 on invalid input. */
int app_cli_copy_path(char *dst, size_t cap, const char *src);

/* Normalize a WM endpoint: strips unix://, rejects tcp:// and empty values. */
int app_cli_normalize_socket(const char *raw, char *out, size_t out_size);

/* Resolve endpoint: explicit value > env WM_SOCKET > default socket. */
int app_cli_resolve_socket(const char *explicit_value, const char *env_value,
                           char *out, size_t out_size);

/* Strict unsigned decimal parse in [lo, hi]. Rejects sign/whitespace/trailing. */
bool app_cli_parse_u32(const char *s, uint32_t lo, uint32_t hi, uint32_t *out);

/* Theme seed names (case-insensitive sage/slate/orchid/clay) or numeric 0..3. */
bool app_cli_parse_seed(const char *s, uint32_t *out_seed);
const char *app_cli_seed_name(uint32_t seed);

/* Boolean env value: 0/1 or true/false. */
bool app_cli_parse_bool(const char *s, bool *out);

/* Parse one common option from argv[*i] when it matches. Advances *i past the
 * option and its value. Returns 1 if consumed, 0 if not a common option, or
 * -1 on invalid/missing value (err_buf optional). */
int app_cli_parse_common_option(int argc, char **argv, int *i,
                                const app_cli_rules_t *rules,
                                app_cli_option_t *out,
                                char *err_buf, size_t err_cap);

#ifdef __cplusplus
}
#endif

#endif /* OS01_APP_CLI_H */
