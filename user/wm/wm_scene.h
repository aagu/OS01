#ifndef OS01_WM_SCENE_H
#define OS01_WM_SCENE_H

#include <stdbool.h>
#include <stdint.h>

#include <gfx_m3.h>
#include <wm/wm_proto.h>
#include <wm/wm_scale.h>
#include "wm_rect.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WM_MAX_WINDOWS        32u
#define WM_SCENE_DAMAGE_CAP   64u

#define WM_SSD_BORDER                    1
#define WM_SSD_DEFAULT_TITLEBAR_H_DP     42u
#define WM_SSD_DEFAULT_BTN_SIZE_DP       28u
#define WM_SSD_DEFAULT_BTN_SIZE_COMPACT_DP 30u
#define WM_SSD_DEFAULT_CORNER_RADIUS_DP  8u
#define WM_SSD_TITLE_H                   ((int32_t)WM_SSD_DEFAULT_TITLEBAR_H_DP)
#define WM_SSD_CLOSE_W                   ((int32_t)WM_SSD_DEFAULT_BTN_SIZE_DP)
#define WM_SSD_CLOSE_H                   ((int32_t)WM_SSD_DEFAULT_BTN_SIZE_DP)
#define WM_SSD_RESIZE_GRIP               14
#define WM_MIN_CONTENT_W      96
#define WM_MIN_CONTENT_H      64
#define WM_TITLE_KEEP_VISIBLE 32

#define WM_MOD_LSHIFT_BIT     (1u << 0)
#define WM_MOD_RSHIFT_BIT     (1u << 1)
#define WM_MOD_LCTRL_BIT      (1u << 2)
#define WM_MOD_RCTRL_BIT      (1u << 3)
#define WM_MOD_LALT_BIT       (1u << 4)
#define WM_MOD_RALT_BIT       (1u << 5)
#define WM_MOD_LSUPER_BIT     (1u << 7)
#define WM_MOD_RSUPER_BIT     (1u << 8)

typedef enum wm_shell_hotkey {
    WM_SHELL_HOTKEY_LAUNCHER = 1, /* Super+Space (reserved for GUI-6C) */
    WM_SHELL_HOTKEY_OVERVIEW = 2, /* Super+Tab (reserved for GUI-6C) */
} wm_shell_hotkey_t;

typedef uint32_t wm_win_handle_t; /* 1..WM_MAX_WINDOWS; 0 == none */

typedef enum wm_win_mode {
    WM_WIN_MODE_FLOATING    = 0,
    WM_WIN_MODE_MAXIMIZED   = 1,
    WM_WIN_MODE_TILED_LEFT  = 2,
    WM_WIN_MODE_TILED_RIGHT = 3,
    WM_WIN_MODE_FULLSCREEN  = 4,
} wm_win_mode_t;

typedef enum wm_form_factor {
    WM_FORM_DESKTOP = 0, /* logical_w >= 1024 dp */
    WM_FORM_COMPACT = 1, /* 600 <= logical_w < 1024 dp */
    WM_FORM_MOBILE  = 2, /* logical_w < 600 dp */
} wm_form_factor_t;

typedef struct wm_saved_geom {
    bool     valid;
    int32_t  frame_x;
    int32_t  frame_y;
    uint32_t content_w;
    uint32_t content_h;
} wm_saved_geom_t;

typedef struct wm_ssd_style {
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
    uint32_t pressed_alpha;
    uint32_t dark_shadow;
} wm_ssd_style_t;

typedef struct wm_ssd_metrics {
    int32_t border_px;      /* wm_scale_hairline_px(scale_pct); 0 when undecorated/borderless */
    int32_t title_h_px;     /* wm_scale_dp_to_px(titlebar_h_dp, scale_pct); 0 when undecorated */
    int32_t radius_px;      /* wm_scale_dp_to_px(corner_radius_dp, scale_pct) when rounded */
    int32_t btn_size_px;    /* wm_scale_dp_to_px(btn_size_dp or compact, scale_pct) */
    int32_t btn_gap_px;     /* wm_scale_dp_to_px(6, scale_pct) */
    int32_t btn_pad_r_px;   /* wm_scale_dp_to_px(10, scale_pct) */
    int32_t resize_grip_px; /* wm_scale_dp_to_px(14, scale_pct) when resizable floating */
} wm_ssd_metrics_t;

