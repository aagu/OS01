/* libgfx/gfx_tokens.h — Legacy Material Design 3 token compatibility shim (GUI-6A).
 * NOTE (GUI-7A): The canonical MD3 Design Token SSOT has moved to <ui/theme.h>
 * (libui_theme.a) and shared by user/wm SSD rendering and the retained
 * GUI-6 client implementations.
 *
 * Single source of truth for OS01's Material Design 3 + Fluent 8dp window
 * corner radius visual system. Consumed by user/wm (SSD), libgfx, and
 * userland clients. Pure C11, zero floating-point, straight-alpha 0xAARRGGBB.
 */
#ifndef _LIBGFX_GFX_TOKENS_H
#define _LIBGFX_GFX_TOKENS_H

#include <limits.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ── Palette Seed & Color Scheme (8 pre-generated palettes) ──────── */

typedef enum {
    GFX_SEED_SAGE   = 0,
    GFX_SEED_SLATE  = 1,
    GFX_SEED_ORCHID = 2,
    GFX_SEED_CLAY   = 3,
    GFX_SEED_COUNT  = 4
} gfx_seed_t;

typedef struct {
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
} gfx_color_scheme_t;

/* Single-TU definition lives in libgfx/gfx_tokens.c: [seed][dark ? 1 : 0]. */
extern const gfx_color_scheme_t g_m3_palettes[GFX_SEED_COUNT][2];

static inline const gfx_color_scheme_t *gfx_palette_get(gfx_seed_t seed, int dark)
{
    uint32_t idx = ((uint32_t)seed < (uint32_t)GFX_SEED_COUNT)
                   ? (uint32_t)seed : (uint32_t)GFX_SEED_SAGE;
    return &g_m3_palettes[idx][dark ? 1 : 0];
}

/* ── Corner Radii (integer dp) ───────────────────────────────────── */

#define GFX_RADIUS_WINDOW       8
#define GFX_RADIUS_CARD         16
#define GFX_RADIUS_SHEET        26
#define GFX_RADIUS_MOBILE_ICON  16
#define GFX_RADIUS_PILL         9999

/* ── Spacing Ladder (integer dp) ─────────────────────────────────── */

#define GFX_SPACE_XS            4
#define GFX_SPACE_SM            8
#define GFX_SPACE_MD            12
#define GFX_SPACE_LG            16
#define GFX_SPACE_XL            24
#define GFX_SPACE_2XL           32

/* ── Chrome Metrics (integer dp) ─────────────────────────────────── */

#define GFX_CHROME_TOPBAR_H          32
#define GFX_CHROME_RAIL_W            68
#define GFX_CHROME_SHELF_H           54
#define GFX_CHROME_MOBILE_STATUS_H   36
#define GFX_CHROME_TITLEBAR_H        42
#define GFX_CHROME_WIN_BTN_SIZE      28
#define GFX_CHROME_WIN_BTN_COMPACT   30
#define GFX_CHROME_POPOVER_GAP       8

/* Focus ring default: 0dp (no dark border; active window uses elevated
 * titlebar + Level-2 shadow). High-contrast accessibility mode uses 2dp
 * in `primary`. */
#define GFX_FOCUS_RING_DP_DEFAULT        0
#define GFX_FOCUS_RING_DP_HIGH_CONTRAST  2

/* ── Typography Ladder (integer sp) ──────────────────────────────── */

#define GFX_TEXT_DISPLAY        42  /* ASCII / digits only */
#define GFX_TEXT_HEADLINE       20  /* ASCII / digits / Latin titles */
#define GFX_TEXT_TITLE          15  /* Window / section titles */
#define GFX_TEXT_BODY           13  /* Body text / list items */
#define GFX_TEXT_LABEL          11  /* Badges / auxiliary labels / buttons */

/* ── State Layer Alpha (0..255, Straight Alpha) ──────────────────── */

#define GFX_STATE_ALPHA_HOVER              20u  /* ~8% */
#define GFX_STATE_ALPHA_FOCUS              26u  /* ~10% */
#define GFX_STATE_ALPHA_PRESSED            31u  /* ~12% */
#define GFX_STATE_ALPHA_DISABLED_CONTENT   97u  /* ~38% */
#define GFX_STATE_ALPHA_DISABLED_CONTAINER 31u  /* ~12% */

/* ── Pure-Integer HiDPI Conversion ───────────────────────────────── */

static inline uint32_t gui_clamp_scale_pct(uint32_t scale_pct)
{
    if (scale_pct == 0u) return 100u;
    if (scale_pct < 100u) return 100u;
    if (scale_pct > 300u) return 300u;
    return scale_pct;
}

static inline int32_t gui_dp_to_px(int32_t dp, uint32_t scale_pct)
{
    uint32_t s = gui_clamp_scale_pct(scale_pct);
    int64_t num = (int64_t)dp * (int64_t)s;
    int64_t px = (num >= 0) ? ((num + 50) / 100) : ((num - 50) / 100);
    if (px > INT32_MAX) return INT32_MAX;
    if (px < INT32_MIN) return INT32_MIN;
    return (int32_t)px;
}

static inline int32_t gui_hairline_px(uint32_t scale_pct)
{
    return (gui_clamp_scale_pct(scale_pct) >= 200u) ? 2 : 1;
}

/* Pure-integer Straight Alpha blend for 0xAARRGGBB / 0x00RRGGBB pixels. */
static inline uint32_t gfx_blend_straight_alpha(uint32_t dst_argb,
                                                uint32_t src_rgb,
                                                uint8_t alpha)
{
    if (alpha == 0u) {
        return dst_argb;
    }
    if (alpha == 255u) {
        return 0xFF000000u | (src_rgb & 0x00FFFFFFu);
    }
    uint32_t a = (uint32_t)alpha;
    uint32_t inv = 255u - a;
    uint32_t sr = (src_rgb >> 16) & 0xFFu;
    uint32_t sg = (src_rgb >> 8) & 0xFFu;
    uint32_t sb = src_rgb & 0xFFu;
    uint32_t dr = (dst_argb >> 16) & 0xFFu;
    uint32_t dg = (dst_argb >> 8) & 0xFFu;
    uint32_t db = dst_argb & 0xFFu;
    uint32_t r = (sr * a + dr * inv + 127u) / 255u;
    uint32_t g = (sg * a + dg * inv + 127u) / 255u;
    uint32_t b = (sb * a + db * inv + 127u) / 255u;
    return 0xFF000000u | (r << 16) | (g << 8) | b;
}

#ifdef __cplusplus
}
#endif

#endif /* _LIBGFX_GFX_TOKENS_H */
