#include "wm_scene.h"

#include <string.h>

uint32_t wm_scene_next_serial(wm_scene_t *scene)
{
    scene->next_serial++;
    if (scene->next_serial == 0u) {
        scene->next_serial = 1u;
    }
    return scene->next_serial;
}

static uint32_t next_nonzero_serial(wm_scene_t *scene)
{
    return wm_scene_next_serial(scene);
}

void wm_scene_resize_limits(const wm_scene_t *scene, const wm_window_t *win,
                            uint32_t *max_w, uint32_t *max_h)
{
    uint32_t avail_w = (uint32_t)scene->screen_w;
    int32_t avail_h = scene->screen_h;
    if (win && win->layer == WM_LAYER_NORMAL) {
        wm_irect_t wa = wm_scene_work_area(scene);
        avail_w = (uint32_t)wa.w;
        avail_h = wa.h;
    }
    if (avail_h < 0) {
        avail_h = 0;
    }
    uint32_t mw = avail_w < WM_MAX_SURFACE_DIM ? avail_w : WM_MAX_SURFACE_DIM;
    uint32_t mh = (uint32_t)avail_h < WM_MAX_SURFACE_DIM
                      ? (uint32_t)avail_h
                      : WM_MAX_SURFACE_DIM;
    if (mw < (uint32_t)WM_MIN_CONTENT_W) {
        mw = (uint32_t)WM_MIN_CONTENT_W;
    }
    if (mh < (uint32_t)WM_MIN_CONTENT_H) {
        mh = (uint32_t)WM_MIN_CONTENT_H;
    }
    if (max_w) *max_w = mw;
    if (max_h) *max_h = mh;
}

static int32_t clamp_i32(int32_t v, int32_t lo, int32_t hi)
{
    if (v < lo) {
        return lo;
    }
    if (v > hi) {
        return hi;
    }
    return v;
}

static uint32_t clamp_u32(int64_t v, uint32_t lo, uint32_t hi)
{
    if (v < (int64_t)lo) {
        return lo;
    }
    if (v > (int64_t)hi) {
        return hi;
    }
    return (uint32_t)v;
}

static int window_stack_group(const wm_window_t *w)
{
    if (!w) {
        return 2;
    }
    if (w->layer == WM_LAYER_BACKGROUND) {
        return w->passive ? 0 : 1;
    }
    if (w->layer == WM_LAYER_NORMAL) {
        return (w->mode == WM_WIN_MODE_FULLSCREEN && !w->minimized) ? 4 : 2;
    }
    if (w->layer == WM_LAYER_TOP) {
        return 3;
    }
    if (w->layer == WM_LAYER_OVERLAY) {
        return 5;
    }
    return 2;
}

static bool window_is_managed_normal(const wm_window_t *w)
{
    return w && w->in_use && w->mapped && !w->minimized &&
           w->layer == WM_LAYER_NORMAL && !w->fixed_size;
}

static wm_win_handle_t top_managed_normal(const wm_scene_t *scene)
{
    if (!scene) {
        return 0;
    }
    for (uint32_t i = scene->z_count; i > 0; --i) {
        wm_win_handle_t h = scene->z_order[i - 1u];
        const wm_window_t *w = wm_scene_get_window_const(scene, h);
        if (window_is_managed_normal(w)) {
            return h;
        }
    }
    return 0;
}

wm_form_factor_t wm_scene_detect_form_factor(int32_t screen_w, uint32_t scale_pct)
{
    uint32_t scale = wm_scale_clamp_pct(scale_pct);
    int32_t logical_w = (int32_t)(((int64_t)screen_w * 100) / (int64_t)scale);
    if (logical_w >= 1024) {
        return WM_FORM_DESKTOP;
    }
    if (logical_w >= 600) {
        return WM_FORM_COMPACT;
    }
    return WM_FORM_MOBILE;
}

bool wm_scene_window_is_visible(const wm_scene_t *scene, const wm_window_t *win)
{
    if (!scene || !win || !win->in_use || !win->mapped || win->minimized) {
        return false;
    }
    if (win->layer != WM_LAYER_NORMAL || win->fixed_size) {
        return true;
    }
    if (win->mode == WM_WIN_MODE_FULLSCREEN) {
        return true;
    }
    if (scene->form_factor == WM_FORM_MOBILE) {
        return win->handle == top_managed_normal(scene);
    }
    if (scene->form_factor == WM_FORM_COMPACT) {
        if (scene->compact_split &&
            scene->compact_slots[0] != 0 &&
            scene->compact_slots[1] != 0) {
            return win->handle == scene->compact_slots[0] ||
                   win->handle == scene->compact_slots[1];
        }
        wm_win_handle_t active = scene->compact_slots[0] != 0
                                     ? scene->compact_slots[0]
                                     : top_managed_normal(scene);
        return win->handle == active;
    }
    return true;
}

static bool window_is_interactive_top(const wm_window_t *w)
{
    if (!w || !w->in_use || !w->mapped || w->passive) {
        return false;
    }
    return w->layer == WM_LAYER_TOP &&
           w->keyboard_interactivity != WM_KEYBOARD_NONE;
}

static bool window_is_focusable(const wm_window_t *w)
{
    if (!w || !w->in_use || !w->mapped || w->minimized) {
        return false;
    }
    if (w->passive) {
        return false;
    }
    if (w->layer == WM_LAYER_TOP) {
        return w->keyboard_interactivity != WM_KEYBOARD_NONE;
    }
    return true;
}

static bool window_can_grab(const wm_window_t *w)
{
    if (!w || !w->in_use) {
        return false;
    }
    if (w->passive) {
        return false;
    }
    if (w->layer == WM_LAYER_TOP) {
        return w->keyboard_interactivity != WM_KEYBOARD_NONE;
    }
    return true;
}

typedef struct scene_insets {
    uint32_t left;
    uint32_t top;
    uint32_t right;
    uint32_t bottom;
} scene_insets_t;

static uint32_t window_zone_edge(const wm_window_t *w)
{
    if (!w || w->exclusive_zone == 0u) {
        return 0u;
    }
    if (w->zone_edge != 0u) {
        return w->zone_edge;
    }
    if (w->layer == WM_LAYER_TOP) {
        return WM_LAYER_ANCHOR_TOP;
    }
    return 0u;
}

static void scene_insets_add(scene_insets_t *ins, uint32_t edge, uint32_t zone)
{
    switch (edge) {
    case WM_LAYER_ANCHOR_LEFT:
        if (zone > ins->left) ins->left = zone;
        break;
    case WM_LAYER_ANCHOR_TOP:
        if (zone > ins->top) ins->top = zone;
        break;
    case WM_LAYER_ANCHOR_RIGHT:
        if (zone > ins->right) ins->right = zone;
        break;
    case WM_LAYER_ANCHOR_BOTTOM:
        if (zone > ins->bottom) ins->bottom = zone;
        break;
    default:
        break;
    }
}

static void scene_collect_insets(const wm_scene_t *scene, bool mapped_only,
                                 scene_insets_t *out)
{
    memset(out, 0, sizeof(*out));
    for (uint32_t i = 0; i < WM_MAX_WINDOWS; ++i) {
        const wm_window_t *w = &scene->windows[i];
        if (!w->in_use || w->exclusive_zone == 0u) {
            continue;
        }
        if (mapped_only && !w->mapped) {
            continue;
        }
        scene_insets_add(out, window_zone_edge(w), w->exclusive_zone);
    }
}

static bool scene_zone_edge_in_use(const wm_scene_t *scene, uint32_t edge)
{
    for (uint32_t i = 0; i < WM_MAX_WINDOWS; ++i) {
        const wm_window_t *w = &scene->windows[i];
        if (w->in_use && w->exclusive_zone > 0u &&
            window_zone_edge(w) == edge) {
            return true;
        }
    }
    return false;
}

static int scene_insets_fit(const scene_insets_t *ins, uint32_t screen_w,
                            uint32_t screen_h)
{
    uint64_t horiz = (uint64_t)ins->left + (uint64_t)ins->right;
    uint64_t vert = (uint64_t)ins->top + (uint64_t)ins->bottom;
    if (horiz > (uint64_t)screen_w || vert > (uint64_t)screen_h) {
        return -1;
    }
    if ((uint64_t)screen_w - horiz < (uint64_t)WM_MIN_WORK_AREA_W) {
        return -1;
    }
    if ((uint64_t)screen_h - vert < (uint64_t)WM_MIN_WORK_AREA_H) {
        return -1;
    }
    return 0;
}

wm_irect_t wm_scene_work_area(const wm_scene_t *scene)
{
    if (!scene) {
        return (wm_irect_t){0, 0, 0, 0};
    }
    int64_t w = (int64_t)scene->screen_w - (int64_t)scene->work_left -
                (int64_t)scene->work_right;
    int64_t h = (int64_t)scene->screen_h - (int64_t)scene->work_top -
                (int64_t)scene->work_bottom;
    if (w < 0) w = 0;
    if (h < 0) h = 0;
    return (wm_irect_t){
        .x = (int32_t)scene->work_left,
        .y = (int32_t)scene->work_top,
        .w = (int32_t)w,
        .h = (int32_t)h,
    };
}

static void scene_clamp_normal(wm_scene_t *scene, wm_window_t *w)
{
    wm_irect_t wa = wm_scene_work_area(scene);
    bool x_anchored = (w->anchor & (WM_LAYER_ANCHOR_LEFT | WM_LAYER_ANCHOR_RIGHT)) != 0u;
    bool y_anchored = (w->anchor & (WM_LAYER_ANCHOR_TOP | WM_LAYER_ANCHOR_BOTTOM)) != 0u;
    if (!x_anchored) {
        int32_t max_x = wa.x + wa.w - WM_TITLE_KEEP_VISIBLE;
        if (max_x < wa.x) max_x = wa.x;
        w->frame_x = clamp_i32(w->frame_x, wa.x, max_x);
    }
    if (!y_anchored) {
        int32_t title_h = w->ssd.title_h_px > 0 ? w->ssd.title_h_px : WM_SSD_TITLE_H;
        int32_t max_y = wa.y + wa.h - title_h;
        if (max_y < wa.y) max_y = wa.y;
        w->frame_y = clamp_i32(w->frame_y, wa.y, max_y);
    }
}

static void sync_hover(wm_scene_t *scene, int32_t px, int32_t py, uint8_t buttons);

static void notify_shell_windows_changed(wm_scene_t *scene)
{
    if (scene && scene->ops.on_shell_windows_changed) {
        scene->ops.on_shell_windows_changed(scene->ops_ctx);
    }
}
static void apply_window_mode_layout(wm_scene_t *scene, wm_window_t *w, bool force_configure);

static void scene_update_work_area(wm_scene_t *scene)
{
    scene_insets_t ins;
    scene_collect_insets(scene, true, &ins);
    if (ins.left == scene->work_left && ins.top == scene->work_top &&
        ins.right == scene->work_right && ins.bottom == scene->work_bottom) {
        return;
    }
    scene->work_left = ins.left;
    scene->work_top = ins.top;
    scene->work_right = ins.right;
    scene->work_bottom = ins.bottom;

    wm_scene_relayout(scene);
}

static void insert_z_order(wm_scene_t *scene, wm_window_t *w, bool at_group_bottom)
{
    int grp = window_stack_group(w);
    uint32_t pos = scene->z_count;
    for (uint32_t i = 0; i < scene->z_count; ++i) {
        const wm_window_t *other = wm_scene_get_window_const(scene, scene->z_order[i]);
        int ogrp = window_stack_group(other);
        if (at_group_bottom ? (ogrp >= grp) : (ogrp > grp)) {
            pos = i;
            break;
        }
    }
    for (uint32_t i = scene->z_count; i > pos; --i) {
        scene->z_order[i] = scene->z_order[i - 1u];
    }
    scene->z_order[pos] = w->handle;
    scene->z_count++;
}

static void emit_grab_for(wm_scene_t *scene, wm_win_handle_t h)
{
    wm_window_t *w = wm_scene_get_window(scene, h);
    if (!w || !scene->ops.emit_grab_state) {
        return;
    }
    uint32_t mask = 0;
    if (scene->pointer_grab_win == h) {
        mask |= WM_GRAB_POINTER;
    }
    if (scene->keyboard_grab_win == h) {
        mask |= WM_GRAB_KEYBOARD;
    }
    wm_evt_grab_state_t evt = {
        .grab_mask = mask,
        .active = (mask != 0u) ? 1u : 0u,
    };
    scene->ops.emit_grab_state(scene->ops_ctx, w, &evt);
}

static void revoke_window_grabs(wm_scene_t *scene, wm_win_handle_t h, bool notify)
{
    bool changed = false;
    if (scene->pointer_grab_win == h) {
        scene->pointer_grab_win = 0;
        changed = true;
    }
    if (scene->keyboard_grab_win == h) {
        scene->keyboard_grab_win = 0;
        changed = true;
    }
    if (changed && notify) {
        emit_grab_for(scene, h);
    }
}

void wm_scene_init_scaled(wm_scene_t *scene, int32_t phys_w, int32_t phys_h,
                          uint32_t scale_pct, const wm_scene_ops_t *ops,
                          void *ops_ctx)
{
    memset(scene, 0, sizeof(*scene));
    if (!wm_scale_is_valid(scale_pct)) {
        scale_pct = WM_SCALE_PCT_100;
    }
    scene->phys_w = phys_w > 0 ? phys_w : 1024;
    scene->phys_h = phys_h > 0 ? phys_h : 768;
    scene->screen_w = scene->phys_w;
    scene->screen_h = scene->phys_h;
    scene->scale_pct = scale_pct;
    scene->form_factor = wm_scene_detect_form_factor(scene->screen_w, scene->scale_pct);
    scene->theme_seed = 0u;
    scene->dark_mode = false;
    scene->focus_ring_dp = 0u;
    wm_ssd_style_init_default(&scene->ssd_style);
    scene->ptr_x = scene->screen_w / 2;
    scene->ptr_y = scene->screen_h / 2;
    scene->phys_ptr_x = scene->ptr_x;
    scene->phys_ptr_y = scene->ptr_y;
    if (ops) {
        scene->ops = *ops;
    }
    scene->ops_ctx = ops_ctx;
    wm_scene_damage_screen(scene, (wm_irect_t){0, 0, scene->screen_w, scene->screen_h});
}

void wm_scene_init(wm_scene_t *scene, int32_t screen_w, int32_t screen_h,
                   const wm_scene_ops_t *ops, void *ops_ctx)
{
    wm_scene_init_scaled(scene, screen_w, screen_h, WM_SCALE_PCT_100, ops, ops_ctx);
}

wm_window_t *wm_scene_get_window(wm_scene_t *scene, wm_win_handle_t h)
{
    if (!scene || h == 0 || h > WM_MAX_WINDOWS) {
        return NULL;
    }
    wm_window_t *w = &scene->windows[h - 1u];
    return w->in_use ? w : NULL;
}

