/* libui/include/ui/layout.h — Pure-integer Flexbox layout types & responsive breakpoints.
 *
 * Zero floating-point arithmetic. All design dimensions are expressed in
 * integer dp (converted to physical pixels via ui_dp_to_px() from <ui/theme.h>).
 */
#ifndef _LIBUI_UI_LAYOUT_H
#define _LIBUI_UI_LAYOUT_H

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <gfx_font.h>
#include <ui/theme.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ── Three-Form-Factor Responsive Breakpoints ────────────────────── */
/* Exact pixel-for-pixel match with user/wm/wm_scene.c:109-120:
 *   logical_w = (int32_t)(((int64_t)viewport_w * 100) / scale_pct)
 *   Desktop: >= 1024 dp
 *   Compact: [600, 1024) dp
 *   Mobile:  < 600 dp
 */
typedef enum ui_form_factor {
    UI_FORM_DESKTOP = 0,
    UI_FORM_COMPACT = 1,
    UI_FORM_MOBILE  = 2
} ui_form_factor_t;

static inline int32_t ui_px_to_dp(int32_t px, uint32_t scale_pct)
{
    uint32_t s = ui_clamp_scale_pct(scale_pct);
    int64_t num = (int64_t)px * 100;
    int64_t dp = (num >= 0) ? (num / (int64_t)s) : (num / (int64_t)s);
    if (dp > INT32_MAX) return INT32_MAX;
    if (dp < INT32_MIN) return INT32_MIN;
    return (int32_t)dp;
}

static inline ui_form_factor_t ui_compute_form_factor(int32_t viewport_w,
                                                      uint32_t scale_pct)
{
    uint32_t s = ui_clamp_scale_pct(scale_pct);
    int32_t logical_w = 0;
    if (viewport_w > 0) {
        int64_t lw = ((int64_t)viewport_w * 100) / (int64_t)s;
        logical_w = (lw > INT32_MAX) ? INT32_MAX : (int32_t)lw;
    }
    if (logical_w >= 1024) return UI_FORM_DESKTOP;
    if (logical_w >= 600)  return UI_FORM_COMPACT;
    return UI_FORM_MOBILE;
}

/* ── Geometry Primitives ─────────────────────────────────────────── */

typedef struct ui_rect {
    int32_t x;
    int32_t y;
    int32_t w;
    int32_t h;
} ui_rect_t;

typedef struct ui_edges {
    int32_t top;
    int32_t right;
    int32_t bottom;
    int32_t left;
} ui_edges_t;

#define UI_EDGES_ZERO()             ((ui_edges_t){ 0, 0, 0, 0 })
#define UI_EDGES_ALL(v)             ((ui_edges_t){ (v), (v), (v), (v) })
#define UI_EDGES_XY(x, y)           ((ui_edges_t){ (y), (x), (y), (x) })
#define UI_EDGES(t, r, b, l)        ((ui_edges_t){ (t), (r), (b), (l) })

/* ── Sizing Modes (Pure Integer) ─────────────────────────────────── */

typedef enum ui_size_kind {
    UI_SIZE_KIND_FIT     = 0,
    UI_SIZE_KIND_FIXED   = 1,
    UI_SIZE_KIND_GROW    = 2,
    UI_SIZE_KIND_PERCENT = 3
} ui_size_kind_t;

typedef struct ui_size {
    ui_size_kind_t kind;
    int32_t        value; /* dp for FIXED, weight for GROW, bps (0..10000) for PERCENT */
} ui_size_t;

#define UI_SIZE_FIT()        ((ui_size_t){ UI_SIZE_KIND_FIT, 0 })
#define UI_SIZE_FIXED(dp)    ((ui_size_t){ UI_SIZE_KIND_FIXED, (dp) })
#define UI_SIZE_GROW(w)      ((ui_size_t){ UI_SIZE_KIND_GROW, ((w) > 0 ? (w) : 1) })
#define UI_SIZE_PERCENT(pct) ((ui_size_t){ UI_SIZE_KIND_PERCENT, (pct) * 100 })
#define UI_SIZE_BPS(bps)     ((ui_size_t){ UI_SIZE_KIND_PERCENT, (bps) })

/* ── Flexbox Direction & Alignment ───────────────────────────────── */

typedef enum ui_dir {
    UI_DIR_ROW    = 0,
    UI_DIR_COLUMN = 1,
    UI_DIR_STACK  = 2
} ui_dir_t;

typedef enum ui_justify {
    UI_JUSTIFY_START         = 0,
    UI_JUSTIFY_CENTER        = 1,
    UI_JUSTIFY_END           = 2,
    UI_JUSTIFY_SPACE_BETWEEN = 3,
    UI_JUSTIFY_SPACE_AROUND  = 4,
    UI_JUSTIFY_SPACE_EVENLY  = 5
} ui_justify_t;

typedef enum ui_align {
    UI_ALIGN_START   = 0,
    UI_ALIGN_CENTER  = 1,
    UI_ALIGN_END     = 2,
    UI_ALIGN_STRETCH = 3
} ui_align_t;

/* ── Interaction & Visual Flags ──────────────────────────────────── */

#define UI_FLAG_NONE        0u
#define UI_FLAG_INTERACTIVE (1u << 0)
#define UI_FLAG_FOCUSABLE   (1u << 1)
#define UI_FLAG_SCROLLABLE  (1u << 2)
#define UI_FLAG_DISABLED    (1u << 3)
#define UI_FLAG_STATE_LAYER (1u << 4)
#define UI_FLAG_TEXT_INPUT  (1u << 5)
#define UI_FLAG_MODAL_SCOPE (1u << 6)

/* ── Node Style Descriptor ───────────────────────────────────────── */

typedef struct ui_style {
    ui_dir_t     dir;
    ui_size_t    w;
    ui_size_t    h;
    int32_t      min_w_dp;
    int32_t      max_w_dp;
    int32_t      min_h_dp;
    int32_t      max_h_dp;
    ui_edges_t   padding;
    int32_t      gap_dp;
    int32_t      cross_gap_dp;
    ui_justify_t justify;
    ui_align_t   align;
    bool         wrap;
    bool         clip;
    bool         scroll_x;
    bool         scroll_y;
    uint32_t     bg_argb;          /* 0 = transparent (no fill) */
    uint32_t     border_argb;      /* 0 = no border */
    int32_t      border_w_dp;      /* <= 0 = no border */
    int32_t      radius_dp;        /* corner radius in dp */
    uint8_t      elevation;        /* 0..2 (maps to gfx_elevation_t) */
    uint32_t     flags;            /* UI_FLAG_* bitmask */
    uint32_t     state_layer_argb; /* content color for MD3 state layer; 0 = theme on_surface */
} ui_style_t;

static inline ui_style_t ui_style_with_dir(ui_style_t s, ui_dir_t dir)
{
    s.dir = dir;
    return s;
}

static inline ui_style_t ui_style_as_scroll(ui_style_t s)
{
    s.clip = true;
    if (!s.scroll_x && !s.scroll_y) {
        s.scroll_y = true;
    }
    s.flags |= UI_FLAG_SCROLLABLE;
    return s;
}

/* ── Text Style Descriptor ───────────────────────────────────────── */

typedef struct ui_text_style {
    gfx_font_family_t family;
    int32_t           size_dp;
    uint32_t          color_argb;
    uint32_t          max_lines;   /* 0 = unlimited */
    bool              wrap;
    bool              monospace;
    ui_align_t        text_align;
} ui_text_style_t;

#ifdef __cplusplus
}
#endif

#endif /* _LIBUI_UI_LAYOUT_H */
