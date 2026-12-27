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
        return 2;
    }
    if (w->layer == WM_LAYER_TOP) {
        return 3;
    }
    if (w->layer == WM_LAYER_OVERLAY) {
        return 4;
    }
    return 2;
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
    if (!w || !w->in_use || !w->mapped) {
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
        int32_t max_y = wa.y + wa.h - WM_SSD_TITLE_H;
        if (max_y < wa.y) max_y = wa.y;
        w->frame_y = clamp_i32(w->frame_y, wa.y, max_y);
    }
}

static void sync_hover(wm_scene_t *scene, int32_t px, int32_t py, uint8_t buttons);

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

    for (uint32_t i = 0; i < WM_MAX_WINDOWS; ++i) {
        wm_window_t *w = &scene->windows[i];
        if (w->in_use && w->layer == WM_LAYER_NORMAL) {
            scene_clamp_normal(scene, w);
        }
    }

    if (scene->interact_mode != WM_INTERACT_NONE) {
        scene->interact_mode = WM_INTERACT_NONE;
        scene->interact_win = 0;
        scene->resize_changed = false;
    }

    wm_scene_damage_screen(scene, (wm_irect_t){0, 0, scene->screen_w, scene->screen_h});
    if (scene->pointer_grab_win == 0 && scene->interact_mode == WM_INTERACT_NONE) {
        sync_hover(scene, scene->ptr_x, scene->ptr_y, scene->ptr_buttons);
    }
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

