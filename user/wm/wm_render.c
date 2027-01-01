#include "wm_render.h"

#include <gfx_m3.h>
#include <gfx_icon.h>
#include <gfx_cjk_font.h>
#include <gfx_cursor_icon.h>

#include <stddef.h>
#include <string.h>

static uint32_t to_xrgb(uint32_t argb)
{
    return argb & 0x00FFFFFFu;
}

typedef struct ssd_draw_ctx {
    const wm_scene_t         *scene;
    const wm_window_t        *win;
    const wm_ssd_style_t     *style;
    wm_irect_t                clip;
    bool                      is_focused;
    const uint32_t           *client_pixels;
    uint32_t                  client_stride;
    uint32_t                  client_w;
    uint32_t                  client_h;
} ssd_draw_ctx_t;

static void draw_shadow_cb(gfx_surface_t *s, void *ctx_ptr)
{
    const ssd_draw_ctx_t *ctx = (const ssd_draw_ctx_t *)ctx_ptr;
    wm_irect_t fr = wm_window_frame_rect(ctx->win);
    gfx_elevation_t elev = wm_scene_window_elevation(ctx->scene, ctx->win);
    if (elev == GFX_ELEVATION_0) {
        return;
    }
    gfx_set_clip_rect(s, ctx->clip.x, ctx->clip.y, ctx->clip.w, ctx->clip.h);
    gfx_m3_draw_shadow(s, fr.x, fr.y, fr.w, fr.h,
                       ctx->win->ssd.radius_px, elev,
                       ctx->style->dark_shadow ? 1 : 0);
}

static void draw_ssd_button(gfx_surface_t *s,
                            const ssd_draw_ctx_t *ctx,
                            wm_irect_t br,
                            wm_hit_zone_t zone,
                            gfx_icon_id_t icon_id,
                            bool active_highlight)
{
    if (!wm_irect_valid(br)) {
        return;
    }
    const wm_ssd_style_t *st = ctx->style;
    bool hovered = (ctx->scene->btn_hover_win == ctx->win->handle &&
                    ctx->scene->btn_hover_zone == zone);
    bool pressed = false;
    if (ctx->scene->interact_win == ctx->win->handle) {
        if (zone == WM_HIT_CLOSE_BTN && ctx->scene->interact_mode == WM_INTERACT_CLOSE_PRESS) {
            pressed = true;
        } else if (zone == WM_HIT_MAX_BTN && ctx->scene->interact_mode == WM_INTERACT_MAX_PRESS) {
            pressed = true;
        } else if (zone == WM_HIT_MIN_BTN && ctx->scene->interact_mode == WM_INTERACT_MIN_PRESS) {
            pressed = true;
        }
    }

    uint32_t bg = st->btn_bg;
    uint32_t fg = st->btn_fg;
    if (zone == WM_HIT_CLOSE_BTN && (hovered || pressed)) {
        bg = st->btn_close_hover_bg;
        fg = st->btn_close_hover_fg;
    } else if (active_highlight) {
        bg = st->btn_active_bg;
        fg = st->btn_active_fg;
    } else if (hovered || pressed) {
        bg = st->btn_hover_bg;
        fg = st->btn_hover_fg;
    }

    int32_t rad = br.w / 2;
    gfx_m3_fill_rrect(s, br.x, br.y, br.w, br.h, rad, bg);
    if (pressed) {
        gfx_m3_draw_state_layer(s, br.x, br.y, br.w, br.h, rad,
                                fg, (uint8_t)st->pressed_alpha);
    }

    uint32_t scale = wm_scale_clamp_pct(ctx->scene->scale_pct);
    int32_t icon_px = wm_scale_dp_to_px(14, scale);
    if (icon_px > br.w - 4) {
        icon_px = br.w - 4;
    }
    if (icon_px < 8) {
        icon_px = 8;
    }
    int32_t ix = br.x + (br.w - icon_px) / 2;
    int32_t iy = br.y + (br.h - icon_px) / 2;
    gfx_draw_icon(s, icon_id, ix, iy, icon_px, fg);
}