typedef enum wm_hit_zone {
    WM_HIT_NONE      = 0,
    WM_HIT_CLIENT    = 1,
    WM_HIT_TITLEBAR  = 2,
    WM_HIT_CLOSE_BTN = 3,
    WM_HIT_RESIZE_BR = 4,
    WM_HIT_BORDER    = 5,
    WM_HIT_MIN_BTN   = 6,
    WM_HIT_MAX_BTN   = 7
} wm_hit_zone_t;

typedef enum wm_interact_mode {
    WM_INTERACT_NONE        = 0,
    WM_INTERACT_MOVE        = 1,
    WM_INTERACT_CLOSE_PRESS = 2,
    WM_INTERACT_RESIZE      = 3,
    WM_INTERACT_TEAROFF     = 4,
    WM_INTERACT_MIN_PRESS   = 5,
    WM_INTERACT_MAX_PRESS   = 6
} wm_interact_mode_t;

typedef struct wm_window {
    bool             in_use;
    bool             mapped;
    wm_win_handle_t  handle;
    uint32_t         client_idx;
    uint32_t         surface_id;
    uint32_t         flags;
    uint32_t         layer;
    uint32_t         exclusive_zone;
    uint32_t         anchor;
    uint32_t         margin_top;
    uint32_t         margin_left;
    uint32_t         margin_bottom;
    uint32_t         margin_right;
    uint32_t         zone_edge;
    uint32_t         keyboard_interactivity;
    bool             passive;
    bool             fixed_size;
    bool             auto_dismiss;
    bool             has_input_rect;
    wm_rect_t        input_rect;
    wm_win_mode_t    mode;
    wm_win_mode_t    pre_fullscreen_mode;
    bool             minimized;
    bool             show_desktop_hidden;
    wm_saved_geom_t  saved_floating;
    wm_ssd_metrics_t ssd;
    int32_t          frame_x;
    int32_t          frame_y;
    uint32_t         content_w;
    uint32_t         content_h;
    uint32_t         pending_cfg_serial;
    uint32_t         acked_cfg_serial;
    char             title[WM_TITLE_MAX];
    char             app_id[WM_APP_ID_MAX];
    wm_cursor_shape_t cursor_shape;
    void            *server_priv;
} wm_window_t;

typedef struct wm_scene_ops {
    void (*emit_configure)(void *ctx, const wm_window_t *win,
                           const wm_evt_configure_t *evt);
    void (*emit_key)(void *ctx, const wm_window_t *win,
                     const wm_evt_key_t *evt);
    void (*emit_pointer)(void *ctx, const wm_window_t *win,
                         const wm_evt_pointer_t *evt);
    void (*emit_focus)(void *ctx, const wm_window_t *win,
                       const wm_evt_focus_t *evt);
    void (*emit_grab_state)(void *ctx, const wm_window_t *win,
                            const wm_evt_grab_state_t *evt);
    void (*emit_close)(void *ctx, const wm_window_t *win);
    void (*on_window_destroy)(void *ctx, wm_window_t *win);
    void (*on_shell_hotkey)(void *ctx, wm_shell_hotkey_t hk);
    void (*emit_dismiss)(void *ctx, const wm_window_t *win, uint32_t reason);
    void (*on_shell_windows_changed)(void *ctx);
    void (*on_scale_request)(void *ctx, uint32_t new_scale_pct);
} wm_scene_ops_t;

