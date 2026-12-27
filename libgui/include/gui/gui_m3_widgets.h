/*
 * libgui/include/gui/gui_m3_widgets.h — GUI-6A Material Design 3 Widget Kit
 *
 * Pure C11, integer-only, zero floating-point.
 * Provides:
 *   - Material 3 theme context (8 pre-generated palettes, HiDPI scale_pct,
 *     state layer renderer, configurable focus ring).
 *   - All 13 Material 3 core widgets (IconButton, Button, NavigationRail,
 *     NavigationBar, SearchBar, Card, Switch, Slider, Chip, SegmentedButton,
 *     Snackbar, Dialog, ProgressIndicator) with draw, hit-test, and keyboard
 *     focus/interaction helpers.
 *   - On-demand overlay surface allocator with 16 MiB budget and graceful NULL
 *     degradation on OOM.
 */

#ifndef _GUI_M3_WIDGETS_H
#define _GUI_M3_WIDGETS_H

#include <stddef.h>
#include <stdint.h>

#include <gfx_tokens.h>
#include <gfx_m3.h>
#include <gfx_icon.h>
#include <gfx_cjk_font.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ── Widget Interaction State Flags ─────────────────────────────── */

#define GUI_M3_STATE_NORMAL   0u
#define GUI_M3_STATE_HOVERED  (1u << 0)
#define GUI_M3_STATE_FOCUSED  (1u << 1)
#define GUI_M3_STATE_PRESSED  (1u << 2)
#define GUI_M3_STATE_DISABLED (1u << 3)
#define GUI_M3_STATE_SELECTED (1u << 4)

/* ── Material 3 Theme Context ───────────────────────────────────── */

typedef struct gui_m3_theme {
    gfx_seed_t         seed;
    int                dark_mode;
    uint32_t           scale_pct;     /* 100..300 */
    int32_t            focus_ring_dp; /* 0 default, 2 high-contrast */
    gfx_color_scheme_t scheme;
} gui_m3_theme_t;

void gui_m3_theme_init(gui_m3_theme_t *t, gfx_seed_t seed,
                       int dark_mode, uint32_t scale_pct);

void gui_m3_theme_set_palette(gui_m3_theme_t *t, gfx_seed_t seed, int dark_mode);
void gui_m3_theme_set_scale(gui_m3_theme_t *t, uint32_t scale_pct);
void gui_m3_theme_set_high_contrast(gui_m3_theme_t *t, int enabled);

/* Apply M3 state layer (Hover/Focus/Pressed) and optional high-contrast focus ring. */
void gui_m3_draw_state_layer(gfx_surface_t *s, const gui_m3_theme_t *t,
                             int32_t x, int32_t y, int32_t w, int32_t h,
                             int32_t radius_px, uint32_t content_argb,
                             uint32_t state_flags);

static inline int gui_m3_rect_contains(int32_t x, int32_t y, int32_t w, int32_t h,
                                       int32_t px, int32_t py)
{
    return px >= x && py >= y && px < x + w && py < y + h;
}

/* ── 1. IconButton ──────────────────────────────────────────────── */

typedef enum {
    GUI_M3_ICON_BTN_STANDARD = 0,
    GUI_M3_ICON_BTN_FILLED,
    GUI_M3_ICON_BTN_TONAL,
    GUI_M3_ICON_BTN_OUTLINED,
} gui_m3_icon_btn_variant_t;

typedef struct gui_m3_icon_button {
    int32_t                   x, y, w, h;
    gfx_icon_id_t             icon;
    gui_m3_icon_btn_variant_t variant;
    uint32_t                  state;
} gui_m3_icon_button_t;

void gui_m3_icon_button_draw(gfx_surface_t *s, const gui_m3_theme_t *t,
                             const gui_m3_icon_button_t *b);
int  gui_m3_icon_button_hit(const gui_m3_icon_button_t *b, int32_t px, int32_t py);

/* ── 2. Button ──────────────────────────────────────────────────── */

typedef enum {
    GUI_M3_BTN_FILLED = 0,
    GUI_M3_BTN_TONAL,
    GUI_M3_BTN_OUTLINED,
    GUI_M3_BTN_TEXT,
} gui_m3_btn_variant_t;

typedef struct gui_m3_button {
    int32_t              x, y, w, h;
    const char          *label;
    gfx_icon_id_t        icon;      /* GFX_ICON_COUNT = no icon */
    gui_m3_btn_variant_t variant;
    uint32_t             state;
} gui_m3_button_t;