static void draw_ssd_chrome_cb(gfx_surface_t *s, void *ctx_ptr)
{
    const ssd_draw_ctx_t *ctx = (const ssd_draw_ctx_t *)ctx_ptr;
    const wm_window_t *w = ctx->win;
    const wm_ssd_style_t *st = ctx->style;
    uint32_t scale = wm_scale_clamp_pct(ctx->scene->scale_pct);
    wm_irect_t fr = wm_window_frame_rect(w);
    int32_t r = w->ssd.radius_px;
    int32_t border = w->ssd.border_px;
    int32_t title_h = w->ssd.title_h_px;

    /* 1. Base rounded container fill */
    gfx_set_clip_rect(s, ctx->clip.x, ctx->clip.y, ctx->clip.w, ctx->clip.h);
    gfx_m3_fill_rrect(s, fr.x, fr.y, fr.w, fr.h, r, st->frame_bg);

    /* 2. Titlebar band (clipped to outer rounded rect intersected with titlebar) */
    if (title_h > 0) {
        wm_irect_t tb = { fr.x, fr.y, fr.w, title_h };
        wm_irect_t tb_clip;
        if (wm_irect_intersect(tb, ctx->clip, &tb_clip)) {
            uint32_t tb_col = ctx->is_focused ? st->titlebar_active_bg
                                              : st->titlebar_inactive_bg;
            gfx_set_clip_rect(s, tb_clip.x, tb_clip.y, tb_clip.w, tb_clip.h);
            gfx_m3_fill_rrect(s, fr.x, fr.y, fr.w, fr.h, r, tb_col);

            /* Bottom divider hairline */
            if (border > 0) {
                gfx_m3_fill_rect(s, fr.x, fr.y + title_h - border,
                                 fr.w, border, st->border_color);
            }

            /* Right-side 3 capsule icon buttons */
            wm_irect_t cb = wm_window_close_btn_rect(w);
            wm_irect_t mb = wm_window_max_btn_rect(w);
            wm_irect_t minb = wm_window_min_btn_rect(w);

            gfx_icon_id_t max_icon = GFX_ICON_MAXIMIZE;
            bool split_active = false;
            if (ctx->scene->form_factor == WM_FORM_COMPACT) {
                max_icon = GFX_ICON_SPLIT;
                split_active = ctx->scene->compact_split;
            } else if (w->mode == WM_WIN_MODE_MAXIMIZED) {
                max_icon = GFX_ICON_RESTORE;
            }

            draw_ssd_button(s, ctx, minb, WM_HIT_MIN_BTN, GFX_ICON_MINIMIZE, false);
            draw_ssd_button(s, ctx, mb, WM_HIT_MAX_BTN, max_icon, split_active);
            draw_ssd_button(s, ctx, cb, WM_HIT_CLOSE_BTN, GFX_ICON_CLOSE, false);

            /* Left-aligned UTF-8 title (CJK + ASCII) clipped before leftmost button */
            int32_t pad_l = wm_scale_dp_to_px(14, scale);
            int32_t pad_r = wm_scale_dp_to_px(8, scale);
            int32_t text_x = fr.x + pad_l;
            int32_t text_max_x = fr.x + fr.w - pad_r;
            if (wm_irect_valid(minb)) {
                text_max_x = minb.x - pad_r;
            } else if (wm_irect_valid(mb)) {
                text_max_x = mb.x - pad_r;
            } else if (wm_irect_valid(cb)) {
                text_max_x = cb.x - pad_r;
            }
            if (text_max_x > text_x) {
                wm_irect_t text_box = { text_x, fr.y, text_max_x - text_x, title_h };
                wm_irect_t text_clip;
                if (wm_irect_intersect(text_box, tb_clip, &text_clip)) {
                    int32_t glyph_h = wm_scale_dp_to_px(16, scale);
                    int32_t text_y = fr.y + (title_h - glyph_h) / 2;
                    const char *title = (w->title[0] != '\0') ? w->title : "Craton Window";
                    uint32_t text_col = ctx->is_focused ? st->titlebar_active_fg
                                                        : st->titlebar_inactive_fg;
                    gfx_set_clip_rect(s, text_clip.x, text_clip.y,
                                      text_clip.w, text_clip.h);
                    gfx_cjk_draw_text(s, title, text_x, text_y, scale, text_col);
                }
            }
        }
    }

    /* 3. Rounded-corner-clipped client pixel buffer (when radius_px > 0) */
    if (ctx->client_pixels && r > 0) {
        wm_irect_t cr = wm_window_content_rect(w);
        wm_irect_t inner = {
            .x = fr.x + border,
            .y = fr.y + border,
            .w = fr.w - 2 * border,
            .h = fr.h - 2 * border,
        };
        int32_t inner_r = r > border ? r - border : 0;
        /* Blit with rounded clip first, then rely on dirty clip intersection */
        wm_irect_t blit_clip;
        if (wm_irect_intersect(cr, ctx->clip, &blit_clip)) {
            /* Use rounded clip bounded to inner frame intersected with dirty rect */
            if (blit_clip.x == inner.x && blit_clip.w == inner.w &&
                blit_clip.y + blit_clip.h == inner.y + inner.h) {
                gfx_set_rounded_clip(s, inner.x, inner.y, inner.w, inner.h, inner_r);
            } else {
                /* Clamp to dirty rect; apply rounded clip only if touching bottom corners */
                bool touches_bottom = (blit_clip.y + blit_clip.h > inner.y + inner.h - inner_r);
                if (touches_bottom && inner_r > 0) {
                    gfx_set_rounded_clip(s, inner.x, inner.y, inner.w, inner.h, inner_r);
                    /* Constrain blit sub-region to blit_clip */
                    uint32_t sx = (uint32_t)(blit_clip.x - cr.x);
                    uint32_t sy = (uint32_t)(blit_clip.y - cr.y);
                    uint32_t bw = (uint32_t)blit_clip.w;
                    uint32_t bh = (uint32_t)blit_clip.h;
                    if (sx < ctx->client_w && sy < ctx->client_h) {
                        if (sx + bw > ctx->client_w) bw = ctx->client_w - sx;
                        if (sy + bh > ctx->client_h) bh = ctx->client_h - sy;
                        uint32_t stride_px = ctx->client_stride / 4u;
                        const uint32_t *sub = ctx->client_pixels +
                                              (size_t)sy * (size_t)stride_px + sx;
                        gfx_m3_blit_xrgb(s, blit_clip.x, blit_clip.y,
                                         sub, ctx->client_stride, bw, bh);
                    }
                    goto after_client_blit;
                } else {
                    gfx_set_clip_rect(s, blit_clip.x, blit_clip.y, blit_clip.w, blit_clip.h);
                }
            }
            gfx_m3_blit_xrgb(s, cr.x, cr.y, ctx->client_pixels,
                             ctx->client_stride, ctx->client_w, ctx->client_h);
        }
    }

after_client_blit:
    /* 4. Outer hairline stroke (never black focus border) */
    gfx_set_clip_rect(s, ctx->clip.x, ctx->clip.y, ctx->clip.w, ctx->clip.h);
    if (border > 0) {
        gfx_m3_stroke_rrect(s, fr.x, fr.y, fr.w, fr.h, r, border, st->border_color);
    }

    /* Optional high-contrast accessibility focus ring (focus_ring_dp > 0) */
    if (ctx->is_focused && ctx->scene->focus_ring_dp > 0u) {
        int32_t ring_px = wm_scale_dp_to_px((int32_t)ctx->scene->focus_ring_dp, scale);
        if (ring_px > 0) {
            gfx_m3_stroke_rrect(s, fr.x, fr.y, fr.w, fr.h, r, ring_px, st->focus_ring_color);
        }
    }

    /* 5. Bottom-right resize grip indicator (Desktop resizable floating only) */
    wm_irect_t rg = wm_window_resize_grip_rect(w);
    if (wm_irect_valid(rg)) {
        int32_t t = wm_scale_hairline_px(scale);
        int32_t l1 = wm_scale_dp_to_px(7, scale);
        int32_t l2 = wm_scale_dp_to_px(4, scale);
        int32_t off = wm_scale_dp_to_px(3, scale);
        gfx_m3_fill_rect(s, rg.x + rg.w - off - l1, rg.y + rg.h - off - t, l1, t, st->resize_grip_color);
        gfx_m3_fill_rect(s, rg.x + rg.w - off - t, rg.y + rg.h - off - l1, t, l1, st->resize_grip_color);
        gfx_m3_fill_rect(s, rg.x + rg.w - off - l2, rg.y + rg.h - off - 2 * off - t, l2, t, st->resize_grip_color);
    }
}