const wm_window_t *wm_scene_get_window_const(const wm_scene_t *scene, wm_win_handle_t h)
{
    if (!scene || h == 0 || h > WM_MAX_WINDOWS) {
        return NULL;
    }
    const wm_window_t *w = &scene->windows[h - 1u];
    return w->in_use ? w : NULL;
}

wm_window_t *wm_scene_find_by_client_surface(wm_scene_t *scene,
                                             uint32_t client_idx,
                                             uint32_t surface_id)
{
    if (!scene || surface_id == 0) {
        return NULL;
    }
    for (uint32_t i = 0; i < WM_MAX_WINDOWS; ++i) {
        wm_window_t *w = &scene->windows[i];
        if (w->in_use && w->client_idx == client_idx && w->surface_id == surface_id) {
            return w;
        }
    }
    return NULL;
}

void wm_ssd_style_init_default(wm_ssd_style_t *style)
{
    if (!style) {
        return;
    }
    /* Neutral default SSD visual parameters (pixel-identical to Sage Light
     * so headless WM without wm_shell preserves golden screenshot parity). */
    style->bg_surface           = 0xFFF4F7F2u;
    style->frame_bg             = 0xFFECF1E9u;
    style->titlebar_active_bg   = 0xFFDFE6DCu;
    style->titlebar_inactive_bg = 0xFFE5EBE2u;
    style->titlebar_active_fg   = 0xFF181D18u;
    style->titlebar_inactive_fg = 0xFF444C43u;
    style->border_color         = 0xFFC4CDC1u;
    style->resize_grip_color    = 0xFF747D72u;
    style->focus_ring_color     = 0xFF386A38u;
    style->btn_bg               = 0xFFD5DDD2u;
    style->btn_fg               = 0xFF444C43u;
    style->btn_hover_bg         = 0xFFD3E8CFu;
    style->btn_hover_fg         = 0xFF101F10u;
    style->btn_active_bg        = 0xFFB0E8AAu;
    style->btn_active_fg        = 0xFF0C210Eu;
    style->btn_close_hover_bg   = 0xFFBA1A1Au;
    style->btn_close_hover_fg   = 0xFFFFFFFFu;
    style->corner_radius_dp     = WM_SSD_DEFAULT_CORNER_RADIUS_DP;
    style->titlebar_h_dp        = WM_SSD_DEFAULT_TITLEBAR_H_DP;
    style->btn_size_dp          = WM_SSD_DEFAULT_BTN_SIZE_DP;
    style->btn_size_compact_dp  = WM_SSD_DEFAULT_BTN_SIZE_COMPACT_DP;
    style->pressed_alpha        = 31u;
    style->dark_shadow          = 0u;
}

void wm_scene_apply_ssd_style(wm_scene_t *scene, const wm_ssd_style_t *style)
{
    if (!scene || !style) {
        return;
    }
    wm_ssd_style_t next = *style;
    if (next.corner_radius_dp > 32u) {
        next.corner_radius_dp = 32u;
    }
    if (next.titlebar_h_dp == 0u) {
        next.titlebar_h_dp = WM_SSD_DEFAULT_TITLEBAR_H_DP;
    }
    if (next.btn_size_dp == 0u) {
        next.btn_size_dp = WM_SSD_DEFAULT_BTN_SIZE_DP;
    }
    if (next.btn_size_compact_dp == 0u) {
        next.btn_size_compact_dp = WM_SSD_DEFAULT_BTN_SIZE_COMPACT_DP;
    }
    if (next.pressed_alpha > 255u) {
        next.pressed_alpha = 255u;
    }
    next.dark_shadow = next.dark_shadow ? 1u : 0u;

    bool geom_changed =
        (scene->ssd_style.corner_radius_dp    != next.corner_radius_dp) ||
        (scene->ssd_style.titlebar_h_dp       != next.titlebar_h_dp) ||
        (scene->ssd_style.btn_size_dp         != next.btn_size_dp) ||
        (scene->ssd_style.btn_size_compact_dp != next.btn_size_compact_dp);

    scene->ssd_style = next;
    if (geom_changed) {
        for (uint32_t i = 0; i < WM_MAX_WINDOWS; ++i) {
            if (scene->windows[i].in_use) {
                wm_scene_refresh_window_ssd(scene, &scene->windows[i]);
            }
        }
        wm_scene_relayout(scene);
    }
    wm_scene_damage_screen(scene, (wm_irect_t){0, 0, scene->screen_w, scene->screen_h});
}

void wm_scene_refresh_window_ssd(const wm_scene_t *scene, wm_window_t *win)
{
    if (!win) {
        return;
    }
    memset(&win->ssd, 0, sizeof(win->ssd));
    if ((win->flags & WM_SURFACE_FLAG_DECORATED) == 0u ||
        win->mode == WM_WIN_MODE_FULLSCREEN) {
        return;
    }
    wm_form_factor_t ff = scene ? scene->form_factor : WM_FORM_DESKTOP;
    if (ff == WM_FORM_MOBILE && win->layer == WM_LAYER_NORMAL && !win->fixed_size) {
        return;
    }
    uint32_t scale = wm_scale_clamp_pct(scene ? scene->scale_pct : 100u);
    int32_t titlebar_h_dp = scene ? (int32_t)scene->ssd_style.titlebar_h_dp
                                  : (int32_t)WM_SSD_DEFAULT_TITLEBAR_H_DP;
    int32_t radius_dp = scene ? (int32_t)scene->ssd_style.corner_radius_dp
                              : (int32_t)WM_SSD_DEFAULT_CORNER_RADIUS_DP;
    int32_t btn_dp = scene ? (int32_t)scene->ssd_style.btn_size_dp
                           : (int32_t)WM_SSD_DEFAULT_BTN_SIZE_DP;
    int32_t btn_compact_dp = scene ? (int32_t)scene->ssd_style.btn_size_compact_dp
                                   : (int32_t)WM_SSD_DEFAULT_BTN_SIZE_COMPACT_DP;

    win->ssd.border_px = wm_scale_hairline_px(scale);
    win->ssd.title_h_px = wm_scale_dp_to_px(titlebar_h_dp, scale);
    if (ff == WM_FORM_COMPACT && win->layer == WM_LAYER_NORMAL && !win->fixed_size) {
        win->ssd.radius_px = wm_scale_dp_to_px(radius_dp, scale);
        win->ssd.btn_size_px = wm_scale_dp_to_px(btn_compact_dp, scale);
        win->ssd.btn_gap_px = wm_scale_dp_to_px(6, scale);
        win->ssd.btn_pad_r_px = wm_scale_dp_to_px(10, scale);
        win->ssd.resize_grip_px = 0;
        return;
    }
    win->ssd.radius_px = (win->mode == WM_WIN_MODE_FLOATING)
                             ? wm_scale_dp_to_px(radius_dp, scale)
                             : 0;
    win->ssd.btn_size_px = wm_scale_dp_to_px(btn_dp, scale);
    win->ssd.btn_gap_px = wm_scale_dp_to_px(6, scale);
    win->ssd.btn_pad_r_px = wm_scale_dp_to_px(10, scale);
    if ((win->flags & WM_SURFACE_FLAG_RESIZABLE) != 0u &&
        !win->fixed_size &&
        win->mode == WM_WIN_MODE_FLOATING) {
        win->ssd.resize_grip_px = wm_scale_dp_to_px(14, scale);
    }
}

wm_irect_t wm_window_frame_rect(const wm_window_t *win)
{
    if (!win || !win->in_use) {
        return (wm_irect_t){0, 0, 0, 0};
    }
    if (win->ssd.title_h_px > 0 || win->ssd.border_px > 0) {
        return (wm_irect_t){
            .x = win->frame_x,
            .y = win->frame_y,
            .w = (int32_t)win->content_w + 2 * win->ssd.border_px,
            .h = (int32_t)win->content_h + win->ssd.title_h_px + win->ssd.border_px,
        };
    }
    return (wm_irect_t){
        .x = win->frame_x,
        .y = win->frame_y,
        .w = (int32_t)win->content_w,
        .h = (int32_t)win->content_h,
    };
}

wm_irect_t wm_window_content_rect(const wm_window_t *win)
{
    if (!win || !win->in_use) {
        return (wm_irect_t){0, 0, 0, 0};
    }
    if (win->ssd.title_h_px > 0 || win->ssd.border_px > 0) {
        return (wm_irect_t){
            .x = win->frame_x + win->ssd.border_px,
            .y = win->frame_y + win->ssd.title_h_px,
            .w = (int32_t)win->content_w,
            .h = (int32_t)win->content_h,
        };
    }
    return (wm_irect_t){
        .x = win->frame_x,
        .y = win->frame_y,
        .w = (int32_t)win->content_w,
        .h = (int32_t)win->content_h,
    };
}

wm_irect_t wm_window_titlebar_rect(const wm_window_t *win)
{
    if (!win || !win->in_use || win->ssd.title_h_px <= 0) {
        return (wm_irect_t){0, 0, 0, 0};
    }
    wm_irect_t fr = wm_window_frame_rect(win);
    return (wm_irect_t){
        .x = fr.x,
        .y = fr.y,
        .w = fr.w,
        .h = win->ssd.title_h_px,
    };
}

wm_irect_t wm_window_close_btn_rect(const wm_window_t *win)
{
    if (!win || !win->in_use || win->ssd.title_h_px <= 0 || win->ssd.btn_size_px <= 0) {
        return (wm_irect_t){0, 0, 0, 0};
    }
    wm_irect_t fr = wm_window_frame_rect(win);
    int32_t btn = win->ssd.btn_size_px;
    int32_t by = fr.y + (win->ssd.title_h_px - btn) / 2;
    int32_t bx = fr.x + fr.w - win->ssd.border_px - win->ssd.btn_pad_r_px - btn;
    if (bx < fr.x + win->ssd.border_px) {
        return (wm_irect_t){0, 0, 0, 0};
    }
    return (wm_irect_t){ .x = bx, .y = by, .w = btn, .h = btn };
}

wm_irect_t wm_window_max_btn_rect(const wm_window_t *win)
{
    wm_irect_t cb = wm_window_close_btn_rect(win);
    if (!wm_irect_valid(cb)) {
        return (wm_irect_t){0, 0, 0, 0};
    }
    wm_irect_t fr = wm_window_frame_rect(win);
    int32_t bx = cb.x - win->ssd.btn_gap_px - cb.w;
    if (bx < fr.x + win->ssd.border_px) {
        return (wm_irect_t){0, 0, 0, 0};
    }
    return (wm_irect_t){ .x = bx, .y = cb.y, .w = cb.w, .h = cb.h };
}

wm_irect_t wm_window_min_btn_rect(const wm_window_t *win)
{
    wm_irect_t mb = wm_window_max_btn_rect(win);
    if (!wm_irect_valid(mb)) {
        return (wm_irect_t){0, 0, 0, 0};
    }
    wm_irect_t fr = wm_window_frame_rect(win);
    int32_t bx = mb.x - win->ssd.btn_gap_px - mb.w;
    if (bx < fr.x + win->ssd.border_px) {
        return (wm_irect_t){0, 0, 0, 0};
    }
    return (wm_irect_t){ .x = bx, .y = mb.y, .w = mb.w, .h = mb.h };
}

static wm_irect_t window_btn_rect_for_zone(const wm_window_t *win, wm_hit_zone_t zone)
{
    if (zone == WM_HIT_CLOSE_BTN) return wm_window_close_btn_rect(win);
    if (zone == WM_HIT_MAX_BTN)   return wm_window_max_btn_rect(win);
    if (zone == WM_HIT_MIN_BTN)   return wm_window_min_btn_rect(win);
    return (wm_irect_t){0, 0, 0, 0};
}

gfx_elevation_t wm_scene_window_elevation(const wm_scene_t *scene, const wm_window_t *win)
{
    if (!scene || !win || !win->in_use ||
        (win->flags & WM_SURFACE_FLAG_DECORATED) == 0u ||
        win->layer != WM_LAYER_NORMAL ||
        win->mode == WM_WIN_MODE_FULLSCREEN) {
        return GFX_ELEVATION_0;
    }
    if (scene->form_factor == WM_FORM_DESKTOP) {
        if (win->mode != WM_WIN_MODE_FLOATING) {
            return GFX_ELEVATION_0;
        }
        return (scene->focused_win == win->handle) ? GFX_ELEVATION_2 : GFX_ELEVATION_1;
    }
    if (scene->form_factor == WM_FORM_COMPACT) {
        return (scene->focused_win == win->handle) ? GFX_ELEVATION_1 : GFX_ELEVATION_0;
    }
    return GFX_ELEVATION_0;
}

static bool window_clips_to_work_area(const wm_window_t *win)
{
    if (!win || win->layer != WM_LAYER_NORMAL ||
        win->mode == WM_WIN_MODE_FULLSCREEN) {
        return false;
    }
    /* Floating decorated app windows can extend beneath translucent/pill
     * WM_LAYER_TOP chrome; fixed-size, undecorated, maximized, and tiled
     * surfaces stay clipped to work_area. */
    if (win->mode == WM_WIN_MODE_FLOATING &&
        !win->fixed_size &&
        (win->flags & WM_SURFACE_FLAG_DECORATED) != 0u) {
        return false;
    }
    return true;
}

wm_irect_t wm_window_shadow_bounds(const wm_scene_t *scene, const wm_window_t *win)
{
    if (!scene || !win || !win->in_use) {
        return (wm_irect_t){0, 0, 0, 0};
    }
    gfx_elevation_t elev = wm_scene_window_elevation(scene, win);
    if (elev == GFX_ELEVATION_0) {
        return wm_scene_visible_frame(scene, win);
    }
    int32_t spread = (elev == GFX_ELEVATION_2) ? 14 : 6;
    int32_t dy = (elev == GFX_ELEVATION_2) ? 6 : 2;
    wm_irect_t fr = wm_window_frame_rect(win);
    wm_irect_t expanded = {
        .x = fr.x - spread,
        .y = fr.y - spread,
        .w = fr.w + 2 * spread,
        .h = fr.h + 2 * spread + dy,
    };
    wm_irect_t bounds = {0, 0, scene->screen_w, scene->screen_h};
    if (window_clips_to_work_area(win)) {
        bounds = wm_scene_work_area(scene);
    }
    wm_irect_t out;
    if (!wm_irect_intersect(expanded, bounds, &out)) {
        return (wm_irect_t){0, 0, 0, 0};
    }
    return out;
}

wm_irect_t wm_window_opaque_rect(const wm_scene_t *scene, const wm_window_t *win)
{
    if (!win || win->layer == WM_LAYER_TOP || win->layer == WM_LAYER_OVERLAY) {
        return (wm_irect_t){0, 0, 0, 0};
    }
    wm_irect_t vf = wm_scene_visible_frame(scene, win);
    if (!wm_irect_valid(vf) || win->ssd.radius_px <= 0) {
        return vf;
    }
    int32_t r = win->ssd.radius_px;
    if (vf.h <= 2 * r) {
        return (wm_irect_t){0, 0, 0, 0};
    }
    return (wm_irect_t){
        .x = vf.x,
        .y = vf.y + r,
        .w = vf.w,
        .h = vf.h - 2 * r,
    };
}