typedef struct wm_scene {
    int32_t            phys_w;
    int32_t            phys_h;
    uint32_t           scale_pct;
    int32_t            screen_w;
    int32_t            screen_h;
    wm_form_factor_t   form_factor;
    bool               form_factor_override;
    wm_form_factor_t   form_factor_override_val;
    bool               compact_split;
    wm_win_handle_t    compact_slots[2];
    uint32_t           theme_seed;
    bool               dark_mode;
    uint8_t            focus_ring_dp;
    wm_ssd_style_t     ssd_style;
    wm_win_handle_t    btn_hover_win;
    wm_hit_zone_t      btn_hover_zone;
    uint64_t           last_title_click_ms;
    wm_win_handle_t    last_title_click_win;
    int32_t            last_title_click_x;
    int32_t            last_title_click_y;
    uint32_t           work_left;
    uint32_t           work_top;
    uint32_t           work_right;
    uint32_t           work_bottom;
    wm_window_t        windows[WM_MAX_WINDOWS];
    wm_win_handle_t    z_order[WM_MAX_WINDOWS];
    uint32_t           z_count;
    wm_win_handle_t    focused_win;
    wm_win_handle_t    hovered_win;
    wm_win_handle_t    pointer_grab_win;
    wm_win_handle_t    keyboard_grab_win;
    wm_interact_mode_t interact_mode;
    wm_win_handle_t    interact_win;
    int32_t            anchor_ptr_x;
    int32_t            anchor_ptr_y;
    int32_t            orig_frame_x;
    int32_t            orig_frame_y;
    uint32_t           orig_content_w;
    uint32_t           orig_content_h;
    uint32_t           last_cfg_w;
    uint32_t           last_cfg_h;
    bool               resize_changed;
    uint32_t           cascade_idx;
    uint32_t           next_serial;
    int32_t            phys_ptr_x;
    int32_t            phys_ptr_y;
    int32_t            ptr_x;
    int32_t            ptr_y;
    uint8_t            ptr_buttons;
    uint8_t            suppressed_buttons;
    uint8_t            suppressed_keys[32]; /* 256-bit bitmap indexed by wm_key_slot */
    wm_irect_t         damage[WM_SCENE_DAMAGE_CAP];
    size_t             damage_count;
    wm_scene_ops_t     ops;
    void              *ops_ctx;
} wm_scene_t;

void wm_scene_init(wm_scene_t *scene, int32_t screen_w, int32_t screen_h,
                   const wm_scene_ops_t *ops, void *ops_ctx);
void wm_scene_init_scaled(wm_scene_t *scene, int32_t phys_w, int32_t phys_h,
                          uint32_t scale_pct, const wm_scene_ops_t *ops,
                          void *ops_ctx);

wm_window_t *wm_scene_get_window(wm_scene_t *scene, wm_win_handle_t h);
const wm_window_t *wm_scene_get_window_const(const wm_scene_t *scene, wm_win_handle_t h);
wm_window_t *wm_scene_find_by_client_surface(wm_scene_t *scene,
                                             uint32_t client_idx,
                                             uint32_t surface_id);

wm_form_factor_t wm_scene_detect_form_factor(int32_t screen_w, uint32_t scale_pct);
bool wm_scene_set_scale(wm_scene_t *scene, uint32_t scale_pct);
void wm_scene_set_form_factor_override(wm_scene_t *scene, bool enabled, wm_form_factor_t ff);
void wm_scene_toggle_compact_split(wm_scene_t *scene);
void wm_scene_relayout(wm_scene_t *scene);

void wm_ssd_style_init_default(wm_ssd_style_t *style);
void wm_scene_apply_ssd_style(wm_scene_t *scene, const wm_ssd_style_t *style);
void wm_scene_refresh_window_ssd(const wm_scene_t *scene, wm_window_t *win);
bool wm_scene_window_is_visible(const wm_scene_t *scene, const wm_window_t *win);

wm_irect_t wm_window_frame_rect(const wm_window_t *win);
wm_irect_t wm_window_content_rect(const wm_window_t *win);
wm_irect_t wm_window_titlebar_rect(const wm_window_t *win);
wm_irect_t wm_window_close_btn_rect(const wm_window_t *win);
wm_irect_t wm_window_max_btn_rect(const wm_window_t *win);
wm_irect_t wm_window_min_btn_rect(const wm_window_t *win);
wm_irect_t wm_window_resize_grip_rect(const wm_window_t *win);
wm_irect_t wm_scene_visible_frame(const wm_scene_t *scene, const wm_window_t *win);
gfx_elevation_t wm_scene_window_elevation(const wm_scene_t *scene, const wm_window_t *win);
wm_irect_t wm_window_shadow_bounds(const wm_scene_t *scene, const wm_window_t *win);
wm_irect_t wm_window_opaque_rect(const wm_scene_t *scene, const wm_window_t *win);

wm_window_t *wm_scene_create_window(wm_scene_t *scene, uint32_t client_idx,
                                    uint32_t surface_id, uint32_t width,
                                    uint32_t height, uint32_t flags,
                                    const char *title);
wm_window_t *wm_scene_create_layer_window(wm_scene_t *scene, uint32_t client_idx,
                                          const wm_req_create_layer_surface_t *req);
wm_irect_t wm_scene_work_area(const wm_scene_t *scene);
int wm_scene_validate_layer_v1(const wm_scene_t *scene,
                               const wm_req_create_layer_surface_t *req);