static gfx_cursor_shape_t to_gfx_cursor_shape(wm_cursor_shape_t shape)
{
    switch (shape) {
    case WM_CURSOR_TEXT:        return GFX_CURSOR_SHAPE_TEXT;
    case WM_CURSOR_POINTER:     return GFX_CURSOR_SHAPE_POINTER;
    case WM_CURSOR_RESIZE_NWSE: return GFX_CURSOR_SHAPE_RESIZE_NWSE;
    case WM_CURSOR_RESIZE_NESW: return GFX_CURSOR_SHAPE_RESIZE_NESW;
    case WM_CURSOR_RESIZE_EW:   return GFX_CURSOR_SHAPE_RESIZE_EW;
    case WM_CURSOR_RESIZE_NS:   return GFX_CURSOR_SHAPE_RESIZE_NS;
    case WM_CURSOR_MOVE:        return GFX_CURSOR_SHAPE_MOVE;
    case WM_CURSOR_NOT_ALLOWED: return GFX_CURSOR_SHAPE_NOT_ALLOWED;
    case WM_CURSOR_ARROW:
    default:                    return GFX_CURSOR_SHAPE_ARROW;
    }
}

static wm_irect_t cursor_rect_at(int32_t x, int32_t y, wm_cursor_shape_t shape,
                                 uint32_t scale_pct)
{
    const gfx_cursor_icon_t *cur =
        gfx_cursor_get_scaled(to_gfx_cursor_shape(shape), scale_pct);
    if (!cur) {
        return (wm_irect_t){x, y, 16, 16};
    }
    return (wm_irect_t){
        x - (int32_t)cur->hot_x,
        y - (int32_t)cur->hot_y,
        (int32_t)cur->width,
        (int32_t)cur->height
    };
}