wm_irect_t wm_window_resize_grip_rect(const wm_window_t *win)
{
    if (!win || !win->in_use || win->ssd.resize_grip_px <= 0) {
        return (wm_irect_t){0, 0, 0, 0};
    }
    wm_irect_t fr = wm_window_frame_rect(win);
    int32_t grip = win->ssd.resize_grip_px;
    return (wm_irect_t){
        .x = fr.x + fr.w - grip,
        .y = fr.y + fr.h - grip,
        .w = grip,
        .h = grip,
    };
}

wm_irect_t wm_scene_visible_frame(const wm_scene_t *scene, const wm_window_t *win)
{
    if (!scene || !win || !win->in_use) {
        return (wm_irect_t){0, 0, 0, 0};
    }
    wm_irect_t fr = wm_window_frame_rect(win);
    wm_irect_t bounds = {
        .x = 0, .y = 0, .w = scene->screen_w, .h = scene->screen_h,
    };
    if (window_clips_to_work_area(win)) {
        bounds = wm_scene_work_area(scene);
    }
    wm_irect_t out;
    if (!wm_irect_intersect(fr, bounds, &out)) {
        return (wm_irect_t){0, 0, 0, 0};
    }
    return out;
}

static wm_window_t *alloc_window_slot(wm_scene_t *scene, uint32_t client_idx,
                                      uint32_t surface_id, uint32_t width,
                                      uint32_t height, uint32_t flags,
                                      uint32_t layer, uint32_t exclusive_zone,
                                      bool passive, const char *title,
                                      uint32_t anchor, uint32_t margin_top,
                                      uint32_t margin_left, uint32_t margin_bottom,
                                      uint32_t margin_right, uint32_t zone_edge,
                                      uint32_t keyboard_interactivity,
                                      bool fixed_size)
{
    uint32_t slot = WM_MAX_WINDOWS;
    for (uint32_t i = 0; i < WM_MAX_WINDOWS; ++i) {
        if (!scene->windows[i].in_use) {
            slot = i;
            break;
        }
    }
    if (slot == WM_MAX_WINDOWS) {
        return NULL;
    }

    wm_window_t *w = &scene->windows[slot];
    memset(w, 0, sizeof(*w));
    w->in_use = true;
    w->mapped = false;
    w->handle = slot + 1u;
    w->client_idx = client_idx;
    w->surface_id = surface_id;
    w->flags = flags;
    w->layer = layer;
    w->exclusive_zone = exclusive_zone;
    w->anchor = anchor;
    w->margin_top = margin_top;
    w->margin_left = margin_left;
    w->margin_bottom = margin_bottom;
    w->margin_right = margin_right;
    w->zone_edge = zone_edge;
    w->keyboard_interactivity = keyboard_interactivity;
    w->passive = passive;
    w->fixed_size = fixed_size;
    w->content_w = width;
    w->content_h = height;
    w->mode = WM_WIN_MODE_FLOATING;
    w->pre_fullscreen_mode = WM_WIN_MODE_FLOATING;
    wm_scene_refresh_window_ssd(scene, w);

    if (fixed_size) {
        /* v2 anchored placement uses screen coordinates; unanchored axes
         * fall back to the layer's classic placement inside the work area. */
        wm_irect_t wa = wm_scene_work_area(scene);
        bool ax = (anchor & (WM_LAYER_ANCHOR_LEFT | WM_LAYER_ANCHOR_RIGHT)) != 0u;
        bool ay = (anchor & (WM_LAYER_ANCHOR_TOP | WM_LAYER_ANCHOR_BOTTOM)) != 0u;
        int32_t x = 0;
        int32_t y = 0;
        if (layer != WM_LAYER_BACKGROUND) {
            if (ax) {
                if ((anchor & WM_LAYER_ANCHOR_LEFT) != 0u) {
                    x = (int32_t)margin_left;
                } else {
                    x = scene->screen_w - (int32_t)width - (int32_t)margin_right;
                }
            } else if (layer == WM_LAYER_OVERLAY) {
                x = (scene->screen_w - (int32_t)width) / 2;
            } else if (layer == WM_LAYER_NORMAL) {
                int32_t max_x = wa.x + wa.w - WM_TITLE_KEEP_VISIBLE;
                if (max_x < wa.x) max_x = wa.x;
                int32_t raw_x = wa.x + 40 +
                                (int32_t)((scene->cascade_idx % 8u) * 28u);
                x = clamp_i32(raw_x, wa.x, max_x);
            } else {
                x = 0;
            }
            if (ay) {
                if ((anchor & WM_LAYER_ANCHOR_TOP) != 0u) {
                    y = (int32_t)margin_top;
                } else {
                    y = scene->screen_h - (int32_t)height - (int32_t)margin_bottom;
                }
            } else if (layer == WM_LAYER_OVERLAY) {
                y = (scene->screen_h - (int32_t)height) / 2;
            } else if (layer == WM_LAYER_NORMAL) {
                int32_t title_h = w->ssd.title_h_px > 0 ? w->ssd.title_h_px : WM_SSD_TITLE_H;
                int32_t max_y = wa.y + wa.h - title_h;
                if (max_y < wa.y) max_y = wa.y;
                int32_t raw_y = wa.y + 40 +
                                (int32_t)((scene->cascade_idx % 8u) * 24u);
                y = clamp_i32(raw_y, wa.y, max_y);
            } else {
                y = 0;
            }
            if (layer == WM_LAYER_NORMAL && (!ax || !ay)) {
                scene->cascade_idx++;
            }
        }
        w->frame_x = x;
        w->frame_y = y;
    } else if (layer == WM_LAYER_BACKGROUND || layer == WM_LAYER_TOP) {
        w->frame_x = 0;
        w->frame_y = 0;
    } else if (layer == WM_LAYER_OVERLAY) {
        w->frame_x = (scene->screen_w - (int32_t)width) / 2;
        w->frame_y = (scene->screen_h - (int32_t)height) / 2;
    } else {
        wm_irect_t wa = wm_scene_work_area(scene);
        int32_t max_x = wa.x + wa.w - WM_TITLE_KEEP_VISIBLE;
        if (max_x < wa.x) max_x = wa.x;
        int32_t title_h = w->ssd.title_h_px > 0 ? w->ssd.title_h_px : WM_SSD_TITLE_H;
        int32_t max_y = wa.y + wa.h - title_h;
        if (max_y < wa.y) max_y = wa.y;
        int32_t raw_x = wa.x + 40 + (int32_t)((scene->cascade_idx % 8u) * 28u);
        int32_t raw_y = wa.y + 40 + (int32_t)((scene->cascade_idx % 8u) * 24u);
        scene->cascade_idx++;
        w->frame_x = clamp_i32(raw_x, wa.x, max_x);
        w->frame_y = clamp_i32(raw_y, wa.y, max_y);
    }

    if (title && title[0] != '\0') {
        size_t len = strlen(title);
        if (len >= WM_TITLE_MAX) {
            len = WM_TITLE_MAX - 1u;
        }
        memcpy(w->title, title, len);
        w->title[len] = '\0';
    }

    bool legacy_desktop = (layer == WM_LAYER_BACKGROUND && !passive);
    insert_z_order(scene, w, legacy_desktop);
    return w;
}

wm_window_t *wm_scene_create_window(wm_scene_t *scene, uint32_t client_idx,
                                    uint32_t surface_id, uint32_t width,
                                    uint32_t height, uint32_t flags,
                                    const char *title)
{
    if (!scene || surface_id == 0 || width == 0 || height == 0) {
        return NULL;
    }
    uint32_t layer = ((flags & WM_SURFACE_FLAG_BACKGROUND) != 0u)
                         ? WM_LAYER_BACKGROUND
                         : WM_LAYER_NORMAL;
    return alloc_window_slot(scene, client_idx, surface_id, width, height,
                             flags, layer, 0u, false, title,
                             0u, 0u, 0u, 0u, 0u, 0u, 0u, false);
}

wm_window_t *wm_scene_create_layer_window(wm_scene_t *scene, uint32_t client_idx,
                                          const wm_req_create_layer_surface_t *req)
{
    if (!scene || !req || req->surface_id == 0 || req->width == 0 || req->height == 0) {
        return NULL;
    }
    if (req->exclusive_zone > 0u) {
        if (req->layer != WM_LAYER_TOP) {
            return NULL;
        }
        scene_insets_t ins;
        scene_collect_insets(scene, false, &ins);
        if (scene_zone_edge_in_use(scene, WM_LAYER_ANCHOR_TOP)) {
            return NULL;
        }
        scene_insets_add(&ins, WM_LAYER_ANCHOR_TOP, req->exclusive_zone);
        if (scene_insets_fit(&ins, (uint32_t)scene->screen_w,
                             (uint32_t)scene->screen_h) != 0) {
            return NULL;
        }
    }
    bool passive = (req->layer == WM_LAYER_BACKGROUND);
    return alloc_window_slot(scene, client_idx, req->surface_id,
                             req->width, req->height, req->flags,
                             req->layer, req->exclusive_zone, passive,
                             req->title, 0u, 0u, 0u, 0u, 0u, 0u, 0u, false);
}

int wm_scene_validate_layer_v1(const wm_scene_t *scene,
                               const wm_req_create_layer_surface_t *req)
{
    if (!scene || !req) {
        return -1;
    }
    if (req->exclusive_zone == 0u) {
        return 0;
    }
    if (req->layer != WM_LAYER_TOP) {
        return -1;
    }
    scene_insets_t ins;
    scene_collect_insets(scene, false, &ins);
    if (scene_zone_edge_in_use(scene, WM_LAYER_ANCHOR_TOP)) {
        return -1;
    }
    scene_insets_add(&ins, WM_LAYER_ANCHOR_TOP, req->exclusive_zone);
    return scene_insets_fit(&ins, (uint32_t)scene->screen_w,
                            (uint32_t)scene->screen_h);
}

int wm_scene_validate_layer_v2(const wm_scene_t *scene,
                               const wm_req_create_layer_surface_v2_t *req)
{
    if (!scene || !req) {
        return -1;
    }
    if (wm_proto_validate_layer_v2(req, (uint32_t)scene->screen_w,
                                   (uint32_t)scene->screen_h) != 0) {
        return -1;
    }
    scene_insets_t ins;
    scene_collect_insets(scene, false, &ins);
    if (req->exclusive_zone > 0u) {
        uint32_t edge = req->zone_edge;
        if (edge == 0u || scene_zone_edge_in_use(scene, edge)) {
            return -1;
        }
        scene_insets_add(&ins, edge, req->exclusive_zone);
    }
    if (scene_insets_fit(&ins, (uint32_t)scene->screen_w,
                         (uint32_t)scene->screen_h) != 0) {
        return -1;
    }
    return 0;
}

wm_window_t *wm_scene_create_layer_window_v2(wm_scene_t *scene, uint32_t client_idx,
                                             const wm_req_create_layer_surface_v2_t *req)
{
    if (!scene || !req) {
        return NULL;
    }
    if (wm_scene_validate_layer_v2(scene, req) != 0) {
        return NULL;
    }
    bool passive = (req->layer == WM_LAYER_BACKGROUND);
    wm_window_t *win = alloc_window_slot(scene, client_idx, req->surface_id,
                                         req->width, req->height,
                                         req->flags, req->layer,
                                         req->exclusive_zone, passive,
                                         req->title,
                                         req->anchor, req->margin_top, req->margin_left,
                                         req->margin_bottom, req->margin_right,
                                         req->zone_edge, req->keyboard_interactivity,
                                         true);
    if (win) {
        win->auto_dismiss = (req->layer == WM_LAYER_OVERLAY) &&
                            ((req->flags & WM_SURFACE_FLAG_AUTO_DISMISS) != 0u);
    }
    return win;
}

static wm_win_handle_t top_mapped_window(const wm_scene_t *scene)
{
    /* Phase 1: NORMAL/OVERLAY from top to bottom. */
    for (uint32_t i = scene->z_count; i > 0; --i) {
        wm_win_handle_t h = scene->z_order[i - 1u];
        const wm_window_t *w = wm_scene_get_window_const(scene, h);
        if (w && window_is_focusable(w) &&
            (w->layer == WM_LAYER_NORMAL || w->layer == WM_LAYER_OVERLAY)) {
            return h;
        }
    }
    /* Phase 2: interactive TOP. */
    for (uint32_t i = scene->z_count; i > 0; --i) {
        wm_win_handle_t h = scene->z_order[i - 1u];
        const wm_window_t *w = wm_scene_get_window_const(scene, h);
        if (w && window_is_focusable(w) && w->layer == WM_LAYER_TOP) {
            return h;
        }
    }
    /* Phase 3: legacy active BACKGROUND. */
    for (uint32_t i = scene->z_count; i > 0; --i) {
        wm_win_handle_t h = scene->z_order[i - 1u];
        const wm_window_t *w = wm_scene_get_window_const(scene, h);
        if (w && window_is_focusable(w) && w->layer == WM_LAYER_BACKGROUND) {
            return h;
        }
    }
    return 0;
}

static wm_win_handle_t top_interactive_top(const wm_scene_t *scene)
{
    for (uint32_t i = scene->z_count; i > 0; --i) {
        wm_win_handle_t h = scene->z_order[i - 1u];
        const wm_window_t *w = wm_scene_get_window_const(scene, h);
        if (window_is_interactive_top(w)) {
            return h;
        }
    }
    return 0;
}

void wm_scene_destroy_window(wm_scene_t *scene, wm_win_handle_t h)
{
    wm_window_t *w = wm_scene_get_window(scene, h);
    if (!w) {
        return;
    }

    if (w->mapped) {
        wm_scene_damage_screen(scene, wm_window_shadow_bounds(scene, w));
    }
    if (scene->btn_hover_win == h) {
        scene->btn_hover_win = 0;
        scene->btn_hover_zone = WM_HIT_NONE;
    }
    if (scene->last_title_click_win == h) {
        scene->last_title_click_win = 0;
        scene->last_title_click_ms = 0;
    }
    if (scene->interact_win == h) {
        scene->interact_mode = WM_INTERACT_NONE;
        scene->interact_win = 0;
    }
    if (scene->hovered_win == h) {
        scene->hovered_win = 0;
    }
    revoke_window_grabs(scene, h, false);

    for (uint32_t i = 0; i < scene->z_count; ++i) {
        if (scene->z_order[i] == h) {
            for (uint32_t j = i; j + 1u < scene->z_count; ++j) {
                scene->z_order[j] = scene->z_order[j + 1u];
            }
            scene->z_count--;
            break;
        }
    }

    if (scene->ops.on_window_destroy) {
        scene->ops.on_window_destroy(scene->ops_ctx, w);
    }

    bool was_focused = (scene->focused_win == h);
    bool had_zone = (w->mapped && w->exclusive_zone > 0u);
    memset(w, 0, sizeof(*w));

    if (had_zone) {
        scene_update_work_area(scene);
    }

    if (was_focused) {
        scene->focused_win = 0;
        wm_win_handle_t fallback = top_mapped_window(scene);
        if (fallback != 0) {
            wm_scene_set_focus(scene, fallback);
        }
    }
    if (scene->form_factor != WM_FORM_DESKTOP) {
        wm_scene_relayout(scene);
    } else if (scene->pointer_grab_win == 0 && scene->interact_mode == WM_INTERACT_NONE) {
        sync_hover(scene, scene->ptr_x, scene->ptr_y, scene->ptr_buttons);
    }
    notify_shell_windows_changed(scene);
}

