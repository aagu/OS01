/* libui/include/ui/theme.h — Material Design 3 Design Token SSOT (GUI-7A).
 *
 * Single source of truth for OS01's Material Design 3 + Fluent 8dp window
 * corner radius visual system. Zero external graphics/IPC dependencies
 * (pure C11, integer-only, straight-alpha 0xAARRGGBB).
 *
 * Consumed by:
 *   - libui_theme.a clients (wm_shell, terminal, and future libui.so)
 *   - wm_shell resolves ui_ssd_style_t and pushes it to user/wm via
 *     WM_REQ_SHELL_SET_THEME so the compositor remains theme-agnostic.
 */
#ifndef _LIBUI_UI_THEME_H
#define _LIBUI_UI_THEME_H

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ── Palette Seed & Color Scheme (8 pre-generated palettes) ──────── */

typedef enum ui_seed {
    UI_SEED_SAGE   = 0,
    UI_SEED_SLATE  = 1,
    UI_SEED_ORCHID = 2,
    UI_SEED_CLAY   = 3,
    UI_SEED_COUNT  = 4
} ui_seed_t;

typedef struct ui_color_scheme {
    uint32_t primary;
    uint32_t on_primary;
    uint32_t primary_container;
    uint32_t on_primary_container;
    uint32_t secondary;
    uint32_t on_secondary;
    uint32_t secondary_container;
    uint32_t on_secondary_container;
    uint32_t surface;
    uint32_t surface_container_low;
    uint32_t surface_container;
    uint32_t surface_container_high;
    uint32_t surface_container_highest;
    uint32_t on_surface;
    uint32_t on_surface_variant;
    uint32_t outline;
    uint32_t outline_variant;
    uint32_t error;
    uint32_t on_error;
} ui_color_scheme_t;

/* ── Corner Radii Ladder (integer dp) ────────────────────────────── */

#define UI_RADIUS_NONE    0
#define UI_RADIUS_XS      4
#define UI_RADIUS_WINDOW  8     /* Fluent 8dp outer window corner radius */
#define UI_RADIUS_MD      12
#define UI_RADIUS_LG      16
#define UI_RADIUS_XL      28
#define UI_RADIUS_FULL    9999

/* ── 4dp Spacing Grid (integer dp) ───────────────────────────────── */

#define UI_SPACE_1        4
#define UI_SPACE_2        8
#define UI_SPACE_3        12
#define UI_SPACE_4        16
#define UI_SPACE_5        20
#define UI_SPACE_6        24
#define UI_SPACE_8        32
#define UI_SPACE_10       40
#define UI_SPACE_12       48

/* ── Typography Ladder (integer sp) ──────────────────────────────── */

#define UI_TEXT_DISPLAY   42
#define UI_TEXT_HEADLINE  20
#define UI_TEXT_TITLE     15
#define UI_TEXT_BODY      13
#define UI_TEXT_LABEL     11

/* ── State Layer Alpha (0..255, Straight Alpha) ──────────────────── */

#define UI_STATE_ALPHA_HOVER              20u  /* ~8% */
#define UI_STATE_ALPHA_FOCUS              26u  /* ~10% */
#define UI_STATE_ALPHA_PRESSED            31u  /* ~12% */
#define UI_STATE_ALPHA_DISABLED_CONTENT   97u  /* ~38% */
#define UI_STATE_ALPHA_DISABLED_CONTAINER 31u  /* ~12% */

/* ── Window Chrome Geometry (integer dp) ─────────────────────────── */

#define UI_CHROME_TITLEBAR_H        42
#define UI_CHROME_WIN_BTN_SIZE      28
#define UI_CHROME_WIN_BTN_COMPACT   30
#define UI_CHROME_POPOVER_GAP       8

#define UI_FOCUS_RING_DP_DEFAULT    0u
#define UI_FOCUS_RING_DP_MAX        2u

/* ── Resolved Server-Side Decoration (SSD) Visual Parameters ─────── */

typedef struct ui_ssd_style {
    uint32_t bg_surface;
    uint32_t frame_bg;
    uint32_t titlebar_active_bg;
    uint32_t titlebar_inactive_bg;
    uint32_t titlebar_active_fg;
    uint32_t titlebar_inactive_fg;
    uint32_t border_color;
    uint32_t resize_grip_color;
    uint32_t focus_ring_color;
    uint32_t btn_bg;
    uint32_t btn_fg;
    uint32_t btn_hover_bg;
    uint32_t btn_hover_fg;
    uint32_t btn_active_bg;
    uint32_t btn_active_fg;
    uint32_t btn_close_hover_bg;
    uint32_t btn_close_hover_fg;
    uint32_t corner_radius_dp;
    uint32_t titlebar_h_dp;
    uint32_t btn_size_dp;
    uint32_t btn_size_compact_dp;
    uint32_t focus_ring_dp;
    uint32_t pressed_alpha;
    uint32_t dark_shadow;
} ui_ssd_style_t;

/* ── Palette & Theme Query API ───────────────────────────────────── */

/* Returns the immutable MD3 color scheme for (seed, dark).
 * Out-of-range seeds fall back to UI_SEED_SAGE. */
const ui_color_scheme_t *ui_theme_palette_get(ui_seed_t seed, int dark);

/* Resolves complete SSD visual parameters for WM_REQ_SHELL_SET_THEME.
 * Clamps focus_ring_dp to [0, UI_FOCUS_RING_DP_MAX]. */
void ui_theme_resolve_ssd_style(ui_seed_t seed, int dark,
                                uint32_t focus_ring_dp,
                                ui_ssd_style_t *out);

/* Case-insensitive parse of "sage"/"slate"/"orchid"/"clay". */
bool ui_theme_parse_seed(const char *name, ui_seed_t *out);

/* Canonical lowercase name for seed (falls back to "sage"). */
const char *ui_theme_seed_name(ui_seed_t seed);

/* ── Pure-Integer HiDPI Conversion ───────────────────────────────── */

static inline uint32_t ui_clamp_scale_pct(uint32_t scale_pct)
{
    if (scale_pct == 0u) return 100u;
    if (scale_pct < 100u) return 100u;
    if (scale_pct > 300u) return 300u;
    return scale_pct;
}

static inline int32_t ui_dp_to_px(int32_t dp, uint32_t scale_pct)
{
    uint32_t s = ui_clamp_scale_pct(scale_pct);
    int64_t num = (int64_t)dp * (int64_t)s;
    int64_t px = (num >= 0) ? ((num + 50) / 100) : ((num - 50) / 100);
    if (px > INT32_MAX) return INT32_MAX;
    if (px < INT32_MIN) return INT32_MIN;
    return (int32_t)px;
}

static inline int32_t ui_hairline_px(uint32_t scale_pct)
{
    return (ui_clamp_scale_pct(scale_pct) >= 200u) ? 2 : 1;
}

#ifdef __cplusplus
}
#endif

#endif /* _LIBUI_UI_THEME_H */