static void draw_cursor(gfx_handle_t *gfx, int32_t px, int32_t py,
                        wm_cursor_shape_t shape, uint32_t scale_pct)
{
    const gfx_cursor_icon_t *icon =
        gfx_cursor_get_scaled(to_gfx_cursor_shape(shape), scale_pct);
    if (!icon || !icon->pixels || icon->width == 0u || icon->height == 0u ||
        icon->width > 64u || icon->height > 64u) {
        return;
    }

    gfx_sprite_blit_argb(gfx, px - (int32_t)icon->hot_x,
                         py - (int32_t)icon->hot_y, icon->pixels,
                         icon->width * 4u, icon->width, icon->height);
}

void wm_render_init(wm_render_state_t *rs)
{
    if (!rs) {
        return;
    }
    memset(rs, 0, sizeof(*rs));
}

void wm_render_destroy(wm_render_state_t *rs)
{
    (void)rs;
}

static bool upload_hw_cursor_icon(gfx_handle_t *gfx, wm_cursor_shape_t shape,
                                  uint32_t scale_pct,
                                  uint32_t max_w, uint32_t max_h)
{
    const gfx_cursor_icon_t *icon =
        gfx_cursor_get_scaled(to_gfx_cursor_shape(shape), scale_pct);
    if (!icon || !icon->pixels || icon->width == 0u || icon->height == 0u ||
        icon->width > FB_CURSOR_MAX_SIZE || icon->height > FB_CURSOR_MAX_SIZE) {
        return false;
    }
    if ((max_w != 0u && icon->width > max_w) ||
        (max_h != 0u && icon->height > max_h)) {
        return false;
    }
    return gfx_cursor_set_image(gfx, icon->width, icon->height,
                                icon->hot_x, icon->hot_y,
                                icon->pixels) == 0;
}