void wm_scene_init(wm_scene_t *scene, int32_t screen_w, int32_t screen_h,
                   const wm_scene_ops_t *ops, void *ops_ctx)
{
    memset(scene, 0, sizeof(*scene));
    scene->screen_w = screen_w > 0 ? screen_w : 1024;
    scene->screen_h = screen_h > 0 ? screen_h : 768;
    scene->ptr_x = scene->screen_w / 2;
    scene->ptr_y = scene->screen_h / 2;
    if (ops) {
        scene->ops = *ops;
    }
    scene->ops_ctx = ops_ctx;
    wm_scene_damage_screen(scene, (wm_irect_t){0, 0, scene->screen_w, scene->screen_h});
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

wm_irect_t wm_window_frame_rect(const wm_window_t *win)
{
    if (!win || !win->in_use) {
        return (wm_irect_t){0, 0, 0, 0};
    }
    if ((win->flags & WM_SURFACE_FLAG_DECORATED) != 0u) {
        return (wm_irect_t){
            .x = win->frame_x,
            .y = win->frame_y,
            .w = (int32_t)win->content_w + 2 * WM_SSD_BORDER,
            .h = (int32_t)win->content_h + WM_SSD_TITLE_H + WM_SSD_BORDER,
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
    if ((win->flags & WM_SURFACE_FLAG_DECORATED) != 0u) {
        return (wm_irect_t){
            .x = win->frame_x + WM_SSD_BORDER,
            .y = win->frame_y + WM_SSD_TITLE_H,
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
    if (!win || !win->in_use || (win->flags & WM_SURFACE_FLAG_DECORATED) == 0u) {
        return (wm_irect_t){0, 0, 0, 0};
    }
    wm_irect_t fr = wm_window_frame_rect(win);
    return (wm_irect_t){
        .x = fr.x,
        .y = fr.y,
        .w = fr.w,
        .h = WM_SSD_TITLE_H,
    };
}

wm_irect_t wm_window_close_btn_rect(const wm_window_t *win)
{
    if (!win || !win->in_use || (win->flags & WM_SURFACE_FLAG_DECORATED) == 0u) {
        return (wm_irect_t){0, 0, 0, 0};
    }
    wm_irect_t fr = wm_window_frame_rect(win);
    return (wm_irect_t){
        .x = fr.x + fr.w - WM_SSD_BORDER - 3 - WM_SSD_CLOSE_W,
        .y = fr.y + 3,
        .w = WM_SSD_CLOSE_W,
        .h = WM_SSD_CLOSE_H,
    };
}

wm_irect_t wm_window_resize_grip_rect(const wm_window_t *win)
{
    if (!win || !win->in_use ||
        (win->flags & (WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE)) !=
            (WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE)) {
        return (wm_irect_t){0, 0, 0, 0};
    }
    wm_irect_t fr = wm_window_frame_rect(win);
    return (wm_irect_t){
        .x = fr.x + fr.w - WM_SSD_RESIZE_GRIP,
        .y = fr.y + fr.h - WM_SSD_RESIZE_GRIP,
        .w = WM_SSD_RESIZE_GRIP,
        .h = WM_SSD_RESIZE_GRIP,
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
    if (win->layer == WM_LAYER_NORMAL) {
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
                int32_t max_y = wa.y + wa.h - WM_SSD_TITLE_H;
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
        int32_t max_y = wa.y + wa.h - WM_SSD_TITLE_H;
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
    return alloc_window_slot(scene, client_idx, req->surface_id,
                             req->width, req->height,
                             req->flags, req->layer,
                             req->exclusive_zone, passive,
                             req->title,
                             req->anchor, req->margin_top, req->margin_left,
                             req->margin_bottom, req->margin_right,
                             req->zone_edge, req->keyboard_interactivity,
                             true);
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
        wm_scene_damage_screen(scene, wm_window_frame_rect(w));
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
    if (scene->pointer_grab_win == 0 && scene->interact_mode == WM_INTERACT_NONE) {
        sync_hover(scene, scene->ptr_x, scene->ptr_y, scene->ptr_buttons);
    }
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
        wm_scene_damage_screen(scene, wm_scene_visible_frame(scene, w));
        if (scene->pointer_grab_win == 0 && scene->interact_mode == WM_INTERACT_NONE) {
            sync_hover(scene, scene->ptr_x, scene->ptr_y, scene->ptr_buttons);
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
                wm_scene_damage_screen(scene, wm_window_titlebar_rect(ow));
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
                wm_scene_damage_screen(scene, wm_window_titlebar_rect(nw));
            }
        } else {
            scene->focused_win = 0;
        }
    }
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
        wm_scene_damage_screen(scene, wm_scene_visible_frame(scene, w));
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
    if (scene->pointer_grab_win == 0 && scene->interact_mode == WM_INTERACT_NONE) {
        sync_hover(scene, scene->ptr_x, scene->ptr_y, scene->ptr_buttons);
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
        wm_scene_damage_screen(scene, wm_scene_visible_frame(scene, w));
    }
    w->content_w = new_w;
    w->content_h = new_h;
    if (w->mapped) {
        wm_scene_damage_screen(scene, wm_scene_visible_frame(scene, w));
        if (scene->pointer_grab_win == 0 && scene->interact_mode == WM_INTERACT_NONE) {
            sync_hover(scene, scene->ptr_x, scene->ptr_y, scene->ptr_buttons);
        }
    }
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
        if (!w || !w->mapped || w->passive) {
            continue;
        }
        wm_irect_t vf = wm_scene_visible_frame(scene, w);
        if (!wm_irect_contains(vf, px, py)) {
            continue;
        }
        if (out_win) {
            *out_win = h;
        }
        if ((w->flags & WM_SURFACE_FLAG_DECORATED) == 0u) {
            return WM_HIT_CLIENT;
        }
        if (wm_irect_contains(wm_window_resize_grip_rect(w), px, py)) {
            return WM_HIT_RESIZE_BR;
        }
        if (wm_irect_contains(wm_window_close_btn_rect(w), px, py)) {
            return WM_HIT_CLOSE_BTN;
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

static void sync_hover(wm_scene_t *scene, int32_t px, int32_t py, uint8_t buttons)
{
    wm_win_handle_t hit_win = 0;
    wm_hit_zone_t zone = wm_scene_hit_test(scene, px, py, &hit_win);
    wm_win_handle_t new_hover = (zone == WM_HIT_CLIENT) ? hit_win : 0;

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

void wm_scene_handle_pointer(wm_scene_t *scene, int32_t px, int32_t py,
                             uint8_t buttons, uint8_t changed_buttons,
                             int8_t wheel)
{
    if (!scene) {
        return;
    }
    px = clamp_i32(px, 0, scene->screen_w > 0 ? scene->screen_w - 1 : 0);
    py = clamp_i32(py, 0, scene->screen_h > 0 ? scene->screen_h - 1 : 0);
    bool moved = (px != scene->ptr_x || py != scene->ptr_y);
    scene->ptr_x = px;
    scene->ptr_y = py;
    scene->ptr_buttons = buttons;

    bool left_pressed = ((changed_buttons & 1u) != 0u) && ((buttons & 1u) != 0u);
    bool left_released = ((changed_buttons & 1u) != 0u) && ((buttons & 1u) == 0u);

    /* Active server-side drag states take priority over normal routing */
    if (scene->interact_mode == WM_INTERACT_MOVE) {
        wm_window_t *w = wm_scene_get_window(scene, scene->interact_win);
        if (w) {
            wm_irect_t old_fr = wm_window_frame_rect(w);
            int32_t nx = scene->orig_frame_x + (px - scene->anchor_ptr_x);
            int32_t ny = scene->orig_frame_y + (py - scene->anchor_ptr_y);
            int32_t min_x = WM_TITLE_KEEP_VISIBLE - old_fr.w;
            int32_t max_x = scene->screen_w - WM_TITLE_KEEP_VISIBLE;
            int32_t min_y = 0;
            int32_t max_y = scene->screen_h > WM_SSD_TITLE_H
                                ? scene->screen_h - WM_SSD_TITLE_H
                                : 0;
            if (w->layer == WM_LAYER_NORMAL) {
                wm_irect_t wa = wm_scene_work_area(scene);
                min_x = wa.x + WM_TITLE_KEEP_VISIBLE - old_fr.w;
                max_x = wa.x + wa.w - WM_TITLE_KEEP_VISIBLE;
                if (max_x < wa.x) max_x = wa.x;
                if (min_x > max_x) min_x = max_x;
                min_y = wa.y;
                max_y = wa.y + wa.h - WM_SSD_TITLE_H;
            }
            if (max_x < min_x) max_x = min_x;
            if (max_y < min_y) max_y = min_y;
            nx = clamp_i32(nx, min_x, max_x);
            ny = clamp_i32(ny, min_y, max_y);
            if (nx != w->frame_x || ny != w->frame_y) {
                wm_scene_damage_screen(scene, old_fr);
                w->frame_x = nx;
                w->frame_y = ny;
                wm_scene_damage_screen(scene, wm_window_frame_rect(w));
            }
        }
        if (left_released || !w) {
            scene->interact_mode = WM_INTERACT_NONE;
            scene->interact_win = 0;
            sync_hover(scene, px, py, buttons);
        }
        return;
    }

    if (scene->interact_mode == WM_INTERACT_CLOSE_PRESS) {
        wm_window_t *w = wm_scene_get_window(scene, scene->interact_win);
        if (left_released || !w) {
            if (w && wm_irect_contains(wm_window_close_btn_rect(w), px, py)) {
                if (scene->ops.emit_close) {
                    scene->ops.emit_close(scene->ops_ctx, w);
                }
            }
            scene->interact_mode = WM_INTERACT_NONE;
            scene->interact_win = 0;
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
                scene->interact_mode = WM_INTERACT_MOVE;
                scene->interact_win = hit_win;
                scene->anchor_ptr_x = px;
                scene->anchor_ptr_y = py;
                scene->orig_frame_x = w->frame_x;
                scene->orig_frame_y = w->frame_y;
                return;
            }
            if (zone == WM_HIT_CLOSE_BTN) {
                scene->interact_mode = WM_INTERACT_CLOSE_PRESS;
                scene->interact_win = hit_win;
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

void wm_scene_handle_key(wm_scene_t *scene, const wm_evt_key_t *key)
{
    if (!scene || !key) {
        return;
    }

    bool has_ctrl = (key->modifiers & (WM_MOD_LCTRL_BIT | WM_MOD_RCTRL_BIT)) != 0u;
    bool has_alt = (key->modifiers & (WM_MOD_LALT_BIT | WM_MOD_RALT_BIT)) != 0u;
    bool is_esc = (key->physical_key == 0x01u || key->codepoint == 0x1Bu);
    if (key->action == WM_KEY_DOWN && has_ctrl && has_alt && is_esc) {
        if (scene->pointer_grab_win != 0 || scene->keyboard_grab_win != 0) {
            wm_scene_release_all_grabs(scene);
            return;
        }
    }

    wm_win_handle_t target = scene->keyboard_grab_win != 0
                                 ? scene->keyboard_grab_win
                                 : scene->focused_win;
    if (target == 0 || !scene->ops.emit_key) {
        return;
    }
    wm_window_t *w = wm_scene_get_window(scene, target);
    if (w) {
        scene->ops.emit_key(scene->ops_ctx, w, key);
    }
}