void wm_scene_set_title(wm_scene_t *scene, wm_win_handle_t h, const char *title)
{
    wm_window_t *w = wm_scene_get_window(scene, h);
    if (!w) {
        return;
    }
    memset(w->title, 0, sizeof(w->title));
    if (title && title[0] != '\0') {
        size_t len = strlen(title);
        if (len >= WM_TITLE_MAX) {
            len = WM_TITLE_MAX - 1u;
        }
        memcpy(w->title, title, len);
        w->title[len] = '\0';
    }
    if (w->mapped && (w->flags & WM_SURFACE_FLAG_DECORATED) != 0u) {
        wm_scene_damage_screen(scene, wm_window_titlebar_rect(w));
    }
    if (w->mapped && w->layer == WM_LAYER_NORMAL) {
        notify_shell_windows_changed(scene);
    }
}

int wm_scene_set_app_id(wm_scene_t *scene, wm_win_handle_t h, const char *app_id)
{
    wm_window_t *w = wm_scene_get_window(scene, h);
    if (!w || w->layer != WM_LAYER_NORMAL || !wm_proto_valid_app_id(app_id)) {
        return -1;
    }
    if (strcmp(w->app_id, app_id) == 0) {
        return 0;
    }
    memset(w->app_id, 0, sizeof(w->app_id));
    size_t len = strlen(app_id);
    if (len >= sizeof(w->app_id)) {
        len = sizeof(w->app_id) - 1u;
    }
    memcpy(w->app_id, app_id, len);
    if (w->mapped) {
        notify_shell_windows_changed(scene);
    }
    return 0;
}

int wm_scene_set_input_rect(wm_scene_t *scene, wm_win_handle_t h,
                            bool custom, uint32_t x, uint32_t y,
                            uint32_t w, uint32_t h_px)
{
    wm_window_t *win = wm_scene_get_window(scene, h);
    if (!win) {
        return -1;
    }
    if (win->layer == WM_LAYER_BACKGROUND) {
        return -1;
    }
    if (win->layer == WM_LAYER_NORMAL && (win->flags & WM_SURFACE_FLAG_DECORATED) != 0u) {
        return -1;
    }
    if (!custom) {
        if (x != 0u || y != 0u || w != 0u || h_px != 0u) {
            return -1;
        }
        win->has_input_rect = false;
        memset(&win->input_rect, 0, sizeof(win->input_rect));
    } else {
        if ((uint64_t)x + (uint64_t)w > (uint64_t)win->content_w ||
            (uint64_t)y + (uint64_t)h_px > (uint64_t)win->content_h) {
            return -1;
        }
        win->has_input_rect = true;
        win->input_rect.x = x;
        win->input_rect.y = y;
        win->input_rect.w = w;
        win->input_rect.h = h_px;
    }
    if (win->mapped && scene->pointer_grab_win == 0 &&
        scene->interact_mode == WM_INTERACT_NONE) {
        sync_hover(scene, scene->ptr_x, scene->ptr_y, scene->ptr_buttons);
    }
    return 0;
}

void wm_scene_damage_screen(wm_scene_t *scene, wm_irect_t rect)
{
    if (!scene) {
        return;
    }
    wm_rect_list_push(scene->damage, &scene->damage_count, WM_SCENE_DAMAGE_CAP,
                      rect, scene->screen_w, scene->screen_h);
}

void wm_scene_damage_content(wm_scene_t *scene, wm_win_handle_t h, wm_irect_t local_rect)
{
    const wm_window_t *w = wm_scene_get_window_const(scene, h);
    if (!w || !w->mapped) {
        return;
    }
    wm_irect_t cr = wm_window_content_rect(w);
    wm_irect_t local_bounds = {0, 0, cr.w, cr.h};
    wm_irect_t clipped;
    if (!wm_irect_intersect(local_rect, local_bounds, &clipped)) {
        return;
    }
    clipped.x += cr.x;
    clipped.y += cr.y;
    wm_irect_t vf = wm_scene_visible_frame(scene, w);
    wm_irect_t vis;
    if (!wm_irect_intersect(clipped, vf, &vis)) {
        return;
    }
    wm_scene_damage_screen(scene, vis);
}

void wm_scene_damage_logical(wm_scene_t *scene, wm_irect_t logical_rect)
{
    wm_scene_damage_screen(scene, logical_rect);
}

void wm_scene_damage_buffer(wm_scene_t *scene, wm_win_handle_t h,
                            wm_irect_t buf_rect, uint32_t buf_w, uint32_t buf_h)
{
    const wm_window_t *w = wm_scene_get_window_const(scene, h);
    if (!w || !w->mapped || buf_rect.w <= 0 || buf_rect.h <= 0) {
        return;
    }
    if (buf_w == 0u || buf_h == 0u) {
        wm_scene_damage_content(scene, h, (wm_irect_t){0, 0, (int32_t)w->content_w,
                                                       (int32_t)w->content_h});
        return;
    }
    wm_irect_t local = buf_rect;
    if ((uint32_t)local.w != w->content_w || (uint32_t)local.h != w->content_h) {
        int64_t x0 = ((int64_t)local.x * (int64_t)w->content_w) / (int64_t)buf_w;
        int64_t y0 = ((int64_t)local.y * (int64_t)w->content_h) / (int64_t)buf_h;
        int64_t x1 = (((int64_t)local.x + local.w) * (int64_t)w->content_w +
                      (int64_t)buf_w - 1) / (int64_t)buf_w;
        int64_t y1 = (((int64_t)local.y + local.h) * (int64_t)w->content_h +
                      (int64_t)buf_h - 1) / (int64_t)buf_h;
        local.x = (int32_t)x0;
        local.y = (int32_t)y0;
        local.w = (int32_t)(x1 - x0);
        local.h = (int32_t)(y1 - y0);
    }
    wm_scene_damage_content(scene, h, local);
}

void wm_scene_clear_damage(wm_scene_t *scene)
{
    if (scene) {
        scene->damage_count = 0;
    }
}

void wm_scene_raise(wm_scene_t *scene, wm_win_handle_t h)
{
    wm_window_t *w = wm_scene_get_window(scene, h);
    if (!w || scene->z_count == 0) {
        return;
    }
    if (w->layer != WM_LAYER_NORMAL && w->layer != WM_LAYER_OVERLAY) {
        return;
    }
    int grp = window_stack_group(w);
    uint32_t cur = scene->z_count;
    uint32_t top = 0;
    bool found_grp = false;
    for (uint32_t i = 0; i < scene->z_count; ++i) {
        const wm_window_t *other = wm_scene_get_window_const(scene, scene->z_order[i]);
        if (window_stack_group(other) == grp) {
            if (scene->z_order[i] == h) {
                cur = i;
            }
            top = i;
            found_grp = true;
        }
    }
    if (!found_grp || cur == scene->z_count || cur == top) {
        return;
    }
    for (uint32_t j = cur; j < top; ++j) {
        scene->z_order[j] = scene->z_order[j + 1u];
    }
    scene->z_order[top] = h;
    if (w->mapped) {
        wm_scene_damage_screen(scene, wm_window_shadow_bounds(scene, w));
        if (scene->pointer_grab_win == 0 && scene->interact_mode == WM_INTERACT_NONE) {
            sync_hover(scene, scene->ptr_x, scene->ptr_y, scene->ptr_buttons);
        }
        if (w->layer == WM_LAYER_NORMAL) {
            notify_shell_windows_changed(scene);
        }
    }
}

void wm_scene_set_focus(wm_scene_t *scene, wm_win_handle_t new_win)
{
    if (!scene || scene->focused_win == new_win) {
        return;
    }
    if (new_win != 0) {
        wm_window_t *nw_check = wm_scene_get_window(scene, new_win);
        if (!window_is_focusable(nw_check)) {
            return;
        }
    }
    wm_win_handle_t old_win = scene->focused_win;
    if (old_win != 0) {
        wm_window_t *ow = wm_scene_get_window(scene, old_win);
        if (ow) {
            if (scene->keyboard_grab_win == old_win) {
                scene->keyboard_grab_win = 0;
                emit_grab_for(scene, old_win);
            }
            if (scene->ops.emit_focus) {
                wm_evt_focus_t evt = {.focused = 0, .reserved = 0};
                scene->ops.emit_focus(scene->ops_ctx, ow, &evt);
            }
            if (ow->mapped && (ow->flags & WM_SURFACE_FLAG_DECORATED) != 0u) {
                wm_scene_damage_screen(scene, wm_window_shadow_bounds(scene, ow));
            }
        }
    }

    scene->focused_win = new_win;
    if (new_win != 0) {
        wm_window_t *nw = wm_scene_get_window(scene, new_win);
        if (nw) {
            if (scene->ops.emit_focus) {
                wm_evt_focus_t evt = {.focused = 1, .reserved = 0};
                scene->ops.emit_focus(scene->ops_ctx, nw, &evt);
            }
            if (nw->mapped && (nw->flags & WM_SURFACE_FLAG_DECORATED) != 0u) {
                wm_scene_damage_screen(scene, wm_window_shadow_bounds(scene, nw));
            }
        } else {
            scene->focused_win = 0;
        }
    }
    if (scene->form_factor != WM_FORM_DESKTOP && new_win != 0) {
        const wm_window_t *fw = wm_scene_get_window_const(scene, new_win);
        if (window_is_managed_normal(fw)) {
            wm_scene_relayout(scene);
        }
    }
    notify_shell_windows_changed(scene);
}

void wm_scene_mark_mapped(wm_scene_t *scene, wm_win_handle_t h)
{
    wm_window_t *w = wm_scene_get_window(scene, h);
    if (!w || w->mapped) {
        return;
    }
    w->mapped = true;
    if (w->exclusive_zone > 0u) {
        scene_update_work_area(scene);
    } else {
        wm_scene_damage_screen(scene, wm_window_shadow_bounds(scene, w));
    }
    if (scene->interact_mode == WM_INTERACT_NONE && scene->keyboard_grab_win == 0) {
        wm_scene_raise(scene, h);
        if (window_is_focusable(w)) {
            bool take_focus = true;
            if (w->layer == WM_LAYER_TOP) {
                if (w->keyboard_interactivity == WM_KEYBOARD_EXCLUSIVE) {
                    take_focus = true;
                } else if (w->keyboard_interactivity == WM_KEYBOARD_ON_DEMAND) {
                    take_focus = (scene->focused_win == 0);
                    if (!take_focus) {
                        const wm_window_t *fw =
                            wm_scene_get_window_const(scene, scene->focused_win);
                        if (fw && fw->layer == WM_LAYER_TOP) {
                            take_focus = true;
                        }
                    }
                } else {
                    take_focus = false;
                }
            } else if (w->layer == WM_LAYER_BACKGROUND && !w->passive) {
                take_focus = (scene->focused_win == 0);
            }
            if (take_focus) {
                wm_scene_set_focus(scene, h);
            }
        }
    }
    if (scene->form_factor != WM_FORM_DESKTOP && window_is_managed_normal(w)) {
        wm_scene_relayout(scene);
    } else if (scene->pointer_grab_win == 0 && scene->interact_mode == WM_INTERACT_NONE) {
        sync_hover(scene, scene->ptr_x, scene->ptr_y, scene->ptr_buttons);
    }
    if (w->layer == WM_LAYER_NORMAL) {
        notify_shell_windows_changed(scene);
    }
}

void wm_scene_apply_commit_size(wm_scene_t *scene, wm_win_handle_t h,
                                uint32_t new_w, uint32_t new_h)
{
    wm_window_t *w = wm_scene_get_window(scene, h);
    if (!w || w->fixed_size ||
        (w->content_w == new_w && w->content_h == new_h)) {
        return;
    }
    if (w->mapped) {
        wm_scene_damage_screen(scene, wm_window_shadow_bounds(scene, w));
    }
    w->content_w = new_w;
    w->content_h = new_h;
    if (w->has_input_rect) {
        if (w->input_rect.x >= new_w || w->input_rect.y >= new_h) {
            w->input_rect.x = 0u;
            w->input_rect.y = 0u;
            w->input_rect.w = 0u;
            w->input_rect.h = 0u;
        } else {
            uint32_t max_w = new_w - w->input_rect.x;
            uint32_t max_h = new_h - w->input_rect.y;
            if (w->input_rect.w > max_w) {
                w->input_rect.w = max_w;
            }
            if (w->input_rect.h > max_h) {
                w->input_rect.h = max_h;
            }
        }
    }
    if (w->mapped) {
        wm_scene_damage_screen(scene, wm_window_shadow_bounds(scene, w));
        if (scene->pointer_grab_win == 0 && scene->interact_mode == WM_INTERACT_NONE) {
            sync_hover(scene, scene->ptr_x, scene->ptr_y, scene->ptr_buttons);
        }
        if (w->layer == WM_LAYER_NORMAL) {
            notify_shell_windows_changed(scene);
        }
    }
}

static uint32_t mode_state_flag(wm_win_mode_t mode)
{
    switch (mode) {
    case WM_WIN_MODE_MAXIMIZED:
        return WM_STATE_MAXIMIZED;
    case WM_WIN_MODE_FULLSCREEN:
        return WM_STATE_FULLSCREEN;
    case WM_WIN_MODE_TILED_LEFT:
        return WM_STATE_TILED_LEFT;
    case WM_WIN_MODE_TILED_RIGHT:
        return WM_STATE_TILED_RIGHT;
    default:
        return 0u;
    }
}

static uint32_t safe_content_dim(int32_t avail_px, int32_t chrome_px, uint32_t min_dim)
{
    int32_t avail = avail_px - chrome_px;
    if (avail < 1) {
        return 1u;
    }
    if ((uint32_t)avail > WM_MAX_SURFACE_DIM) {
        return WM_MAX_SURFACE_DIM;
    }
    if ((uint32_t)avail < min_dim) {
        return (uint32_t)avail;
    }
    return (uint32_t)avail;
}

static void reposition_z_order(wm_scene_t *scene, wm_window_t *w, bool at_group_bottom)
{
    if (!scene || !w) {
        return;
    }
    bool found = false;
    for (uint32_t i = 0; i < scene->z_count; ++i) {
        if (scene->z_order[i] == w->handle) {
            for (uint32_t j = i; j + 1u < scene->z_count; ++j) {
                scene->z_order[j] = scene->z_order[j + 1u];
            }
            scene->z_count--;
            found = true;
            break;
        }
    }
    if (found) {
        insert_z_order(scene, w, at_group_bottom);
    }
}