bool wm_render_enable_hw_cursor(gfx_handle_t *gfx, wm_render_state_t *rs,
                                uint32_t scale_pct, int32_t ptr_x, int32_t ptr_y)
{
    if (!gfx || !rs) {
        return false;
    }
    struct fb_caps caps;
    memset(&caps, 0, sizeof(caps));
    if (gfx_get_display_caps(gfx, &caps) != 0) {
        return false;
    }
    if ((caps.flags & FB_CAP_HW_CURSOR) == 0u) {
        return false;
    }
    uint32_t norm_scale = wm_scale_normalize(scale_pct);
    if (!upload_hw_cursor_icon(gfx, WM_CURSOR_ARROW, norm_scale,
                               caps.max_cursor_w, caps.max_cursor_h)) {
        return false;
    }
    if (gfx_cursor_move(gfx, ptr_x, ptr_y, true) != 0) {
        (void)gfx_cursor_set_image(gfx, 0u, 0u, 0u, 0u, NULL);
        return false;
    }
    rs->hw_cursor_active = true;
    rs->hw_cursor_scale_pct = norm_scale;
    rs->hw_cursor_shape = WM_CURSOR_ARROW;
    rs->hw_cursor_max_w = caps.max_cursor_w;
    rs->hw_cursor_max_h = caps.max_cursor_h;
    rs->hw_cursor_x = ptr_x;
    rs->hw_cursor_y = ptr_y;
    rs->has_prev_cursor = false;
    return true;
}

void wm_render_sync_hw_cursor(gfx_handle_t *gfx, wm_server_t *srv,
                              wm_render_state_t *rs)
{
    if (!gfx || !srv || !rs || !rs->hw_cursor_active) {
        return;
    }
    wm_scene_t *scene = &srv->scene;
    uint32_t norm_scale = wm_scale_normalize(scene->scale_pct);
    wm_cursor_shape_t want_shape = wm_scene_effective_cursor(scene);
    if (norm_scale != rs->hw_cursor_scale_pct ||
        want_shape != rs->hw_cursor_shape) {
        if (!upload_hw_cursor_icon(gfx, want_shape, norm_scale,
                                   rs->hw_cursor_max_w, rs->hw_cursor_max_h)) {
            (void)gfx_cursor_set_image(gfx, 0u, 0u, 0u, 0u, NULL);
            rs->hw_cursor_active = false;
            rs->has_prev_cursor = false;
            wm_scene_damage_screen(scene,
                cursor_rect_at(scene->ptr_x, scene->ptr_y, want_shape, norm_scale));
            return;
        }
        rs->hw_cursor_scale_pct = norm_scale;
        rs->hw_cursor_shape = want_shape;
    }
    if (scene->ptr_x != rs->hw_cursor_x || scene->ptr_y != rs->hw_cursor_y) {
        if (gfx_cursor_move(gfx, scene->ptr_x, scene->ptr_y, true) != 0) {
            (void)gfx_cursor_set_image(gfx, 0u, 0u, 0u, 0u, NULL);
            rs->hw_cursor_active = false;
            rs->has_prev_cursor = false;
            wm_scene_damage_screen(scene,
                cursor_rect_at(scene->ptr_x, scene->ptr_y, want_shape, norm_scale));
            return;
        }
        rs->hw_cursor_x = scene->ptr_x;
        rs->hw_cursor_y = scene->ptr_y;
    }
}

bool wm_render_cursor_dirty(const wm_server_t *srv, const wm_render_state_t *rs)
{
    if (!srv || !rs || rs->hw_cursor_active) {
        return false;
    }
    const wm_scene_t *scene = &srv->scene;
    uint32_t norm_scale = wm_scale_normalize(scene->scale_pct);
    wm_cursor_shape_t shape = wm_scene_effective_cursor(scene);
    return !rs->has_prev_cursor ||
           rs->prev_cursor_ptr_x != scene->ptr_x ||
           rs->prev_cursor_ptr_y != scene->ptr_y ||
           rs->prev_cursor_shape != shape ||
           rs->prev_cursor_scale_pct != norm_scale;
}

