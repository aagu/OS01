#ifndef MONITOR_WM_THEME_H
#define MONITOR_WM_THEME_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <gfx_tokens.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    MONITOR_WM_TAB_OVERVIEW = 0,
    MONITOR_WM_TAB_CPU      = 1,
    MONITOR_WM_TAB_PROCS    = 2,
    MONITOR_WM_TAB_COUNT    = 3
} monitor_wm_tab_t;

typedef enum {
    MONITOR_WM_SEV_OK   = 0,
    MONITOR_WM_SEV_WARN = 1,
    MONITOR_WM_SEV_CRIT = 2
} monitor_wm_severity_t;

/* Pure C11, zero-float Material Design 3 theme tokens for windowed Monitor.
 * Colors are 0xAARRGGBB matching libgfx/libgui straight-alpha format. */
typedef struct {
    gfx_seed_t seed;
    int        dark;
    uint32_t   surface;
    uint32_t   card_bg;
    uint32_t   card_border;
    uint32_t   text_primary;
    uint32_t   text_secondary;
    uint32_t   accent;
    uint32_t   on_accent;
    uint32_t   tab_active_bg;
    uint32_t   tab_active_fg;
    uint32_t   bar_track;
    uint32_t   bar_ok;
    uint32_t   bar_warn;
    uint32_t   bar_crit;
} monitor_wm_theme_t;

bool        monitor_wm_theme_parse_seed(const char *name, gfx_seed_t *out);
const char *monitor_wm_theme_seed_name(gfx_seed_t seed);
void        monitor_wm_theme_resolve(gfx_seed_t seed, int dark, monitor_wm_theme_t *out);

bool        monitor_wm_tab_parse(const char *name, monitor_wm_tab_t *out);
const char *monitor_wm_tab_name(monitor_wm_tab_t tab);

void monitor_wm_format_title(const char *explicit_title, uint32_t instance,
                             char *out, size_t cap);

void monitor_wm_fmt_tab_bar(monitor_wm_tab_t active, bool dark,
                            char *out, size_t cap);

/* Pure-integer progress bar renderer: formats ASCII bar "[####----]  50%". */
uint32_t monitor_wm_bar_fill_cells(uint32_t permille, uint32_t width_cells);
void     monitor_wm_fmt_meter(const char *label, uint32_t pct,
                              uint32_t bar_cells, char *out, size_t cap);

/* Pure-integer severity classification for CPU% (0..100) and thermal (milli-C). */
monitor_wm_severity_t monitor_wm_cpu_severity(uint32_t pct);
monitor_wm_severity_t monitor_wm_thermal_severity_mc(int32_t temp_mc);

#ifdef __cplusplus
}
#endif

#endif /* MONITOR_WM_THEME_H */