static void emit_mode_configure(wm_scene_t *scene, wm_window_t *w,
                                uint32_t target_w, uint32_t target_h)
{
    if (!scene || !w) {
        return;
    }
    w->pending_cfg_serial = next_nonzero_serial(scene);
    if (!scene->ops.emit_configure) {
        return;
    }
    uint32_t flags = mode_state_flag(w->mode);
    if (scene->focused_win == w->handle) {
        flags |= WM_STATE_ACTIVATED;
    }
    wm_evt_configure_t cfg = {
        .serial = w->pending_cfg_serial,
        .width = target_w,
        .height = target_h,
        .state_flags = flags,
        .reserved0 = 0,
        .reserved1 = 0,
    };
    scene->ops.emit_configure(scene->ops_ctx, w, &cfg);
}

static void apply_window_mode_layout(wm_scene_t *scene, wm_window_t *w, bool force_configure)
{
    if (!scene || !w || !w->in_use || w->layer != WM_LAYER_NORMAL) {
        return;
    }
    wm_scene_refresh_window_ssd(scene, w);
    wm_irect_t wa = wm_scene_work_area(scene);
    int32_t border = w->ssd.border_px;
    int32_t title_h = w->ssd.title_h_px;
    uint32_t target_w = w->content_w;
    uint32_t target_h = w->content_h;

    switch (w->mode) {
    case WM_WIN_MODE_FLOATING:
        if (w->saved_floating.valid) {
            w->frame_x = w->saved_floating.frame_x;
            w->frame_y = w->saved_floating.frame_y;
            target_w = w->saved_floating.content_w;
            target_h = w->saved_floating.content_h;
        } else {
            int32_t def_w = (wa.w * 7) / 10;
            int32_t def_h = (wa.h * 7) / 10;
            target_w = safe_content_dim(def_w, 2 * border, (uint32_t)WM_MIN_CONTENT_W);
            target_h = safe_content_dim(def_h, title_h + border, (uint32_t)WM_MIN_CONTENT_H);
            w->frame_x = wa.x + (wa.w - ((int32_t)target_w + 2 * border)) / 2;
            w->frame_y = wa.y + (wa.h - ((int32_t)target_h + title_h + border)) / 2;
        }
        scene_clamp_normal(scene, w);
        break;
    case WM_WIN_MODE_MAXIMIZED:
        w->frame_x = wa.x;
        w->frame_y = wa.y;
        target_w = safe_content_dim(wa.w, 2 * border, (uint32_t)WM_MIN_CONTENT_W);
        target_h = safe_content_dim(wa.h, title_h + border, (uint32_t)WM_MIN_CONTENT_H);
        break;
    case WM_WIN_MODE_TILED_LEFT: {
        int32_t half_w = wa.w / 2;
        w->frame_x = wa.x;
        w->frame_y = wa.y;
        target_w = safe_content_dim(half_w, 2 * border, (uint32_t)WM_MIN_CONTENT_W);
        target_h = safe_content_dim(wa.h, title_h + border, (uint32_t)WM_MIN_CONTENT_H);
        break;
    }
    case WM_WIN_MODE_TILED_RIGHT: {
        int32_t half_w = wa.w / 2;
        int32_t right_w = wa.w - half_w;
        w->frame_x = wa.x + half_w;
        w->frame_y = wa.y;
        target_w = safe_content_dim(right_w, 2 * border, (uint32_t)WM_MIN_CONTENT_W);
        target_h = safe_content_dim(wa.h, title_h + border, (uint32_t)WM_MIN_CONTENT_H);
        break;
    }
    case WM_WIN_MODE_FULLSCREEN:
        w->frame_x = 0;
        w->frame_y = 0;
        target_w = safe_content_dim(scene->screen_w, 0, 1u);
        target_h = safe_content_dim(scene->screen_h, 0, 1u);
        break;
    default:
        break;
    }

    if (force_configure || target_w != w->content_w || target_h != w->content_h) {
        emit_mode_configure(scene, w, target_w, target_h);
    }
}

static void sync_compact_slots(wm_scene_t *scene)
{
    if (!scene) {
        return;
    }
    for (int i = 0; i < 2; ++i) {
        if (scene->compact_slots[i] != 0) {
            const wm_window_t *w = wm_scene_get_window_const(scene, scene->compact_slots[i]);
            if (!window_is_managed_normal(w)) {
                scene->compact_slots[i] = 0;
            }
        }
    }
    if (scene->compact_slots[0] == 0 && scene->compact_slots[1] != 0) {
        scene->compact_slots[0] = scene->compact_slots[1];
        scene->compact_slots[1] = 0;
    }
    if (scene->compact_slots[0] != 0 &&
        scene->compact_slots[0] == scene->compact_slots[1]) {
        scene->compact_slots[1] = 0;
    }

    /* Ensure focused managed NORMAL window is in a slot */
    const wm_window_t *fw = wm_scene_get_window_const(scene, scene->focused_win);
    if (window_is_managed_normal(fw)) {
        if (scene->compact_slots[0] != fw->handle &&
            scene->compact_slots[1] != fw->handle) {
            if (!scene->compact_split) {
                scene->compact_slots[0] = fw->handle;
                scene->compact_slots[1] = 0;
            } else if (scene->compact_slots[0] == 0) {
                scene->compact_slots[0] = fw->handle;
            } else if (scene->compact_slots[1] == 0) {
                scene->compact_slots[1] = fw->handle;
            } else {
                scene->compact_slots[1] = fw->handle;
            }
        }
    }

    /* Fill remaining empty slot(s) from top-most visible managed NORMAL windows */
    if (scene->compact_slots[0] == 0) {
        scene->compact_slots[0] = top_managed_normal(scene);
    }
    if (scene->compact_split && scene->compact_slots[0] != 0 && scene->compact_slots[1] == 0) {
        for (uint32_t i = scene->z_count; i > 0; --i) {
            wm_win_handle_t h = scene->z_order[i - 1u];
            if (h == scene->compact_slots[0]) {
                continue;
            }
            const wm_window_t *w = wm_scene_get_window_const(scene, h);
            if (window_is_managed_normal(w)) {
                scene->compact_slots[1] = h;
                break;
            }
        }
    }
    if (!scene->compact_split) {
        scene->compact_slots[1] = 0;
    }
}

static void layout_window_in_rect(wm_scene_t *scene, wm_window_t *w,
                                  int32_t rx, int32_t ry,
                                  int32_t rw, int32_t rh,
                                  bool force_configure)
{
    if (!scene || !w || w->fixed_size) {
        return;
    }
    w->frame_x = rx;
    w->frame_y = ry;
    uint32_t target_w = safe_content_dim(rw, 2 * w->ssd.border_px, (uint32_t)WM_MIN_CONTENT_W);
    uint32_t target_h = safe_content_dim(rh, w->ssd.title_h_px + w->ssd.border_px, (uint32_t)WM_MIN_CONTENT_H);
    if (force_configure || target_w != w->content_w || target_h != w->content_h) {
        emit_mode_configure(scene, w, target_w, target_h);
    }
}

void wm_scene_relayout(wm_scene_t *scene)
{
    if (!scene) {
        return;
    }
    if (!scene->form_factor_override) {
        scene->form_factor = wm_scene_detect_form_factor(scene->screen_w, scene->scale_pct);
    } else {
        scene->form_factor = scene->form_factor_override_val;
    }

    for (uint32_t i = 0; i < WM_MAX_WINDOWS; ++i) {
        wm_window_t *w = &scene->windows[i];
        if (w->in_use && w->layer == WM_LAYER_NORMAL) {
            wm_scene_refresh_window_ssd(scene, w);
        }
    }

    if (scene->interact_mode != WM_INTERACT_NONE) {
        scene->interact_mode = WM_INTERACT_NONE;
        scene->interact_win = 0;
        scene->resize_changed = false;
    }

    wm_irect_t wa = wm_scene_work_area(scene);
    uint32_t scale = wm_scale_clamp_pct(scene->scale_pct);

    if (scene->form_factor == WM_FORM_DESKTOP) {
        for (uint32_t i = 0; i < WM_MAX_WINDOWS; ++i) {
            wm_window_t *w = &scene->windows[i];
            if (!w->in_use || w->layer != WM_LAYER_NORMAL) {
                continue;
            }
            if (w->mode == WM_WIN_MODE_FLOATING) {
                scene_clamp_normal(scene, w);
            } else {
                apply_window_mode_layout(scene, w, false);
            }
        }
    } else if (scene->form_factor == WM_FORM_COMPACT) {
        sync_compact_slots(scene);
        int32_t pad = wm_scale_dp_to_px(6, scale);
        int32_t gap = wm_scale_dp_to_px(6, scale);
        int32_t inner_w = wa.w - 2 * pad;
        int32_t inner_h = wa.h - 2 * pad;
        if (inner_w < 1) {
            pad = 0;
            inner_w = wa.w > 0 ? wa.w : 1;
        }
        if (inner_h < 1) {
            pad = 0;
            inner_h = wa.h > 0 ? wa.h : 1;
        }
        if (scene->compact_split &&
            scene->compact_slots[0] != 0 &&
            scene->compact_slots[1] != 0) {
            int32_t left_w = (inner_w - gap) / 2;
            if (left_w < 1) left_w = 1;
            int32_t right_w = inner_w - gap - left_w;
            if (right_w < 1) right_w = 1;
            wm_window_t *w0 = wm_scene_get_window(scene, scene->compact_slots[0]);
            wm_window_t *w1 = wm_scene_get_window(scene, scene->compact_slots[1]);
            if (w0) {
                if (w0->mode == WM_WIN_MODE_FULLSCREEN) {
                    apply_window_mode_layout(scene, w0, false);
                } else {
                    layout_window_in_rect(scene, w0, wa.x + pad, wa.y + pad,
                                          left_w, inner_h, false);
                }
            }
            if (w1) {
                if (w1->mode == WM_WIN_MODE_FULLSCREEN) {
                    apply_window_mode_layout(scene, w1, false);
                } else {
                    layout_window_in_rect(scene, w1, wa.x + pad + left_w + gap, wa.y + pad,
                                          right_w, inner_h, false);
                }
            }
        } else if (scene->compact_slots[0] != 0) {
            wm_window_t *w0 = wm_scene_get_window(scene, scene->compact_slots[0]);
            if (w0) {
                if (w0->mode == WM_WIN_MODE_FULLSCREEN) {
                    apply_window_mode_layout(scene, w0, false);
                } else {
                    layout_window_in_rect(scene, w0, wa.x + pad, wa.y + pad,
                                          inner_w, inner_h, false);
                }
            }
        }
    } else {
        /* WM_FORM_MOBILE: active managed NORMAL window fills work area borderless */
        wm_win_handle_t active = top_managed_normal(scene);
        wm_window_t *w = wm_scene_get_window(scene, active);
        if (w) {
            if (w->mode == WM_WIN_MODE_FULLSCREEN) {
                apply_window_mode_layout(scene, w, false);
            } else {
                layout_window_in_rect(scene, w, wa.x, wa.y, wa.w, wa.h, false);
            }
        }
    }

    wm_scene_damage_screen(scene, (wm_irect_t){0, 0, scene->screen_w, scene->screen_h});
    if (scene->pointer_grab_win == 0 && scene->interact_mode == WM_INTERACT_NONE) {
        sync_hover(scene, scene->ptr_x, scene->ptr_y, scene->ptr_buttons);
    }
    notify_shell_windows_changed(scene);
}

bool wm_scene_set_scale(wm_scene_t *scene, uint32_t scale_pct)
{
    if (!scene || !wm_scale_is_valid(scale_pct)) {
        return false;
    }
    if (scene->scale_pct == scale_pct) {
        return false;
    }
    scene->scale_pct = scale_pct;
    scene->interact_mode = WM_INTERACT_NONE;
    scene->interact_win = 0;
    scene->resize_changed = false;
    wm_scene_relayout(scene);
    return true;
}

void wm_scene_set_form_factor_override(wm_scene_t *scene, bool enabled, wm_form_factor_t ff)
{
    if (!scene) {
        return;
    }
    scene->form_factor_override = enabled;
    if (enabled) {
        if ((int)ff < (int)WM_FORM_DESKTOP || (int)ff > (int)WM_FORM_MOBILE) {
            ff = WM_FORM_DESKTOP;
        }
        scene->form_factor_override_val = ff;
    }
    wm_scene_relayout(scene);
}

void wm_scene_toggle_compact_split(wm_scene_t *scene)
{
    if (!scene) {
        return;
    }
    scene->compact_split = !scene->compact_split;
    wm_scene_relayout(scene);
}

int wm_scene_set_window_mode(wm_scene_t *scene, wm_win_handle_t h, wm_win_mode_t mode)
{
    wm_window_t *w = wm_scene_get_window(scene, h);
    if (!w || w->layer != WM_LAYER_NORMAL) {
        return -1;
    }
    if ((int)mode < (int)WM_WIN_MODE_FLOATING ||
        (int)mode > (int)WM_WIN_MODE_FULLSCREEN) {
        return -1;
    }
    if (mode != WM_WIN_MODE_FLOATING &&
        (w->fixed_size || (w->flags & WM_SURFACE_FLAG_RESIZABLE) == 0u)) {
        return -1;
    }
    if (w->mode == mode) {
        return 0;
    }

    if (w->mode == WM_WIN_MODE_FLOATING) {
        w->saved_floating.valid = true;
        w->saved_floating.frame_x = w->frame_x;
        w->saved_floating.frame_y = w->frame_y;
        w->saved_floating.content_w = w->content_w;
        w->saved_floating.content_h = w->content_h;
    }
    if (mode == WM_WIN_MODE_FULLSCREEN) {
        w->pre_fullscreen_mode = w->mode;
    }

    if (scene->interact_win == h) {
        scene->interact_mode = WM_INTERACT_NONE;
        scene->interact_win = 0;
        scene->resize_changed = false;
    }

    int old_group = window_stack_group(w);
    if (w->mapped && !w->minimized) {
        wm_scene_damage_screen(scene, wm_window_shadow_bounds(scene, w));
    }

    w->mode = mode;
    apply_window_mode_layout(scene, w, true);

    int new_group = window_stack_group(w);
    if (old_group != new_group) {
        reposition_z_order(scene, w, false);
        wm_scene_damage_screen(scene, (wm_irect_t){0, 0, scene->screen_w, scene->screen_h});
    } else if (w->mapped && !w->minimized) {
        wm_scene_damage_screen(scene, wm_window_shadow_bounds(scene, w));
    }

    if (scene->pointer_grab_win == 0 && scene->interact_mode == WM_INTERACT_NONE) {
        sync_hover(scene, scene->ptr_x, scene->ptr_y, scene->ptr_buttons);
    }
    notify_shell_windows_changed(scene);
    return 0;
}

int wm_scene_toggle_maximize(wm_scene_t *scene, wm_win_handle_t h)
{
    wm_window_t *w = wm_scene_get_window(scene, h);
    if (!w || w->layer != WM_LAYER_NORMAL) {
        return -1;
    }
    wm_win_mode_t next = (w->mode == WM_WIN_MODE_MAXIMIZED)
                             ? WM_WIN_MODE_FLOATING
                             : WM_WIN_MODE_MAXIMIZED;
    return wm_scene_set_window_mode(scene, h, next);
}

