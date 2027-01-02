#ifndef _TERMINAL_WM_H
#define _TERMINAL_WM_H

#include <stdint.h>
#include "terminal_types.h"
#include "terminal_wm_theme.h"
#include "terminal_fonts.h"

typedef struct {
    const char *socket_path; /* NULL -> WM_SOCKET env or "/tmp/wm.sock" */
    const char *title;       /* NULL -> "Terminal" */
    const char *exec_cmd;    /* NULL -> interactive ash/sh; shell command via /bin/sh -c */
    char *const *exec_argv;  /* optional direct-exec argv [program, args..., NULL] */
    const char *probe_path;  /* NULL -> disabled */
    uint32_t    width;       /* 0 -> default 640 */
    uint32_t    height;      /* 0 -> default 400 */
    ui_seed_t   seed;                /* M3 palette seed (default UI_SEED_SAGE) */
    int         dark;                /* 0 = light, 1 = dark, -1 = default dark */
    uint32_t    instance;            /* 0 = unnamed, >=1 = "Terminal #<N>" when title==NULL */
    bool        theme_pinned_by_cli; /* true when --seed/--dark/--light explicitly passed */
} terminal_wm_config_t;

/* Run terminal in windowed libwm mode. Returns process exit code. */
int terminal_wm_run(const terminal_wm_config_t *cfg, const term_font_t *font);

/* Auxiliary SIGWINCH + TIOCGWINSZ probe helper for QEMU E2E (--winch-probe). */
int terminal_winch_probe_run(const char *out_path, int secs);

#endif /* _TERMINAL_WM_H */