void wm_render_frame(gfx_handle_t *gfx, wm_server_t *srv, wm_render_state_t *rs)
{
    if (!gfx || !srv || !rs) {
        return;
    }
    wm_scene_t *scene = &srv->scene;
    const wm_ssd_style_t *style = &scene->ssd_style;

    uint32_t scale_pct = wm_scale_normalize(scene->scale_pct);
    wm_cursor_shape_t cur_shape = wm_scene_effective_cursor(scene);
    wm_irect_t screen = {0, 0, scene->screen_w, scene->screen_h};
    wm_irect_t cur_cursor_clamped = {0, 0, 0, 0};
    if (!rs->hw_cursor_active) {
        wm_irect_t cur_cursor = cursor_rect_at(scene->ptr_x, scene->ptr_y,
                                               cur_shape, scale_pct);
        (void)wm_irect_intersect(cur_cursor, screen, &cur_cursor_clamped);

        if (wm_render_cursor_dirty(srv, rs)) {
            if (rs->has_prev_cursor) {
                wm_scene_damage_screen(scene, rs->prev_cursor_rect);
            }
            if (wm_irect_valid(cur_cursor_clamped)) {
                wm_scene_damage_screen(scene, cur_cursor_clamped);
            }
        }
    }

    if (scene->damage_count == 0) {
        return;
    }

    wm_irect_t dirty[GFX_PRESENT_RECTS_MAX];
    size_t dirty_count = scene->damage_count;
    if (dirty_count > GFX_PRESENT_RECTS_MAX) {
        dirty_count = 1;
        dirty[0] = screen;
    } else {
        memcpy(dirty, scene->damage, dirty_count * sizeof(dirty[0]));
    }

    wm_irect_t frames[WM_MAX_WINDOWS];
    wm_irect_t opaque_frames[WM_MAX_WINDOWS];
    wm_irect_t shadow_frames[WM_MAX_WINDOWS];
    const wm_window_t *mapped_wins[WM_MAX_WINDOWS];
    size_t mapped_n = 0;
    for (uint32_t zi = 0; zi < scene->z_count; ++zi) {
        const wm_window_t *w = wm_scene_get_window_const(scene, scene->z_order[zi]);
        if (wm_scene_window_is_visible(scene, w)) {
            wm_irect_t vf = wm_scene_visible_frame(scene, w);
            if (!wm_irect_valid(vf)) {
                continue;
            }
            mapped_wins[mapped_n] = w;
            frames[mapped_n] = vf;
            opaque_frames[mapped_n] = wm_window_opaque_rect(scene, w);
            shadow_frames[mapped_n] = wm_window_shadow_bounds(scene, w);
            mapped_n++;
        }
    }

    /* 1. Wallpaper layer: dirty minus opaque window interiors (keeps rounded corners blended) */
    wm_irect_t bg_rects[GFX_PRESENT_RECTS_MAX];
    size_t bg_n = wm_occlude_rects(dirty, dirty_count, opaque_frames, mapped_n,
                                   bg_rects, GFX_PRESENT_RECTS_MAX);
    uint32_t bg_color = to_xrgb(style->bg_surface);
    gfx_set_clip(gfx, 0, 0, (uint32_t)scene->screen_w, (uint32_t)scene->screen_h);
    for (size_t i = 0; i < bg_n; ++i) {
        wm_irect_t r = bg_rects[i];
        gfx_fill_rect(gfx, r.x, r.y,
                      (uint32_t)r.w, (uint32_t)r.h,
                      bg_color);
    }

    /* 2. Window layer (bottom -> top) with opaque upper-window occlusion culling */
    for (size_t wi = 0; wi < mapped_n; ++wi) {
        const wm_window_t *w = mapped_wins[wi];
        wm_irect_t fr = frames[wi];
        wm_irect_t sb = shadow_frames[wi];
        if (!wm_irect_valid(fr)) {
            continue;
        }

        const wm_irect_t *upper_opaque = (wi + 1u < mapped_n) ? (opaque_frames + wi + 1u) : NULL;
        size_t upper_n = (wi + 1u < mapped_n) ? (mapped_n - wi - 1u) : 0u;

        /* 2a. Elevation shadow pass (outside window body, clipped to shadow_bounds) */
        if (wm_scene_window_elevation(scene, w) != GFX_ELEVATION_0 && wm_irect_valid(sb)) {
            wm_irect_t sh_dirty[GFX_PRESENT_RECTS_MAX];
            size_t sh_n = 0;
            for (size_t di = 0; di < dirty_count && sh_n < GFX_PRESENT_RECTS_MAX; ++di) {
                wm_irect_t inter;
                if (wm_irect_intersect(dirty[di], sb, &inter)) {
                    sh_dirty[sh_n++] = inter;
                }
            }
            if (sh_n > 0) {
                wm_irect_t sh_vis[GFX_PRESENT_RECTS_MAX];
                size_t sh_vis_n = wm_occlude_rects(sh_dirty, sh_n, upper_opaque, upper_n,
                                                   sh_vis, GFX_PRESENT_RECTS_MAX);
                for (size_t vi = 0; vi < sh_vis_n; ++vi) {
                    ssd_draw_ctx_t sctx;
                    memset(&sctx, 0, sizeof(sctx));
                    sctx.scene = scene;
                    sctx.win = w;
                    sctx.style = style;
                    sctx.clip = sh_vis[vi];
                    sctx.is_focused = (scene->focused_win == w->handle);
                    gfx_set_clip(gfx, sh_vis[vi].x, sh_vis[vi].y,
                                 (uint32_t)sh_vis[vi].w, (uint32_t)sh_vis[vi].h);
                    (void)gfx_handle_draw_m3(gfx, draw_shadow_cb, &sctx);
                }
            }
        }

        /* 2b. Window body & client content */
        wm_irect_t win_dirty[GFX_PRESENT_RECTS_MAX];
        size_t win_dirty_n = 0;
        for (size_t di = 0; di < dirty_count && win_dirty_n < GFX_PRESENT_RECTS_MAX; ++di) {
            wm_irect_t inter;
            if (wm_irect_intersect(dirty[di], fr, &inter)) {
                win_dirty[win_dirty_n++] = inter;
            }
        }
        if (win_dirty_n == 0) {
            continue;
        }

        wm_irect_t vis[GFX_PRESENT_RECTS_MAX];
        size_t vis_n = wm_occlude_rects(win_dirty, win_dirty_n,
                                        upper_opaque, upper_n,
                                        vis, GFX_PRESENT_RECTS_MAX);
        if (vis_n == 0) {
            continue;
        }

        bool is_focused = (scene->focused_win == w->handle);
        const wm_shm_slot_t *slot = wm_server_get_active_slot(srv, w->handle);
        const uint32_t *pixels = (slot && slot->mapped && slot->addr)
                                     ? (const uint32_t *)slot->addr
                                     : NULL;
        uint32_t stride = slot ? slot->stride : 0u;
        uint32_t bw = slot ? slot->width : 0u;
        uint32_t bh = slot ? slot->height : 0u;
        bool has_pixels = (pixels != NULL && stride >= 4u && bw > 0u && bh > 0u);

        wm_irect_t cr = wm_window_content_rect(w);
        bool has_ssd = (w->ssd.title_h_px > 0 || w->ssd.border_px > 0);
        bool rounded_client = (w->ssd.radius_px > 0);

        for (size_t vi = 0; vi < vis_n; ++vi) {
            wm_irect_t clip = vis[vi];
            gfx_set_clip(gfx, clip.x, clip.y, (uint32_t)clip.w, (uint32_t)clip.h);

            if (has_ssd) {
                ssd_draw_ctx_t sctx;
                memset(&sctx, 0, sizeof(sctx));
                sctx.scene = scene;
                sctx.win = w;
                sctx.style = style;
                sctx.clip = clip;
                sctx.is_focused = is_focused;
                if (rounded_client && has_pixels) {
                    sctx.client_pixels = pixels;
                    sctx.client_stride = stride;
                    sctx.client_w = bw;
                    sctx.client_h = bh;
                }
                (void)gfx_handle_draw_m3(gfx, draw_ssd_chrome_cb, &sctx);
            }

            if (!rounded_client) {
                if (has_pixels) {
                    wm_irect_t content_vis;
                    if (wm_irect_intersect(cr, clip, &content_vis)) {
                        uint32_t sx = (uint32_t)(content_vis.x - cr.x);
                        uint32_t sy = (uint32_t)(content_vis.y - cr.y);
                        uint32_t blit_w = (uint32_t)content_vis.w;
                        uint32_t blit_h = (uint32_t)content_vis.h;
                        if (sx < bw && sy < bh) {
                            if (sx + blit_w > bw) {
                                blit_w = bw - sx;
                            }
                            if (sy + blit_h > bh) {
                                blit_h = bh - sy;
                            }
                            uint32_t stride_px = stride / 4u;
                            const uint32_t *sub = pixels +
                                                  (size_t)sy * (size_t)stride_px + sx;
                            uint32_t mid = pixels[(size_t)(bh / 2u) * (size_t)stride_px +
                                                  (bw / 2u)];
                            if ((w->layer == WM_LAYER_TOP ||
                                 w->layer == WM_LAYER_OVERLAY) &&
                                (mid >> 24) != 0u) {
                                gfx_sprite_blit_argb(gfx, content_vis.x,
                                                     content_vis.y, sub, stride,
                                                     blit_w, blit_h);
                            } else {
                                gfx_sprite_blit(gfx, content_vis.x, content_vis.y,
                                                sub, stride, blit_w, blit_h,
                                                false, 0);
                            }
                        }
                    }
                } else if (!has_ssd) {
                    gfx_fill_rect(gfx, cr.x, cr.y,
                                  (uint32_t)cr.w, (uint32_t)cr.h,
                                  to_xrgb(style->frame_bg));
                }
            }
        }
    }

    /* 3. Software cursor (skipped when hardware cursor plane is active) */
    if (!rs->hw_cursor_active && wm_irect_valid(cur_cursor_clamped)) {
        for (size_t i = 0; i < dirty_count; ++i) {
            wm_irect_t inter;
            if (wm_irect_intersect(dirty[i], cur_cursor_clamped, &inter)) {
                gfx_set_clip(gfx, inter.x, inter.y, (uint32_t)inter.w, (uint32_t)inter.h);
                draw_cursor(gfx, scene->ptr_x, scene->ptr_y, cur_shape, scale_pct);
            }
        }
    }

    /* 4. Single atomic batch present */
    gfx_rect_t present_rects[GFX_PRESENT_RECTS_MAX];
    for (size_t i = 0; i < dirty_count; ++i) {
        present_rects[i].x = dirty[i].x;
        present_rects[i].y = dirty[i].y;
        present_rects[i].w = (uint32_t)dirty[i].w;
        present_rects[i].h = (uint32_t)dirty[i].h;
    }
    uint32_t completed = 0;
    (void)gfx_present_rects(gfx, present_rects, (uint32_t)dirty_count, &completed);

    wm_scene_clear_damage(scene);
    if (!rs->hw_cursor_active) {
        rs->has_prev_cursor = wm_irect_valid(cur_cursor_clamped);
        rs->prev_cursor_rect = cur_cursor_clamped;
        rs->prev_cursor_shape = cur_shape;
        rs->prev_cursor_scale_pct = scale_pct;
        rs->prev_cursor_ptr_x = scene->ptr_x;
        rs->prev_cursor_ptr_y = scene->ptr_y;
    } else {
        rs->has_prev_cursor = false;
    }
}