int wm_scene_toggle_fullscreen(wm_scene_t *scene, wm_win_handle_t h)
{
    wm_window_t *w = wm_scene_get_window(scene, h);
    if (!w || w->layer != WM_LAYER_NORMAL) {
        return -1;
    }
    if (w->mode == WM_WIN_MODE_FULLSCREEN) {
        wm_win_mode_t target = w->pre_fullscreen_mode;
        if ((int)target < (int)WM_WIN_MODE_FLOATING ||
            target == WM_WIN_MODE_FULLSCREEN) {
            target = WM_WIN_MODE_FLOATING;
        }
        return wm_scene_set_window_mode(scene, h, target);
    }
    return wm_scene_set_window_mode(scene, h, WM_WIN_MODE_FULLSCREEN);
}

int wm_scene_restore_window(wm_scene_t *scene, wm_win_handle_t h)
{
    wm_window_t *w = wm_scene_get_window(scene, h);
    if (!w || w->layer != WM_LAYER_NORMAL) {
        return -1;
    }
    int old_group = window_stack_group(w);
    w->minimized = false;
    w->show_desktop_hidden = false;
    apply_window_mode_layout(scene, w, false);

    int new_group = window_stack_group(w);
    if (old_group != new_group) {
        reposition_z_order(scene, w, false);
        wm_scene_damage_screen(scene, (wm_irect_t){0, 0, scene->screen_w, scene->screen_h});
    } else if (w->mapped) {
        wm_scene_damage_screen(scene, wm_window_shadow_bounds(scene, w));
    }

    wm_scene_raise(scene, h);
    if (window_is_focusable(w)) {
        wm_scene_set_focus(scene, h);
    }
    if (scene->form_factor != WM_FORM_DESKTOP) {
        wm_scene_relayout(scene);
    } else if (scene->pointer_grab_win == 0 && scene->interact_mode == WM_INTERACT_NONE) {
        sync_hover(scene, scene->ptr_x, scene->ptr_y, scene->ptr_buttons);
    }
    notify_shell_windows_changed(scene);
    return 0;
}

int wm_scene_set_minimized(wm_scene_t *scene, wm_win_handle_t h, bool minimized)
{
    wm_window_t *w = wm_scene_get_window(scene, h);
    if (!w || w->layer != WM_LAYER_NORMAL) {
        return -1;
    }
    if (!minimized) {
        return wm_scene_restore_window(scene, h);
    }
    if (w->minimized) {
        return 0;
    }

    int old_group = window_stack_group(w);
    if (w->mapped) {
        wm_scene_damage_screen(scene, wm_window_shadow_bounds(scene, w));
    }
    if (scene->interact_win == h) {
        scene->interact_mode = WM_INTERACT_NONE;
        scene->interact_win = 0;
        scene->resize_changed = false;
    }
    if (scene->hovered_win == h) {
        scene->hovered_win = 0;
    }
    revoke_window_grabs(scene, h, true);

    w->minimized = true;
    int new_group = window_stack_group(w);
    if (old_group != new_group) {
        reposition_z_order(scene, w, false);
        wm_scene_damage_screen(scene, (wm_irect_t){0, 0, scene->screen_w, scene->screen_h});
    }

    if (scene->focused_win == h) {
        wm_scene_set_focus(scene, 0);
        wm_win_handle_t fallback = top_mapped_window(scene);
        if (fallback != 0) {
            wm_scene_set_focus(scene, fallback);
        }
    }
    if (scene->form_factor != WM_FORM_DESKTOP) {
        wm_scene_relayout(scene);
    } else if (scene->pointer_grab_win == 0 && scene->interact_mode == WM_INTERACT_NONE) {
        sync_hover(scene, scene->ptr_x, scene->ptr_y, scene->ptr_buttons);
    }
    notify_shell_windows_changed(scene);
    return 0;
}

void wm_scene_toggle_show_desktop(wm_scene_t *scene)
{
    if (!scene) {
        return;
    }
    bool any_visible = false;
    for (uint32_t i = 0; i < scene->z_count; ++i) {
        const wm_window_t *w = wm_scene_get_window_const(scene, scene->z_order[i]);
        if (w && w->mapped && w->layer == WM_LAYER_NORMAL && !w->minimized) {
            any_visible = true;
            break;
        }
    }
    if (any_visible) {
        wm_win_handle_t to_min[WM_MAX_WINDOWS];
        uint32_t n = 0;
        for (uint32_t i = 0; i < scene->z_count; ++i) {
            wm_window_t *w = wm_scene_get_window(scene, scene->z_order[i]);
            if (w && w->mapped && w->layer == WM_LAYER_NORMAL && !w->minimized) {
                w->show_desktop_hidden = true;
                to_min[n++] = w->handle;
            }
        }
        for (uint32_t i = 0; i < n; ++i) {
            (void)wm_scene_set_minimized(scene, to_min[i], true);
        }
        return;
    }

    wm_win_handle_t to_restore[WM_MAX_WINDOWS];
    uint32_t n = 0;
    for (uint32_t i = 0; i < scene->z_count; ++i) {
        const wm_window_t *w = wm_scene_get_window_const(scene, scene->z_order[i]);
        if (w && w->mapped && w->layer == WM_LAYER_NORMAL &&
            w->minimized && w->show_desktop_hidden) {
            to_restore[n++] = w->handle;
        }
    }
    for (uint32_t i = 0; i < n; ++i) {
        (void)wm_scene_restore_window(scene, to_restore[i]);
    }
}

wm_win_handle_t wm_scene_cycle_focus(wm_scene_t *scene, bool reverse)
{
    if (!scene) {
        return 0;
    }
    wm_win_handle_t candidates[WM_MAX_WINDOWS];
    uint32_t n = 0;
    for (uint32_t i = 0; i < scene->z_count; ++i) {
        wm_win_handle_t h = scene->z_order[i];
        const wm_window_t *w = wm_scene_get_window_const(scene, h);
        if (w && w->layer == WM_LAYER_NORMAL && window_is_focusable(w)) {
            candidates[n++] = h;
        }
    }
    if (n == 0u) {
        return 0;
    }
    if (n == 1u) {
        if (scene->focused_win != candidates[0]) {
            wm_scene_set_focus(scene, candidates[0]);
        }
        return candidates[0];
    }

    wm_win_handle_t target = 0;
    if (!reverse) {
        /* Forward cycle: raise bottom-most NORMAL window to top */
        target = candidates[0];
        wm_scene_raise(scene, target);
        wm_scene_set_focus(scene, target);
    } else {
        /* Reverse cycle: demote current top-most NORMAL window to bottom of its group */
        wm_window_t *top_w = wm_scene_get_window(scene, candidates[n - 1u]);
        target = candidates[n - 2u];
        if (top_w) {
            reposition_z_order(scene, top_w, true);
            if (top_w->mapped) {
                wm_scene_damage_screen(scene, wm_scene_visible_frame(scene, top_w));
            }
        }
        wm_scene_raise(scene, target);
        wm_scene_set_focus(scene, target);
    }
    return target;
}

static wm_irect_t wm_scene_window_input_rect(const wm_scene_t *scene, const wm_window_t *w)
{
    wm_irect_t vf = wm_scene_visible_frame(scene, w);
    if (!w || !w->has_input_rect) {
        return vf;
    }
    if (w->input_rect.w == 0u || w->input_rect.h == 0u) {
        return (wm_irect_t){0, 0, 0, 0};
    }
    wm_irect_t cr = wm_window_content_rect(w);
    wm_irect_t ir = {
        cr.x + (int32_t)w->input_rect.x,
        cr.y + (int32_t)w->input_rect.y,
        (int32_t)w->input_rect.w,
        (int32_t)w->input_rect.h
    };
    wm_irect_t clipped;
    if (!wm_irect_intersect(vf, ir, &clipped)) {
        return (wm_irect_t){0, 0, 0, 0};
    }
    return clipped;
}

wm_hit_zone_t wm_scene_hit_test(const wm_scene_t *scene, int32_t px, int32_t py,
                                wm_win_handle_t *out_win)
{
    if (out_win) {
        *out_win = 0;
    }
    if (!scene) {
        return WM_HIT_NONE;
    }
    for (uint32_t i = scene->z_count; i > 0; --i) {
        wm_win_handle_t h = scene->z_order[i - 1u];
        const wm_window_t *w = wm_scene_get_window_const(scene, h);
        if (!wm_scene_window_is_visible(scene, w) || w->passive) {
            continue;
        }
        wm_irect_t ir = wm_scene_window_input_rect(scene, w);
        if (!wm_irect_contains(ir, px, py)) {
            continue;
        }
        if (out_win) {
            *out_win = h;
        }
        if (w->ssd.title_h_px <= 0 && w->ssd.border_px <= 0) {
            return WM_HIT_CLIENT;
        }
        if (wm_irect_contains(wm_window_resize_grip_rect(w), px, py)) {
            return WM_HIT_RESIZE_BR;
        }
        if (wm_irect_contains(wm_window_close_btn_rect(w), px, py)) {
            return WM_HIT_CLOSE_BTN;
        }
        if (wm_irect_contains(wm_window_max_btn_rect(w), px, py)) {
            return WM_HIT_MAX_BTN;
        }
        if (wm_irect_contains(wm_window_min_btn_rect(w), px, py)) {
            return WM_HIT_MIN_BTN;
        }
        if (wm_irect_contains(wm_window_titlebar_rect(w), px, py)) {
            return WM_HIT_TITLEBAR;
        }
        if (wm_irect_contains(wm_window_content_rect(w), px, py)) {
            return WM_HIT_CLIENT;
        }
        return WM_HIT_BORDER;
    }
    return WM_HIT_NONE;
}

int wm_scene_request_grab(wm_scene_t *scene, wm_win_handle_t h,
                          uint32_t grab_mask, uint32_t flags)
{
    wm_window_t *w = wm_scene_get_window(scene, h);
    if (!w || flags != 0u || (grab_mask & ~(WM_GRAB_POINTER | WM_GRAB_KEYBOARD)) != 0u) {
        return -1;
    }

    if (grab_mask == 0u) {
        if (scene->pointer_grab_win == h) {
            scene->pointer_grab_win = 0;
        }
        if (scene->keyboard_grab_win == h) {
            scene->keyboard_grab_win = 0;
        }
        emit_grab_for(scene, h);
        if (scene->pointer_grab_win == 0 && scene->interact_mode == WM_INTERACT_NONE) {
            sync_hover(scene, scene->ptr_x, scene->ptr_y, scene->ptr_buttons);
        }
        return 0;
    }
    if (!window_can_grab(w)) {
        return -1;
    }

    if ((grab_mask & WM_GRAB_POINTER) != 0u) {
        bool eligible = w->mapped &&
                        (scene->focused_win == h || scene->hovered_win == h) &&
                        scene->interact_mode == WM_INTERACT_NONE &&
                        (scene->pointer_grab_win == 0 || scene->pointer_grab_win == h);
        if (eligible) {
            scene->pointer_grab_win = h;
        }
    } else if (scene->pointer_grab_win == h) {
        scene->pointer_grab_win = 0;
    }

    if ((grab_mask & WM_GRAB_KEYBOARD) != 0u) {
        bool eligible = w->mapped &&
                        scene->focused_win == h &&
                        (scene->keyboard_grab_win == 0 || scene->keyboard_grab_win == h);
        if (eligible) {
            scene->keyboard_grab_win = h;
        }
    } else if (scene->keyboard_grab_win == h) {
        scene->keyboard_grab_win = 0;
    }

    emit_grab_for(scene, h);
    return 0;
}

void wm_scene_release_all_grabs(wm_scene_t *scene)
{
    if (!scene) {
        return;
    }
    wm_win_handle_t pwin = scene->pointer_grab_win;
    wm_win_handle_t kwin = scene->keyboard_grab_win;
    scene->pointer_grab_win = 0;
    scene->keyboard_grab_win = 0;
    if (pwin != 0) {
        emit_grab_for(scene, pwin);
    }
    if (kwin != 0 && kwin != pwin) {
        emit_grab_for(scene, kwin);
    }
    if (scene->pointer_grab_win == 0 && scene->interact_mode == WM_INTERACT_NONE) {
        sync_hover(scene, scene->ptr_x, scene->ptr_y, scene->ptr_buttons);
    }
}

static void send_pointer_to(wm_scene_t *scene, wm_win_handle_t h,
                            wm_pointer_kind_t kind, int32_t px, int32_t py,
                            uint8_t buttons, uint8_t changed_buttons, int8_t wheel)
{
    wm_window_t *w = wm_scene_get_window(scene, h);
    if (!w || !scene->ops.emit_pointer) {
        return;
    }
    wm_irect_t cr = wm_window_content_rect(w);
    wm_evt_pointer_t evt = {
        .x = px - cr.x,
        .y = py - cr.y,
        .kind = (uint32_t)kind,
        .buttons = buttons,
        .changed_buttons = changed_buttons,
        .wheel = wheel,
        .reserved0 = 0,
        .serial = next_nonzero_serial(scene),
        .reserved1 = 0,
    };
    scene->ops.emit_pointer(scene->ops_ctx, w, &evt);
}

static bool zone_is_ssd_btn(wm_hit_zone_t zone)
{
    return zone == WM_HIT_CLOSE_BTN || zone == WM_HIT_MAX_BTN || zone == WM_HIT_MIN_BTN;
}

static void damage_ssd_btn(wm_scene_t *scene, wm_win_handle_t h, wm_hit_zone_t zone)
{
    if (!scene || h == 0 || !zone_is_ssd_btn(zone)) {
        return;
    }
    const wm_window_t *w = wm_scene_get_window_const(scene, h);
    if (!w || !w->mapped || w->minimized) {
        return;
    }
    wm_irect_t br = window_btn_rect_for_zone(w, zone);
    if (wm_irect_valid(br)) {
        wm_scene_damage_screen(scene, br);
    }
}

static void sync_hover(wm_scene_t *scene, int32_t px, int32_t py, uint8_t buttons)
{
    wm_win_handle_t hit_win = 0;
    wm_hit_zone_t zone = wm_scene_hit_test(scene, px, py, &hit_win);
    wm_win_handle_t new_hover = (zone == WM_HIT_CLIENT) ? hit_win : 0;
    wm_win_handle_t new_btn_win = zone_is_ssd_btn(zone) ? hit_win : 0;
    wm_hit_zone_t new_btn_zone = zone_is_ssd_btn(zone) ? zone : WM_HIT_NONE;

    if (scene->btn_hover_win != new_btn_win || scene->btn_hover_zone != new_btn_zone) {
        damage_ssd_btn(scene, scene->btn_hover_win, scene->btn_hover_zone);
        scene->btn_hover_win = new_btn_win;
        scene->btn_hover_zone = new_btn_zone;
        damage_ssd_btn(scene, scene->btn_hover_win, scene->btn_hover_zone);
    }

    if (scene->hovered_win != new_hover) {
        if (scene->hovered_win != 0) {
            send_pointer_to(scene, scene->hovered_win, WM_POINTER_LEAVE,
                            px, py, buttons, 0, 0);
        }
        scene->hovered_win = new_hover;
        if (scene->hovered_win != 0) {
            send_pointer_to(scene, scene->hovered_win, WM_POINTER_ENTER,
                            px, py, buttons, 0, 0);
        }
    }
}