void gui_m3_button_draw(gfx_surface_t *s, const gui_m3_theme_t *t,
                        const gui_m3_button_t *b);
int  gui_m3_button_hit(const gui_m3_button_t *b, int32_t px, int32_t py);

/* ── 3. Chip ────────────────────────────────────────────────────── */

typedef enum {
    GUI_M3_CHIP_ASSIST = 0,
    GUI_M3_CHIP_FILTER,
    GUI_M3_CHIP_INPUT,
} gui_m3_chip_variant_t;

typedef struct gui_m3_chip {
    int32_t               x, y, w, h;
    const char           *label;
    gfx_icon_id_t         icon; /* GFX_ICON_COUNT = no icon */
    gui_m3_chip_variant_t variant;
    uint32_t              state;
} gui_m3_chip_t;

void gui_m3_chip_draw(gfx_surface_t *s, const gui_m3_theme_t *t,
                      const gui_m3_chip_t *c);
int  gui_m3_chip_toggle(gui_m3_chip_t *c);

/* ── 4. SegmentedButton ─────────────────────────────────────────── */

#define GUI_M3_SEGMENTED_MAX 5

typedef struct gui_m3_segmented_button {
    int32_t     x, y, w, h;
    int32_t     count;
    int32_t     selected_index;
    const char *labels[GUI_M3_SEGMENTED_MAX];
    uint32_t    state;
} gui_m3_segmented_button_t;

void    gui_m3_segmented_draw(gfx_surface_t *s, const gui_m3_theme_t *t,
                              const gui_m3_segmented_button_t *sb);
int32_t gui_m3_segmented_hit(const gui_m3_segmented_button_t *sb,
                             int32_t px, int32_t py);
int32_t gui_m3_segmented_step(gui_m3_segmented_button_t *sb, int32_t delta);

/* ── 5. NavigationRail ──────────────────────────────────────────── */

#define GUI_M3_NAV_MAX_ITEMS 8

typedef struct gui_m3_nav_item {
    gfx_icon_id_t icon;
    const char   *label;
} gui_m3_nav_item_t;

typedef struct gui_m3_nav_rail {
    int32_t           x, y, w, h;
    int32_t           count;
    int32_t           selected_index;
    int32_t           hovered_index; /* -1 if none */
    gui_m3_nav_item_t items[GUI_M3_NAV_MAX_ITEMS];
} gui_m3_nav_rail_t;

void    gui_m3_nav_rail_draw(gfx_surface_t *s, const gui_m3_theme_t *t,
                             const gui_m3_nav_rail_t *rail);
int32_t gui_m3_nav_rail_hit(const gui_m3_nav_rail_t *rail, const gui_m3_theme_t *t,
                            int32_t px, int32_t py);
int32_t gui_m3_nav_rail_step(gui_m3_nav_rail_t *rail, int32_t delta);

/* ── 6. NavigationBar ───────────────────────────────────────────── */

typedef struct gui_m3_nav_bar {
    int32_t           x, y, w, h;
    int32_t           count;
    int32_t           selected_index;
    int32_t           hovered_index; /* -1 if none */
    gui_m3_nav_item_t items[GUI_M3_NAV_MAX_ITEMS];
} gui_m3_nav_bar_t;

void    gui_m3_nav_bar_draw(gfx_surface_t *s, const gui_m3_theme_t *t,
                            const gui_m3_nav_bar_t *bar);
int32_t gui_m3_nav_bar_hit(const gui_m3_nav_bar_t *bar, int32_t px, int32_t py);
int32_t gui_m3_nav_bar_step(gui_m3_nav_bar_t *bar, int32_t delta);

/* ── 7. SearchBar ───────────────────────────────────────────────── */

typedef struct gui_m3_search_bar {
    int32_t     x, y, w, h;
    const char *placeholder;
    const char *query;
    uint32_t    state;
} gui_m3_search_bar_t;

void gui_m3_search_bar_draw(gfx_surface_t *s, const gui_m3_theme_t *t,
                            const gui_m3_search_bar_t *sb);

/* ── 8. Card ────────────────────────────────────────────────────── */

typedef enum {
    GUI_M3_CARD_ELEVATED = 0,
    GUI_M3_CARD_FILLED,
    GUI_M3_CARD_OUTLINED,
} gui_m3_card_variant_t;