int wm_scene_validate_layer_v2(const wm_scene_t *scene,
                               const wm_req_create_layer_surface_v2_t *req);
wm_window_t *wm_scene_create_layer_window_v2(wm_scene_t *scene, uint32_t client_idx,
                                             const wm_req_create_layer_surface_v2_t *req);
void wm_scene_destroy_window(wm_scene_t *scene, wm_win_handle_t h);

void wm_scene_set_title(wm_scene_t *scene, wm_win_handle_t h, const char *title);
int wm_scene_set_app_id(wm_scene_t *scene, wm_win_handle_t h, const char *app_id);
int wm_scene_set_input_rect(wm_scene_t *scene, wm_win_handle_t h,
                            bool custom, uint32_t x, uint32_t y,
                            uint32_t w, uint32_t h_px);
void wm_scene_damage_screen(wm_scene_t *scene, wm_irect_t rect);
void wm_scene_damage_logical(wm_scene_t *scene, wm_irect_t logical_rect);
void wm_scene_damage_content(wm_scene_t *scene, wm_win_handle_t h, wm_irect_t local_rect);
void wm_scene_damage_buffer(wm_scene_t *scene, wm_win_handle_t h,
                            wm_irect_t buf_rect, uint32_t buf_w, uint32_t buf_h);
void wm_scene_clear_damage(wm_scene_t *scene);

void wm_scene_raise(wm_scene_t *scene, wm_win_handle_t h);
void wm_scene_set_focus(wm_scene_t *scene, wm_win_handle_t new_win);
void wm_scene_mark_mapped(wm_scene_t *scene, wm_win_handle_t h);
void wm_scene_apply_commit_size(wm_scene_t *scene, wm_win_handle_t h,
                                uint32_t new_w, uint32_t new_h);
uint32_t wm_scene_next_serial(wm_scene_t *scene);
void wm_scene_resize_limits(const wm_scene_t *scene, const wm_window_t *win,
                            uint32_t *max_w, uint32_t *max_h);

int wm_scene_set_window_mode(wm_scene_t *scene, wm_win_handle_t h, wm_win_mode_t mode);
int wm_scene_toggle_maximize(wm_scene_t *scene, wm_win_handle_t h);
int wm_scene_toggle_fullscreen(wm_scene_t *scene, wm_win_handle_t h);
int wm_scene_set_minimized(wm_scene_t *scene, wm_win_handle_t h, bool minimized);
int wm_scene_restore_window(wm_scene_t *scene, wm_win_handle_t h);
void wm_scene_toggle_show_desktop(wm_scene_t *scene);
wm_win_handle_t wm_scene_cycle_focus(wm_scene_t *scene, bool reverse);

wm_hit_zone_t wm_scene_hit_test(const wm_scene_t *scene, int32_t px, int32_t py,
                                wm_win_handle_t *out_win);

/*
 * Process WM_REQ_REQUEST_GRAB.
 * Returns 0 on success (valid flags/mask; emits WM_EVT_GRAB_STATE) or -1 for invalid args.
 */
int wm_scene_request_grab(wm_scene_t *scene, wm_win_handle_t h,
                          uint32_t grab_mask, uint32_t flags);
void wm_scene_release_all_grabs(wm_scene_t *scene);

void wm_scene_handle_pointer_at(wm_scene_t *scene, int32_t px, int32_t py,
                                uint8_t buttons, uint8_t changed_buttons,
                                int8_t wheel, uint64_t now_ms);
void wm_scene_handle_pointer(wm_scene_t *scene, int32_t px, int32_t py,
                             uint8_t buttons, uint8_t changed_buttons,
                             int8_t wheel);
void wm_scene_handle_pointer_phys(wm_scene_t *scene, int32_t phys_x, int32_t phys_y,
                                  uint8_t buttons, uint8_t changed_buttons,
                                  int8_t wheel);
wm_win_handle_t wm_scene_key_target(const wm_scene_t *scene);
bool wm_scene_handle_key(wm_scene_t *scene, const wm_evt_key_t *key);

int wm_scene_set_window_cursor(wm_scene_t *scene, wm_win_handle_t h,
                               wm_cursor_shape_t shape);
wm_cursor_shape_t wm_scene_effective_cursor(const wm_scene_t *scene);

#ifdef __cplusplus
}
#endif

#endif /* OS01_WM_SCENE_H */