void wm_scene_handle_pointer_phys(wm_scene_t *scene, int32_t phys_x, int32_t phys_y,
                                  uint8_t buttons, uint8_t changed_buttons,
                                  int8_t wheel)
{
    wm_scene_handle_pointer(scene, phys_x, phys_y, buttons, changed_buttons, wheel);
}

void wm_scene_handle_pointer(wm_scene_t *scene, int32_t px, int32_t py,
                             uint8_t buttons, uint8_t changed_buttons,
                             int8_t wheel)
{
    wm_scene_handle_pointer_at(scene, px, py, buttons, changed_buttons, wheel, 0u);
}

void wm_scene_handle_pointer_at(wm_scene_t *scene, int32_t px, int32_t py,
                                uint8_t buttons, uint8_t changed_buttons,
                                int8_t wheel, uint64_t now_ms)
{
    if (!scene) {
        return;
    }
    px = clamp_i32(px, 0, scene->screen_w > 0 ? scene->screen_w - 1 : 0);
    py = clamp_i32(py, 0, scene->screen_h > 0 ? scene->screen_h - 1 : 0);
    bool moved = (px != scene->ptr_x || py != scene->ptr_y);
    scene->ptr_x = px;
    scene->ptr_y = py;
    scene->phys_ptr_x = px;
    scene->phys_ptr_y = py;
    scene->ptr_buttons = buttons;

    bool left_pressed = ((changed_buttons & 1u) != 0u) && ((buttons & 1u) != 0u);
    bool left_released = ((changed_buttons & 1u) != 0u) && ((buttons & 1u) == 0u);

    /* Active server-side drag states take priority over normal routing */
    if (scene->interact_mode == WM_INTERACT_TEAROFF) {
        wm_window_t *w = wm_scene_get_window(scene, scene->interact_win);
        if (left_released || !w) {
            scene->interact_mode = WM_INTERACT_NONE;
            scene->interact_win = 0;
            sync_hover(scene, px, py, buttons);
            return;
        }
        int32_t dx = px - scene->anchor_ptr_x;
        int32_t dy = py - scene->anchor_ptr_y;
        int32_t dist = (dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy);
        int32_t thresh = wm_scale_dp_to_px(8, wm_scale_clamp_pct(scene->scale_pct));
        if (dist > thresh) {
            wm_irect_t old_fr = wm_window_frame_rect(w);
            int32_t old_w = old_fr.w > 0 ? old_fr.w : 1;
            int32_t rel_x = clamp_i32(px - old_fr.x, 0, old_w);
            wm_win_handle_t wh = w->handle;
            if (wm_scene_set_window_mode(scene, wh, WM_WIN_MODE_FLOATING) == 0) {
                wm_irect_t wa = wm_scene_work_area(scene);
                int32_t new_w = (w->saved_floating.valid ? (int32_t)w->saved_floating.content_w : (int32_t)w->content_w) +
                                2 * w->ssd.border_px;
                int32_t anchor_offset = (int32_t)(((int64_t)rel_x * (int64_t)new_w) / (int64_t)old_w);
                w->frame_x = clamp_i32(px - anchor_offset, wa.x, wa.x + wa.w - WM_TITLE_KEEP_VISIBLE);
                w->frame_y = wa.y;
                scene->interact_mode = WM_INTERACT_MOVE;
                scene->interact_win = wh;
                scene->anchor_ptr_x = px;
                scene->anchor_ptr_y = py;
                scene->orig_frame_x = w->frame_x;
                scene->orig_frame_y = w->frame_y;
                wm_scene_damage_screen(scene, (wm_irect_t){0, 0, scene->screen_w, scene->screen_h});
            }
        }
        return;
    }

    if (scene->interact_mode == WM_INTERACT_MOVE) {
        wm_window_t *w = wm_scene_get_window(scene, scene->interact_win);
        if (w) {
            wm_irect_t old_fr = wm_window_frame_rect(w);
            int32_t nx = scene->orig_frame_x + (px - scene->anchor_ptr_x);
            int32_t ny = scene->orig_frame_y + (py - scene->anchor_ptr_y);
            int32_t min_x = WM_TITLE_KEEP_VISIBLE - old_fr.w;
            int32_t max_x = scene->screen_w - WM_TITLE_KEEP_VISIBLE;
            int32_t min_y = 0;
            int32_t title_h = w->ssd.title_h_px > 0 ? w->ssd.title_h_px : WM_SSD_TITLE_H;
            int32_t max_y = scene->screen_h > title_h
                                ? scene->screen_h - title_h
                                : 0;
            if (w->layer == WM_LAYER_NORMAL) {
                wm_irect_t wa = wm_scene_work_area(scene);
                min_x = wa.x + WM_TITLE_KEEP_VISIBLE - old_fr.w;
                max_x = wa.x + wa.w - WM_TITLE_KEEP_VISIBLE;
                if (max_x < wa.x) max_x = wa.x;
                if (min_x > max_x) min_x = max_x;
                min_y = wa.y;
                max_y = wa.y + wa.h - title_h;
            }
            if (max_x < min_x) max_x = min_x;
            if (max_y < min_y) max_y = min_y;
            nx = clamp_i32(nx, min_x, max_x);
            ny = clamp_i32(ny, min_y, max_y);
            if (nx != w->frame_x || ny != w->frame_y) {
                wm_scene_damage_screen(scene, wm_window_shadow_bounds(scene, w));
                w->frame_x = nx;
                w->frame_y = ny;
                wm_scene_damage_screen(scene, wm_window_shadow_bounds(scene, w));
            }
        }
        if (left_released || !w) {
            wm_win_handle_t moved_h = w ? w->handle : 0;
            bool can_snap = w &&
                            scene->form_factor == WM_FORM_DESKTOP &&
                            w->layer == WM_LAYER_NORMAL &&
                            !w->fixed_size &&
                            (w->flags & WM_SURFACE_FLAG_RESIZABLE) != 0u;
            scene->interact_mode = WM_INTERACT_NONE;
            scene->interact_win = 0;
            if (left_released && can_snap) {
                wm_irect_t wa = wm_scene_work_area(scene);
                uint32_t scale = wm_scale_clamp_pct(scene->scale_pct);
                int32_t snap_edge = wm_scale_dp_to_px(12, scale);
                int32_t snap_top = wm_scale_dp_to_px(8, scale);
                if (px <= wa.x + snap_edge) {
                    (void)wm_scene_set_window_mode(scene, moved_h, WM_WIN_MODE_TILED_LEFT);
                } else if (px >= wa.x + wa.w - 1 - snap_edge) {
                    (void)wm_scene_set_window_mode(scene, moved_h, WM_WIN_MODE_TILED_RIGHT);
                } else if (py <= wa.y + snap_top) {
                    (void)wm_scene_set_window_mode(scene, moved_h, WM_WIN_MODE_MAXIMIZED);
                }
            }
            sync_hover(scene, px, py, buttons);
            if (moved_h != 0) {
                notify_shell_windows_changed(scene);
            }
        }
        return;
    }

    if (scene->interact_mode == WM_INTERACT_CLOSE_PRESS ||
        scene->interact_mode == WM_INTERACT_MAX_PRESS ||
        scene->interact_mode == WM_INTERACT_MIN_PRESS) {
        wm_window_t *w = wm_scene_get_window(scene, scene->interact_win);
        wm_hit_zone_t btn_zone = WM_HIT_CLOSE_BTN;
        if (scene->interact_mode == WM_INTERACT_MAX_PRESS) btn_zone = WM_HIT_MAX_BTN;
        if (scene->interact_mode == WM_INTERACT_MIN_PRESS) btn_zone = WM_HIT_MIN_BTN;
        if (left_released || !w) {
            wm_interact_mode_t mode = scene->interact_mode;
            wm_win_handle_t wh = scene->interact_win;
            scene->interact_mode = WM_INTERACT_NONE;
            scene->interact_win = 0;
            damage_ssd_btn(scene, wh, btn_zone);
            if (w && left_released && wm_irect_contains(window_btn_rect_for_zone(w, btn_zone), px, py)) {
                if (mode == WM_INTERACT_CLOSE_PRESS) {
                    if (scene->ops.emit_close) {
                        scene->ops.emit_close(scene->ops_ctx, w);
                    }
                } else if (mode == WM_INTERACT_MAX_PRESS) {
                    if (scene->form_factor == WM_FORM_COMPACT) {
                        wm_scene_toggle_compact_split(scene);
                    } else {
                        (void)wm_scene_toggle_maximize(scene, wh);
                    }
                } else if (mode == WM_INTERACT_MIN_PRESS) {
                    (void)wm_scene_set_minimized(scene, wh, true);
                }
            }
            sync_hover(scene, px, py, buttons);
        }
        return;
    }

    if (scene->interact_mode == WM_INTERACT_RESIZE) {
        wm_window_t *w = wm_scene_get_window(scene, scene->interact_win);
        if (w) {
            uint32_t max_w = 0, max_h = 0;
            wm_scene_resize_limits(scene, w, &max_w, &max_h);
            int64_t raw_w = (int64_t)scene->orig_content_w + (int64_t)(px - scene->anchor_ptr_x);
            int64_t raw_h = (int64_t)scene->orig_content_h + (int64_t)(py - scene->anchor_ptr_y);
            uint32_t target_w = clamp_u32(raw_w, (uint32_t)WM_MIN_CONTENT_W, max_w);
            uint32_t target_h = clamp_u32(raw_h, (uint32_t)WM_MIN_CONTENT_H, max_h);

            if (target_w != scene->last_cfg_w || target_h != scene->last_cfg_h) {
                scene->last_cfg_w = target_w;
                scene->last_cfg_h = target_h;
                scene->resize_changed = true;
                w->pending_cfg_serial = next_nonzero_serial(scene);
                if (scene->ops.emit_configure) {
                    wm_evt_configure_t cfg = {
                        .serial = w->pending_cfg_serial,
                        .width = target_w,
                        .height = target_h,
                        .state_flags = WM_STATE_ACTIVATED | WM_STATE_RESIZING,
                        .reserved0 = 0,
                        .reserved1 = 0,
                    };
                    scene->ops.emit_configure(scene->ops_ctx, w, &cfg);
                }
            }
        }
        if (left_released || !w) {
            if (w && scene->resize_changed && scene->ops.emit_configure) {
                w->pending_cfg_serial = next_nonzero_serial(scene);
                wm_evt_configure_t cfg = {
                    .serial = w->pending_cfg_serial,
                    .width = scene->last_cfg_w,
                    .height = scene->last_cfg_h,
                    .state_flags = WM_STATE_ACTIVATED,
                    .reserved0 = 0,
                    .reserved1 = 0,
                };
                scene->ops.emit_configure(scene->ops_ctx, w, &cfg);
            }
            scene->interact_mode = WM_INTERACT_NONE;
            scene->interact_win = 0;
            scene->resize_changed = false;
            sync_hover(scene, px, py, buttons);
        }
        return;
    }

    /* Client pointer grab routes directly without server-side SSD interception */
    if (scene->pointer_grab_win != 0) {
        if (moved) {
            send_pointer_to(scene, scene->pointer_grab_win, WM_POINTER_MOTION,
                            px, py, buttons, 0, 0);
        }
        if (changed_buttons != 0u) {
            send_pointer_to(scene, scene->pointer_grab_win, WM_POINTER_BUTTON,
                            px, py, buttons, changed_buttons, 0);
        }
        if (wheel != 0) {
            send_pointer_to(scene, scene->pointer_grab_win, WM_POINTER_WHEEL,
                            px, py, buttons, 0, wheel);
        }
        return;
    }

    if (scene->suppressed_buttons != 0u) {
        uint8_t released = (uint8_t)(changed_buttons & (uint8_t)~buttons);
        uint8_t swallow_rel = (uint8_t)(released & scene->suppressed_buttons);
        if (swallow_rel != 0u) {
            scene->suppressed_buttons &= (uint8_t)~swallow_rel;
            changed_buttons &= (uint8_t)~swallow_rel;
            if (changed_buttons == 0u && !moved && wheel == 0) {
                return;
            }
        }
    }

    uint8_t newly_pressed = (uint8_t)(changed_buttons & buttons);
    if (newly_pressed != 0u) {
        wm_win_handle_t dismiss_hit = 0;
        (void)wm_scene_hit_test(scene, px, py, &dismiss_hit);
        uint32_t dismissed_count = 0u;
        for (uint32_t i = scene->z_count; i > 0; --i) {
            wm_win_handle_t h = scene->z_order[i - 1u];
            if (h == dismiss_hit) {
                break;
            }
            const wm_window_t *ow = wm_scene_get_window_const(scene, h);
            if (ow && ow->mapped && ow->layer == WM_LAYER_OVERLAY && ow->auto_dismiss) {
                if (scene->ops.emit_dismiss) {
                    scene->ops.emit_dismiss(scene->ops_ctx, ow, WM_DISMISS_OUTSIDE_CLICK);
                }
                dismissed_count++;
            }
        }
        if (dismissed_count > 0u) {
            scene->suppressed_buttons |= newly_pressed;
            return;
        }
    }

    if (left_pressed) {
        wm_win_handle_t hit_win = 0;
        wm_hit_zone_t zone = wm_scene_hit_test(scene, px, py, &hit_win);
        if (zone == WM_HIT_NONE) {
            wm_scene_set_focus(scene, top_interactive_top(scene));
            sync_hover(scene, px, py, buttons);
            return;
        }
        wm_window_t *w = wm_scene_get_window(scene, hit_win);
        if (w) {
            wm_scene_raise(scene, hit_win);
            if (window_is_focusable(w)) {
                wm_scene_set_focus(scene, hit_win);
            }
            if (zone == WM_HIT_TITLEBAR) {
                if (now_ms > 0u) {
                    int32_t ddx = px - scene->last_title_click_x;
                    int32_t ddy = py - scene->last_title_click_y;
                    int32_t dist = (ddx < 0 ? -ddx : ddx) + (ddy < 0 ? -ddy : ddy);
                    int32_t tol = wm_scale_dp_to_px(4, wm_scale_clamp_pct(scene->scale_pct));
                    if (scene->last_title_click_win == hit_win &&
                        now_ms >= scene->last_title_click_ms &&
                        (now_ms - scene->last_title_click_ms) <= 400u &&
                        dist <= tol) {
                        scene->last_title_click_win = 0;
                        scene->last_title_click_ms = 0;
                        if (scene->form_factor == WM_FORM_COMPACT) {
                            wm_scene_toggle_compact_split(scene);
                        } else if (scene->form_factor == WM_FORM_DESKTOP) {
                            (void)wm_scene_toggle_maximize(scene, hit_win);
                        }
                        return;
                    }
                    scene->last_title_click_win = hit_win;
                    scene->last_title_click_ms = now_ms;
                    scene->last_title_click_x = px;
                    scene->last_title_click_y = py;
                }
                if (scene->form_factor == WM_FORM_DESKTOP) {
                    if (w->mode == WM_WIN_MODE_FLOATING) {
                        scene->interact_mode = WM_INTERACT_MOVE;
                        scene->interact_win = hit_win;
                        scene->anchor_ptr_x = px;
                        scene->anchor_ptr_y = py;
                        scene->orig_frame_x = w->frame_x;
                        scene->orig_frame_y = w->frame_y;
                    } else if (!w->fixed_size &&
                               (w->flags & WM_SURFACE_FLAG_RESIZABLE) != 0u &&
                               (w->mode == WM_WIN_MODE_MAXIMIZED ||
                                w->mode == WM_WIN_MODE_TILED_LEFT ||
                                w->mode == WM_WIN_MODE_TILED_RIGHT)) {
                        scene->interact_mode = WM_INTERACT_TEAROFF;
                        scene->interact_win = hit_win;
                        scene->anchor_ptr_x = px;
                        scene->anchor_ptr_y = py;
                    }
                }
                return;
            }
            if (zone == WM_HIT_CLOSE_BTN || zone == WM_HIT_MAX_BTN || zone == WM_HIT_MIN_BTN) {
                if (zone == WM_HIT_CLOSE_BTN) scene->interact_mode = WM_INTERACT_CLOSE_PRESS;
                if (zone == WM_HIT_MAX_BTN)   scene->interact_mode = WM_INTERACT_MAX_PRESS;
                if (zone == WM_HIT_MIN_BTN)   scene->interact_mode = WM_INTERACT_MIN_PRESS;
                scene->interact_win = hit_win;
                damage_ssd_btn(scene, hit_win, zone);
                return;
            }
            if (zone == WM_HIT_RESIZE_BR) {
                scene->interact_mode = WM_INTERACT_RESIZE;
                scene->interact_win = hit_win;
                scene->anchor_ptr_x = px;
                scene->anchor_ptr_y = py;
                scene->orig_content_w = w->content_w;
                scene->orig_content_h = w->content_h;
                scene->last_cfg_w = w->content_w;
                scene->last_cfg_h = w->content_h;
                scene->resize_changed = false;
                return;
            }
            if (zone == WM_HIT_CLIENT) {
                sync_hover(scene, px, py, buttons);
                send_pointer_to(scene, hit_win, WM_POINTER_BUTTON,
                                px, py, buttons, changed_buttons, 0);
                if (wheel != 0) {
                    send_pointer_to(scene, hit_win, WM_POINTER_WHEEL,
                                    px, py, buttons, 0, wheel);
                }
                return;
            }
            /* WM_HIT_BORDER: raised + focused only */
            sync_hover(scene, px, py, buttons);
            return;
        }
    }

    sync_hover(scene, px, py, buttons);
    if (scene->hovered_win != 0) {
        if (moved) {
            send_pointer_to(scene, scene->hovered_win, WM_POINTER_MOTION,
                            px, py, buttons, 0, 0);
        }
        if (changed_buttons != 0u) {
            send_pointer_to(scene, scene->hovered_win, WM_POINTER_BUTTON,
                            px, py, buttons, changed_buttons, 0);
        }
        if (wheel != 0) {
            send_pointer_to(scene, scene->hovered_win, WM_POINTER_WHEEL,
                            px, py, buttons, 0, wheel);
        }
    }
}