typedef struct gui_m3_card {
    int32_t               x, y, w, h;
    gui_m3_card_variant_t variant;
    const char           *title;
    const char           *subtitle;
    uint32_t              state;
} gui_m3_card_t;

void gui_m3_card_draw(gfx_surface_t *s, const gui_m3_theme_t *t,
                      const gui_m3_card_t *card);

/* ── 9. Switch ──────────────────────────────────────────────────── */

typedef struct gui_m3_switch {
    int32_t  x, y; /* size computed from 52x32dp at theme->scale_pct */
    int      checked;
    uint32_t state;
} gui_m3_switch_t;

void gui_m3_switch_draw(gfx_surface_t *s, const gui_m3_theme_t *t,
                        const gui_m3_switch_t *sw);
int  gui_m3_switch_hit(const gui_m3_switch_t *sw, const gui_m3_theme_t *t,
                       int32_t px, int32_t py);
int  gui_m3_switch_toggle(gui_m3_switch_t *sw);

/* ── 10. Slider ─────────────────────────────────────────────────── */

typedef struct gui_m3_slider {
    int32_t  x, y, w, h;
    int32_t  min_val;
    int32_t  max_val;
    int32_t  value;
    uint32_t state;
} gui_m3_slider_t;

void    gui_m3_slider_draw(gfx_surface_t *s, const gui_m3_theme_t *t,
                           const gui_m3_slider_t *sl);
int32_t gui_m3_slider_set_from_x(gui_m3_slider_t *sl, const gui_m3_theme_t *t,
                                 int32_t px);
int32_t gui_m3_slider_step(gui_m3_slider_t *sl, int32_t delta);

/* ── 11. ProgressIndicator ──────────────────────────────────────── */

typedef enum {
    GUI_M3_PROGRESS_LINEAR = 0,
    GUI_M3_PROGRESS_CIRCULAR,
} gui_m3_progress_style_t;

typedef struct gui_m3_progress {
    int32_t                 x, y, w, h;
    gui_m3_progress_style_t style;
    int32_t                 permille;      /* 0..1000 */
    int                     indeterminate; /* 0 = determinate, 1 = animated phase */
    uint32_t                phase_permille;/* 0..1000 for indeterminate sweep */
} gui_m3_progress_t;

void gui_m3_progress_draw(gfx_surface_t *s, const gui_m3_theme_t *t,
                          const gui_m3_progress_t *p);

/* ── 12. Snackbar ───────────────────────────────────────────────── */

typedef struct gui_m3_snackbar {
    int32_t     x, y, w, h;
    const char *message;
    const char *action_label; /* NULL if no action */
    int         visible;
} gui_m3_snackbar_t;

void gui_m3_snackbar_draw(gfx_surface_t *s, const gui_m3_theme_t *t,
                          const gui_m3_snackbar_t *sb);

/* ── 13. Dialog ─────────────────────────────────────────────────── */

typedef struct gui_m3_dialog {
    int32_t     x, y, w, h;
    const char *title;
    const char *body;
    const char *cancel_label;
    const char *confirm_label;
    int         visible;
} gui_m3_dialog_t;

void gui_m3_dialog_draw(gfx_surface_t *s, const gui_m3_theme_t *t,
                        const gui_m3_dialog_t *dlg);

/* ── On-Demand Overlay Surface Pool (16 MiB Budget) ─────────────── */

#define GUI_M3_OVERLAY_BUDGET_BYTES (16u * 1024u * 1024u)

typedef struct gui_m3_overlay_pool {
    size_t budget_bytes;
    size_t used_bytes;
    size_t live_count;
} gui_m3_overlay_pool_t;

typedef struct gui_m3_overlay_surface {
    gfx_surface_t surface;
    size_t        bytes;
    int           active;
} gui_m3_overlay_surface_t;

void gui_m3_overlay_pool_init(gui_m3_overlay_pool_t *pool, size_t budget_bytes);

/* Allocates an on-demand overlay pixel buffer within pool->budget_bytes.
 * Returns NULL safely if width/height invalid, overflowed, or over budget. */
gui_m3_overlay_surface_t *gui_m3_overlay_acquire(gui_m3_overlay_pool_t *pool,
                                                 int32_t width, int32_t height);

/* Frees the overlay pixel buffer immediately and reclaims pool->used_bytes. */
void gui_m3_overlay_release(gui_m3_overlay_pool_t *pool,
                            gui_m3_overlay_surface_t *ov);

#ifdef __cplusplus
}
#endif

#endif /* _GUI_M3_WIDGETS_H */
