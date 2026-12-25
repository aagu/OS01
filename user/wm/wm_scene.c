#include "wm_scene.h"

#include <string.h>

static uint32_t next_nonzero_serial(wm_scene_t *scene)
{
    scene->next_serial++;
    if (scene->next_serial == 0u) {
        scene->next_serial = 1u;
    }
    return scene->next_serial;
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

static bool window_is_focusable(const wm_window_t *w)
{
    if (!w || !w->in_use || !w->mapped) {
        return false;
    }
    if (w->passive || w->layer == WM_LAYER_TOP) {
        return false;
    }
    return true;
}

static bool window_can_grab(const wm_window_t *w)
{
    if (!w || !w->in_use) {
        return false;
    }
    return !w->passive && w->layer != WM_LAYER_TOP;
}

static bool scene_has_positive_zone(const wm_scene_t *scene)
{
    for (uint32_t i = 0; i < WM_MAX_WINDOWS; ++i) {
        if (scene->windows[i].in_use && scene->windows[i].exclusive_zone > 0u) {
            return true;
        }
    }
    return false;
}

static uint32_t scene_compute_work_top(const wm_scene_t *scene)
{
    uint32_t top = 0u;
    for (uint32_t i = 0; i < WM_MAX_WINDOWS; ++i) {
        const wm_window_t *w = &scene->windows[i];
        if (w->in_use && w->mapped && w->exclusive_zone > 0u) {
            top = w->exclusive_zone;
            break;
        }
    }
    return top;
}

static void sync_hover(wm_scene_t *scene, int32_t px, int32_t py, uint8_t buttons);

static void scene_update_work_area(wm_scene_t *scene)
{
    uint32_t new_top = scene_compute_work_top(scene);
    if (new_top == scene->work_top) {
        return;
    }
    scene->work_top = new_top;

    int32_t work_y = (int32_t)scene->work_top;
    int32_t max_y = scene->screen_h > WM_SSD_TITLE_H
                        ? scene->screen_h - WM_SSD_TITLE_H
                        : work_y;
    if (max_y < work_y) {
        max_y = work_y;
    }

    for (uint32_t i = 0; i < WM_MAX_WINDOWS; ++i) {
        wm_window_t *w = &scene->windows[i];
        if (w->in_use && w->layer == WM_LAYER_NORMAL) {
            w->frame_y = clamp_i32(w->frame_y, work_y, max_y);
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
        .x = 0,
        .y = (win->layer == WM_LAYER_NORMAL) ? (int32_t)scene->work_top : 0,
        .w = scene->screen_w,
        .h = scene->screen_h - ((win->layer == WM_LAYER_NORMAL) ? (int32_t)scene->work_top : 0),
    };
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
                                      bool passive, const char *title)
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
    w->passive = passive;
    w->content_w = width;
    w->content_h = height;

    if (layer == WM_LAYER_BACKGROUND || layer == WM_LAYER_TOP) {
        w->frame_x = 0;
        w->frame_y = 0;
    } else if (layer == WM_LAYER_OVERLAY) {
        w->frame_x = (scene->screen_w - (int32_t)width) / 2;
        w->frame_y = (scene->screen_h - (int32_t)height) / 2;
    } else {
        int32_t work_y = (int32_t)scene->work_top;
        int32_t max_x = scene->screen_w > WM_TITLE_KEEP_VISIBLE
                            ? scene->screen_w - WM_TITLE_KEEP_VISIBLE
                            : 0;
        int32_t max_y = scene->screen_h > WM_SSD_TITLE_H
                            ? scene->screen_h - WM_SSD_TITLE_H
                            : work_y;
        if (max_y < work_y) {
            max_y = work_y;
        }
        int32_t raw_x = 40 + (int32_t)((scene->cascade_idx % 8u) * 28u);
        int32_t raw_y = work_y + 40 + (int32_t)((scene->cascade_idx % 8u) * 24u);
        scene->cascade_idx++;
        w->frame_x = clamp_i32(raw_x, 0, max_x);
        w->frame_y = clamp_i32(raw_y, work_y, max_y);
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
                             flags, layer, 0u, false, title);
}

wm_window_t *wm_scene_create_layer_window(wm_scene_t *scene, uint32_t client_idx,
                                          const wm_req_create_layer_surface_t *req)
{
    if (!scene || !req || req->surface_id == 0 || req->width == 0 || req->height == 0) {
        return NULL;
    }
    if (req->exclusive_zone > 0u && scene_has_positive_zone(scene)) {
        return NULL;
    }
    bool passive = (req->layer == WM_LAYER_BACKGROUND);
    return alloc_window_slot(scene, client_idx, req->surface_id,
                             req->width, req->height, req->flags,
                             req->layer, req->exclusive_zone, passive,
                             req->title);
}

static wm_win_handle_t top_mapped_window(const wm_scene_t *scene)
{
    for (uint32_t i = scene->z_count; i > 0; --i) {
        wm_win_handle_t h = scene->z_order[i - 1u];
        const wm_window_t *w = wm_scene_get_window_const(scene, h);
        if (w && window_is_focusable(w)) {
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
            if (w->layer != WM_LAYER_BACKGROUND || scene->focused_win == 0) {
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
    if (!w || (w->content_w == new_w && w->content_h == new_h)) {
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
            int32_t min_y = (w->layer == WM_LAYER_NORMAL) ? (int32_t)scene->work_top : 0;
            int32_t max_y = scene->screen_h > WM_SSD_TITLE_H
                                ? scene->screen_h - WM_SSD_TITLE_H
                                : min_y;
            if (max_y < min_y) {
                max_y = min_y;
            }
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
            uint32_t max_w = scene->screen_w < (int32_t)WM_MAX_SURFACE_DIM
                                 ? (uint32_t)scene->screen_w
                                 : WM_MAX_SURFACE_DIM;
            int32_t avail_h = scene->screen_h -
                              ((w->layer == WM_LAYER_NORMAL) ? (int32_t)scene->work_top : 0);
            if (avail_h < 0) {
                avail_h = 0;
            }
            uint32_t max_h = avail_h < (int32_t)WM_MAX_SURFACE_DIM
                                 ? (uint32_t)avail_h
                                 : WM_MAX_SURFACE_DIM;
            if (max_w < (uint32_t)WM_MIN_CONTENT_W) {
                max_w = (uint32_t)WM_MIN_CONTENT_W;
            }
            if (max_h < (uint32_t)WM_MIN_CONTENT_H) {
                max_h = (uint32_t)WM_MIN_CONTENT_H;
            }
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
            wm_scene_set_focus(scene, 0);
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