static int wm_key_slot(uint16_t physical_key)
{
    if (physical_key < 0x80u) {
        return (int)physical_key;
    }
    if (physical_key >= 0x100u && physical_key < 0x180u) {
        return 128 + (int)(physical_key - 0x100u);
    }
    return -1;
}

static bool wm_key_suppressed_get(const wm_scene_t *scene, int slot)
{
    if (slot < 0 || slot >= 256) {
        return false;
    }
    return ((scene->suppressed_keys[slot >> 3] >> (slot & 7)) & 1u) != 0u;
}

static void wm_key_suppressed_set(wm_scene_t *scene, int slot)
{
    if (slot < 0 || slot >= 256) {
        return;
    }
    scene->suppressed_keys[slot >> 3] |= (uint8_t)(1u << (slot & 7));
}

static void wm_key_suppressed_clear(wm_scene_t *scene, int slot)
{
    if (slot < 0 || slot >= 256) {
        return;
    }
    scene->suppressed_keys[slot >> 3] &= (uint8_t)~(1u << (slot & 7));
}

wm_win_handle_t wm_scene_key_target(const wm_scene_t *scene)
{
    if (!scene) return 0u;
    return scene->keyboard_grab_win != 0u ? scene->keyboard_grab_win : scene->focused_win;
}

bool wm_scene_handle_key(wm_scene_t *scene, const wm_evt_key_t *key)
{
    if (!scene || !key) {
        return false;
    }

    int slot = wm_key_slot(key->physical_key);

    /* 1. Unconditional UP cleanup & REPEAT suppression for intercepted hotkeys */
    if (key->action == WM_KEY_UP) {
        if (wm_key_suppressed_get(scene, slot)) {
            wm_key_suppressed_clear(scene, slot);
            return false;
        }
    } else if (key->action == WM_KEY_REPEAT) {
        if (wm_key_suppressed_get(scene, slot)) {
            return false;
        }
    }

    bool has_shift = (key->modifiers & (WM_MOD_LSHIFT_BIT | WM_MOD_RSHIFT_BIT)) != 0u;
    bool has_ctrl  = (key->modifiers & (WM_MOD_LCTRL_BIT  | WM_MOD_RCTRL_BIT))  != 0u;
    bool has_alt   = (key->modifiers & (WM_MOD_LALT_BIT   | WM_MOD_RALT_BIT))   != 0u;
    bool has_super = (key->modifiers & (WM_MOD_LSUPER_BIT | WM_MOD_RSUPER_BIT)) != 0u;

    /* 2. Ctrl+Alt+Esc always releases grabs even when keyboard_grab_win is active */
    bool is_esc = (key->physical_key == 0x01u || key->codepoint == 0x1Bu);
    if (key->action == WM_KEY_DOWN && has_ctrl && has_alt && is_esc) {
        if (scene->pointer_grab_win != 0 || scene->keyboard_grab_win != 0) {
            wm_scene_release_all_grabs(scene);
            wm_key_suppressed_set(scene, slot);
            return false;
        }
    }

    /* 2b. Ctrl+Alt+= / - / 0 runtime scale switching (even under grab) */
    if (key->action == WM_KEY_DOWN && has_ctrl && has_alt &&
        scene->ops.on_scale_request) {
        bool is_plus = (key->physical_key == 0x0Du || key->physical_key == 0x4Eu ||
                        key->codepoint == '=' || key->codepoint == '+');
        bool is_minus = (key->physical_key == 0x0Cu || key->physical_key == 0x4Au ||
                         key->codepoint == '-' || key->codepoint == '_');
        bool is_zero = (key->physical_key == 0x0Bu || key->codepoint == '0');
        if (is_plus) {
            scene->ops.on_scale_request(scene->ops_ctx,
                                        wm_scale_step(scene->scale_pct, 1));
            wm_key_suppressed_set(scene, slot);
            return false;
        }
        if (is_minus) {
            scene->ops.on_scale_request(scene->ops_ctx,
                                        wm_scale_step(scene->scale_pct, -1));
            wm_key_suppressed_set(scene, slot);
            return false;
        }
        if (is_zero) {
            scene->ops.on_scale_request(scene->ops_ctx, WM_SCALE_PCT_100);
            wm_key_suppressed_set(scene, slot);
            return false;
        }
    }

    /* 3. Global WM hotkeys (disabled while a client holds WM_GRAB_KEYBOARD) */
    if (key->action == WM_KEY_DOWN && scene->keyboard_grab_win == 0) {
        uint16_t pk = key->physical_key;
        wm_window_t *fw = wm_scene_get_window(scene, scene->focused_win);
        bool fw_normal = (fw && fw->layer == WM_LAYER_NORMAL);
        bool consumed = false;

        if (has_alt && !has_ctrl && !has_super && pk == 0x0Fu) {
            /* Alt+Tab / Alt+Shift+Tab: MRU focus cycling */
            wm_scene_cycle_focus(scene, has_shift ? -1 : 1);
            consumed = true;
        } else if (has_alt && !has_ctrl && !has_super && pk == 0x3Eu) {
            /* Alt+F4: close focused normal window */
            if (fw_normal && scene->ops.emit_close) {
                scene->ops.emit_close(scene->ops_ctx, fw);
            }
            consumed = true;
        } else if ((has_super && !has_alt && !has_ctrl && pk == 0x148u) ||
                   (has_alt && !has_ctrl && !has_super && pk == 0x44u)) {
            /* Super+Up or Alt+F10: toggle maximize */
            if (fw_normal) {
                wm_win_mode_t next = (fw->mode == WM_WIN_MODE_MAXIMIZED)
                                         ? WM_WIN_MODE_FLOATING
                                         : WM_WIN_MODE_MAXIMIZED;
                wm_scene_set_window_mode(scene, fw->handle, next);
            }
            consumed = true;
        } else if (has_super && !has_alt && !has_ctrl && pk == 0x150u) {
            /* Super+Down: restore floating if maximized/tiled, else minimize */
            if (fw_normal) {
                if (fw->mode == WM_WIN_MODE_MAXIMIZED ||
                    fw->mode == WM_WIN_MODE_TILED_LEFT ||
                    fw->mode == WM_WIN_MODE_TILED_RIGHT) {
                    wm_scene_set_window_mode(scene, fw->handle, WM_WIN_MODE_FLOATING);
                } else if (fw->mode == WM_WIN_MODE_FLOATING) {
                    wm_scene_set_minimized(scene, fw->handle, true);
                }
            }
            consumed = true;
        } else if (has_super && !has_alt && !has_ctrl && pk == 0x14Bu) {
            /* Super+Left: tile left */
            if (fw_normal) {
                wm_scene_set_window_mode(scene, fw->handle, WM_WIN_MODE_TILED_LEFT);
            }
            consumed = true;
        } else if (has_super && !has_alt && !has_ctrl && pk == 0x14Du) {
            /* Super+Right: tile right */
            if (fw_normal) {
                wm_scene_set_window_mode(scene, fw->handle, WM_WIN_MODE_TILED_RIGHT);
            }
            consumed = true;
        } else if (has_super && !has_alt && !has_ctrl && pk == 0x20u) {
            /* Super+D: toggle show desktop */
            wm_scene_toggle_show_desktop(scene);
            consumed = true;
        } else if ((has_super && !has_alt && !has_ctrl && pk == 0x21u) ||
                   (has_alt && !has_ctrl && !has_super && pk == 0x57u)) {
            /* Super+F or Alt+F11: toggle fullscreen */
            if (fw_normal) {
                if (fw->mode == WM_WIN_MODE_FULLSCREEN) {
                    wm_win_mode_t back = (fw->pre_fullscreen_mode != WM_WIN_MODE_FULLSCREEN)
                                             ? fw->pre_fullscreen_mode
                                             : WM_WIN_MODE_FLOATING;
                    wm_scene_set_window_mode(scene, fw->handle, back);
                } else {
                    wm_scene_set_window_mode(scene, fw->handle, WM_WIN_MODE_FULLSCREEN);
                }
            }
            consumed = true;
        } else if (has_super && !has_alt && !has_ctrl && pk == 0x39u) {
            /* Super+Space: shell launcher hook (reserved for GUI-6C) */
            if (scene->ops.on_shell_hotkey) {
                scene->ops.on_shell_hotkey(scene->ops_ctx, WM_SHELL_HOTKEY_LAUNCHER);
            }
            consumed = true;
        } else if (has_super && !has_alt && !has_ctrl && pk == 0x0Fu) {
            /* Super+Tab: shell overview hook (reserved for GUI-6C) */
            if (scene->ops.on_shell_hotkey) {
                scene->ops.on_shell_hotkey(scene->ops_ctx, WM_SHELL_HOTKEY_OVERVIEW);
            }
            consumed = true;
        }

        if (consumed) {
            wm_key_suppressed_set(scene, slot);
            return false;
        }
    }

    wm_win_handle_t target = scene->keyboard_grab_win != 0
                                 ? scene->keyboard_grab_win
                                 : scene->focused_win;
    if (target == 0 || !scene->ops.emit_key) {
        return false;
    }
    wm_window_t *w = wm_scene_get_window(scene, target);
    if (w) {
        scene->ops.emit_key(scene->ops_ctx, w, key);
        return true;
    }
    return false;
}

int wm_scene_set_window_cursor(wm_scene_t *scene, wm_win_handle_t h,
                               wm_cursor_shape_t shape)
{
    if (!scene || (uint32_t)shape > (uint32_t)WM_CURSOR_NOT_ALLOWED) {
        return -1;
    }
    wm_window_t *w = wm_scene_get_window(scene, h);
    if (!w) {
        return -1;
    }
    w->cursor_shape = shape;
    return 0;
}

wm_cursor_shape_t wm_scene_effective_cursor(const wm_scene_t *scene)
{
    if (!scene) {
        return WM_CURSOR_ARROW;
    }
    switch (scene->interact_mode) {
    case WM_INTERACT_RESIZE:
        return WM_CURSOR_RESIZE_NWSE;
    case WM_INTERACT_MOVE:
    case WM_INTERACT_TEAROFF:
        return WM_CURSOR_MOVE;
    case WM_INTERACT_CLOSE_PRESS:
    case WM_INTERACT_MAX_PRESS:
    case WM_INTERACT_MIN_PRESS:
        return WM_CURSOR_POINTER;
    case WM_INTERACT_NONE:
    default:
        break;
    }

    if (scene->pointer_grab_win != 0u) {
        const wm_window_t *gw = wm_scene_get_window_const(scene, scene->pointer_grab_win);
        if (gw && gw->mapped) {
            return gw->cursor_shape;
        }
    }

    wm_win_handle_t hit_win = 0u;
    wm_hit_zone_t zone = wm_scene_hit_test(scene, scene->ptr_x, scene->ptr_y, &hit_win);
    switch (zone) {
    case WM_HIT_RESIZE_BR:
        return WM_CURSOR_RESIZE_NWSE;
    case WM_HIT_CLOSE_BTN:
    case WM_HIT_MAX_BTN:
    case WM_HIT_MIN_BTN:
        return WM_CURSOR_POINTER;
    case WM_HIT_CLIENT: {
        const wm_window_t *w = wm_scene_get_window_const(scene, hit_win);
        return w ? w->cursor_shape : WM_CURSOR_ARROW;
    }
    case WM_HIT_TITLEBAR:
    case WM_HIT_BORDER:
    case WM_HIT_NONE:
    default:
        return WM_CURSOR_ARROW;
    }
}
