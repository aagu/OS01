#ifndef OS01_WM_SHELL_LAYOUT_H
#define OS01_WM_SHELL_LAYOUT_H

#include "gfx_tokens.h"
#include "wm/wm.h"
#include "wm/wm_proto_wire_gen.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    SHELL_FORM_DESKTOP = 0, /* logical_w >= 1024 dp */
    SHELL_FORM_COMPACT = 1, /* 600 <= logical_w < 1024 dp */
    SHELL_FORM_MOBILE  = 2  /* logical_w < 600 dp */
} shell_form_factor_t;

#define SHELL_BUDGET_MAX_BYTES (16u * 1024u * 1024u)

typedef enum {
    SHELL_SURFACE_TOPBAR      = 0, /* Desktop topbar / Compact topbar / Mobile status_bar */
    SHELL_SURFACE_PRIMARY_BAR = 1, /* Desktop dock / Compact rail / Mobile nav_bar */
    SHELL_SURFACE_STATUS_PILL = 2, /* Desktop bottom-right status_pill (unused in Compact/Mobile) */
    SHELL_SURFACE_MOBILE_HOME = 3, /* Mobile widget-only home (on-demand when visible_normal==0) */
    SHELL_SURFACE_OVERLAY     = 4, /* Active overlay (Launcher / Overview / Control Center) */
    SHELL_SURFACE_COUNT       = 5
} shell_surface_slot_t;

typedef enum {
    SHELL_OVERLAY_NONE     = 0,
    SHELL_OVERLAY_LAUNCHER = 1,
    SHELL_OVERLAY_OVERVIEW = 2,
    SHELL_OVERLAY_CONTROL  = 3
} shell_overlay_kind_t;

typedef struct {
    int32_t x;
    int32_t y;
    int32_t w;
    int32_t h;
} shell_rect_t;

typedef struct {
    int32_t x;
    int32_t y;
    int32_t cols;
    int32_t rows;
    int32_t cell_w;
    int32_t cell_h;
    int32_t visible_rows;
    int32_t per_page;
    int32_t page_count;
    shell_rect_t grid_area;
    shell_rect_t prev_btn;
    shell_rect_t next_btn;
    shell_rect_t page_label;
    shell_rect_t power_btn;
    shell_rect_t split_btn;
    shell_rect_t terminal_btn;
} shell_launcher_grid_t;

typedef struct {
    shell_rect_t launcher;
    shell_rect_t overview;
    shell_rect_t split;
    shell_rect_t apps[8];
    size_t app_slots;
} shell_bar_slots_t;

typedef struct {
    int32_t x;
    int32_t y;
    int32_t cols;
    int32_t gap;
    int32_t card_w;
    int32_t card_h;
} shell_overview_grid_t;

typedef struct {
    bool active;
    uint32_t width;
    uint32_t height;
    wm_layer_params_t params;
    bool has_input_rect;
    uint32_t input_x;
    uint32_t input_y;
    uint32_t input_w;
    uint32_t input_h;
    const char *title;
} shell_surface_spec_t;

typedef struct {
    uint32_t screen_w;
    uint32_t screen_h;
    uint32_t scale_pct;
    shell_form_factor_t form_factor;

    /* Compact safe zone (also populated cleanly for Desktop/Mobile) */
    shell_rect_t safe_area;

    shell_surface_spec_t chrome[4]; /* indexed by SHELL_SURFACE_TOPBAR..MOBILE_HOME */
} shell_chrome_layout_t;

typedef struct {
    uint64_t used_bytes;
    uint64_t max_bytes;
} shell_budget_t;

static inline bool shell_rect_contains(shell_rect_t r, int32_t px, int32_t py)
{
    return r.w > 0 && r.h > 0 &&
           px >= r.x && py >= r.y &&
           px < r.x + r.w && py < r.y + r.h;
}

/* Derives form factor from physical width and scale_pct (matching wm_scene.c). */
shell_form_factor_t shell_layout_derive_form_factor(uint32_t screen_w, uint32_t scale_pct);

/* Computes all persistent chrome surface specs for the active form factor. */
void shell_layout_compute_chrome(uint32_t screen_w, uint32_t screen_h,
                                 uint32_t scale_pct, shell_form_factor_t form_factor,
                                 shell_chrome_layout_t *out);

/* Computes Layer V2 spec for the requested overlay (NONE -> active=false). */
void shell_layout_compute_overlay(const shell_chrome_layout_t *chrome,
                                  shell_overlay_kind_t kind,
                                  shell_surface_spec_t *out);

/* Converts a surface spec into a wire create_layer_surface_v2 struct (for validation/tests). */
void shell_layout_spec_to_wire_req(const shell_surface_spec_t *spec,
                                   wm_req_create_layer_surface_v2_t *out);

/* Launcher grid pagination and footer button geometry shared by hit-testing and render. */
void shell_layout_launcher_grid(uint32_t overlay_w, uint32_t overlay_h,
                                uint32_t scale_pct, shell_form_factor_t form,
                                size_t item_count, shell_launcher_grid_t *out);
shell_rect_t shell_layout_launcher_cell(const shell_launcher_grid_t *g, size_t local_idx);

/* Fixed application slots for Desktop Dock / Compact Rail / Mobile Dock.
 * Mobile form expects the mobile_home surface dimensions. */
void shell_layout_bar_slots(uint32_t width, uint32_t height, uint32_t scale_pct,
                            shell_form_factor_t form, size_t pinned_count,
                            shell_bar_slots_t *out);

/* Overview window-card grid shared by hit-testing and render. */
void shell_layout_overview_grid(uint32_t overlay_w, uint32_t overlay_h,
                                uint32_t scale_pct, shell_form_factor_t form,
                                shell_overview_grid_t *out);
shell_rect_t shell_layout_overview_card(const shell_overview_grid_t *g, size_t idx);

/* Memory budget tracker (double-buffered XRGB8888 = 2 * w * h * 4). */
void shell_budget_init(shell_budget_t *b, uint64_t max_bytes);
uint64_t shell_budget_surface_bytes(uint32_t w, uint32_t h);
bool shell_budget_try_reserve(shell_budget_t *b, uint32_t w, uint32_t h);
void shell_budget_release(shell_budget_t *b, uint32_t w, uint32_t h);

#endif /* OS01_WM_SHELL_LAYOUT_H */
