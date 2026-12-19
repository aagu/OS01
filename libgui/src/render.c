/*
 * render.c — 原生控件树渲染、脏区调度与条带上传（GUI-4）
 *
 * 屏幕模式严格按 platform->buffer_lines 分水平条带光栅化到 draw_buf 并经
 * gfx_sprite_blit 上传；离屏模式直接光栅化到 shadow_canvas。光标在每个脏区
 * 末按裁剪框叠加，保证与控件树严格同帧呈现。
 */

#include <gui/gui_layout.h>
#include <gui/gui_platform.h>
#include <gui/gui_theme.h>
#include <gui/gui_widget.h>
#include <gui_cursor_icon.h>
#include <gui_font_private.h>
#include <gui_input_private.h>
#include <gui_tick.h>
#include <gui_resource_private.h>
#include <gui_platform_private.h>
#include <gui_render_private.h>
#include <gui_theme_private.h>
#include <gui_widget_private.h>
#include <gfx.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* ── 脏区标记 ─────────────────────────────────────────────────────── */

void gui_platform_mark_full_dirty(gui_platform_t *platform)
{
    if (!platform) {
        return;
    }
    platform->render_full_dirty = true;
    platform->render_dirty_count = 0;
}

void gui_platform_mark_layout_dirty(gui_platform_t *platform)
{
    if (!platform) {
        return;
    }
    platform->needs_layout = true;
    platform->render_full_dirty = true;
    platform->render_dirty_count = 0;
}

void gui_platform_mark_dirty_rect(gui_platform_t *platform, int32_t x, int32_t y, int32_t w,
                                  int32_t h)
{
    if (!platform || w <= 0 || h <= 0) {
        return;
    }
    if (platform->render_full_dirty) {
        return;
    }
    int32_t x1 = x < 0 ? 0 : x;
    int32_t y1 = y < 0 ? 0 : y;
    int32_t x2 = x + w;
    int32_t y2 = y + h;
    if (x2 > (int32_t)platform->width) x2 = (int32_t)platform->width;
    if (y2 > (int32_t)platform->height) y2 = (int32_t)platform->height;
    if (x1 >= x2 || y1 >= y2) {
        return;
    }
    if (platform->render_dirty_count >= GUI_DIRTY_MAX) {
        gui_platform_mark_full_dirty(platform);
        return;
    }
    gfx_rect_t *r = &platform->render_dirty[platform->render_dirty_count++];
    r->x = (uint32_t)x1;
    r->y = (uint32_t)y1;
    r->w = (uint32_t)(x2 - x1);
    r->h = (uint32_t)(y2 - y1);
}

static void record_present_dirty(gui_platform_t *platform, uint32_t x, uint32_t y,
                                 uint32_t w, uint32_t h)
{
    if (platform->dirty_overflow) {
        return;
    }
    if (platform->dirty_count >= GUI_DIRTY_MAX) {
        platform->dirty_count = 0;
        platform->dirty_overflow = true;
        return;
    }
    platform->dirty_rects[platform->dirty_count].x = x;
    platform->dirty_rects[platform->dirty_count].y = y;
    platform->dirty_rects[platform->dirty_count].w = w;
    platform->dirty_rects[platform->dirty_count].h = h;
    platform->dirty_count++;
}

/* ── 文本与控件内容渲染 ───────────────────────────────────────────── */

static int32_t measure_line_width(gui_platform_t *platform, gui_theme_font_t role,
                                  const char *start, const char *end)
{
    int32_t w = 0;
    const char *p = start;
    while (p < end) {
        uint32_t cp = gui_font_utf8_next(&p);
        gui_glyph_view_t g;
        gui_font_lookup_glyph(role, platform->fallback_fonts[role], cp, &g);
        w += (int32_t)g.advance;
    }
    return w;
}

static void draw_text_line(gui_platform_t *platform, const gui_raster_target_t *s,
                           gui_theme_font_t role, const char *start, const char *end,
                           int32_t pen_x, int32_t line_y, int32_t ascent,
                           uint32_t rgb, uint8_t opa)
{
    const char *p = start;
    while (p < end) {
        uint32_t cp = gui_font_utf8_next(&p);
        gui_glyph_view_t g;
        gui_font_lookup_glyph(role, platform->fallback_fonts[role], cp, &g);
        if (g.width > 0 && g.height > 0 && g.bitmap != NULL) {
            int32_t gx = pen_x + (int32_t)g.bearing_x;
            int32_t gy = line_y + ascent - (int32_t)g.bearing_y;
            gui_prim_blit_a8(s, gx, gy, (int32_t)g.width, (int32_t)g.height,
                             g.bitmap, (int32_t)g.width, rgb, opa);
        }
        pen_x += (int32_t)g.advance;
    }
}

static void render_label_text(gui_platform_t *platform, const gui_raster_target_t *s,
                              const gui_widget_slot_t *slot, const gui_resolved_style_t *st,
                              int32_t box_x, int32_t box_y, int32_t box_w, int32_t box_h)
{
    if (!slot->text || slot->text[0] == '\0' || box_w <= 0 || box_h <= 0) {
        return;
    }
    const gui_builtin_font_t *bf = gui_font_get_builtin(st->font);
    int32_t line_h = bf ? (int32_t)bf->line_height : 16;
    int32_t ascent = bf ? (int32_t)bf->ascender : 12;

    gui_raster_target_t clipped = *s;
    gui_clip_t text_box = { box_x, box_y, box_x + box_w, box_y + box_h };
    if (!gui_clip_intersect(s->clip, text_box, &clipped.clip)) {
        return;
    }

    const char *p = slot->text;
    int32_t y = box_y;
    bool wrap = (slot->text_mode == GUI_TEXT_MODE_WRAP);

    while (*p != '\0' && y < box_y + box_h) {
        const char *line_start = p;
        const char *line_end = p;
        int32_t line_w = 0;

        while (*p != '\0') {
            if (*p == '\n') {
                line_end = p;
                p++;
                break;
            }
            const char *prev = p;
            uint32_t cp = gui_font_utf8_next(&p);
            gui_glyph_view_t g;
            gui_font_lookup_glyph(st->font, platform->fallback_fonts[st->font], cp, &g);
            if (wrap && line_w > 0 && line_w + (int32_t)g.advance > box_w) {
                p = prev;
                line_end = prev;
                break;
            }
            line_w += (int32_t)g.advance;
            line_end = p;
        }

        int32_t draw_x = box_x;
        if (slot->text_align == GUI_TEXT_ALIGN_CENTER) {
            draw_x = box_x + (box_w - line_w) / 2;
        } else if (slot->text_align == GUI_TEXT_ALIGN_RIGHT) {
            draw_x = box_x + (box_w - line_w);
        }

        draw_text_line(platform, &clipped, st->font, line_start, line_end,
                       draw_x, y, ascent, st->text_rgb, st->text_opa);
        y += line_h;
    }
}

static void render_slider(const gui_raster_target_t *s, const gui_widget_slot_t *slot,
                          const gui_resolved_style_t *st, bool enabled)
{
    const gui_theme_colors_t *c = gui_theme_colors();
    int32_t x = slot->geom_x;
    int32_t y = slot->geom_y;
    int32_t w = slot->geom_width;
    int32_t h = slot->geom_height;
    if (w <= 4 || h <= 4) {
        return;
    }

    int32_t knob_r = 8;
    int32_t track_h = 6;
    int32_t track_x = x + knob_r;
    int32_t track_w = w - 2 * knob_r;
    if (track_w < 2) {
        track_x = x + 2;
        track_w = w - 4;
    }
    int32_t track_y = y + (h - track_h) / 2;
    uint8_t opa = enabled ? 255u : 128u;

    /* 轨道底色 */
    gui_prim_fill_rounded_rect(s, track_x, track_y, track_w, track_h, 3,
                               c->surface_variant, opa);

    /* 计算填充占比 */
    int32_t range = slot->slider_max - slot->slider_min;
    int32_t val = slot->slider_value - slot->slider_min;
    if (val < 0) val = 0;
    if (range > 0 && val > range) val = range;
    int32_t fill_w = (range > 0) ? (int32_t)(((int64_t)track_w * (int64_t)val) / (int64_t)range) : 0;

    uint32_t accent = enabled ? st->bg_rgb : c->on_surface_variant;
    if (fill_w > 0) {
        gui_prim_fill_rounded_rect(s, track_x, track_y, fill_w, track_h, 3, accent, opa);
    }

    /* 滑块旋钮 */
    int32_t knob_cx = track_x + fill_w;
    int32_t knob_cy = y + h / 2;
    gui_prim_fill_rounded_rect(s, knob_cx - knob_r, knob_cy - knob_r,
                               knob_r * 2, knob_r * 2, knob_r, accent, opa);
    gui_prim_stroke_rounded_rect(s, knob_cx - knob_r, knob_cy - knob_r,
                                 knob_r * 2, knob_r * 2, knob_r, 1, c->surface, opa);
}

static void render_textinput(gui_platform_t *platform, const gui_raster_target_t *s,
                             const gui_widget_slot_t *slot, const gui_resolved_style_t *st,
                             bool focused, bool enabled)
{
    const gui_theme_colors_t *c = gui_theme_colors();
    int32_t pad_l = slot->pad_left > 0 ? slot->pad_left : 8;
    int32_t pad_r = slot->pad_right > 0 ? slot->pad_right : 8;
    int32_t box_x = slot->geom_x + pad_l;
    int32_t box_w = slot->geom_width - pad_l - pad_r;
    if (box_w <= 0) {
        return;
    }

    const gui_builtin_font_t *bf = gui_font_get_builtin(st->font);
    int32_t line_h = bf ? (int32_t)bf->line_height : 16;
    int32_t ascent = bf ? (int32_t)bf->ascender : 12;
    int32_t text_y = slot->geom_y + (slot->geom_height - line_h) / 2;

    gui_raster_target_t clipped = *s;
    gui_clip_t inner = { box_x, slot->geom_y + 2, box_x + box_w,
                         slot->geom_y + slot->geom_height - 2 };
    if (!gui_clip_intersect(s->clip, inner, &clipped.clip)) {
        return;
    }

    const char *txt = slot->text ? slot->text : "";
    size_t len = slot->text_len;
    size_t cur = slot->textinput_cursor;
    if (cur > len) cur = len;

    int32_t cursor_px = measure_line_width(platform, st->font, txt, txt + cur);
    int32_t scroll_x = slot->textinput_scroll_x;
    if (cursor_px - scroll_x > box_w - 4) {
        scroll_x = cursor_px - (box_w - 4);
    }
    if (cursor_px - scroll_x < 0) {
        scroll_x = cursor_px;
    }
    if (scroll_x < 0) {
        scroll_x = 0;
    }

    if (len > 0) {
        draw_text_line(platform, &clipped, st->font, txt, txt + len,
                       box_x - scroll_x, text_y, ascent, st->text_rgb, st->text_opa);
    }

    /* 聚焦时绘制 2px 插入符 */
    if (focused && enabled) {
        int32_t caret_x = box_x + cursor_px - scroll_x;
        gui_prim_fill_rect(&clipped, caret_x, text_y, 2, line_h, c->primary, 255u);
    }
}

static void render_widget_recursive(gui_platform_t *platform, const gui_raster_target_t *s,
                                    int32_t idx, bool ancestor_enabled)
{
    if (idx < 0 || idx >= GUI_WIDGET_REGISTRY_CAPACITY) {
        return;
    }
    gui_widget_registry_t *reg = platform->registry;
    const gui_widget_slot_t *slot = &reg->slots[idx];
    if (slot->state != GUI_WIDGET_SLOT_LIVE) {
        return;
    }
    if ((slot->flags & GUI_WIDGET_FLAG_VISIBLE) == 0u) {
        return;
    }

    bool enabled = ancestor_enabled && ((slot->flags & GUI_WIDGET_FLAG_ENABLED) != 0u);
    bool focused = (slot->state_flags & GUI_WIDGET_STATE_FOCUSED) != 0u;
    bool hovered = (slot->state_flags & GUI_WIDGET_STATE_HOVERED) != 0u;
    bool pressed = (slot->state_flags & GUI_WIDGET_STATE_PRESSED) != 0u;

    gui_resolved_style_t st;
    gui_theme_resolve_style(slot->kind, &slot->appearance, enabled, focused, hovered, pressed, &st);

    /* 阴影可能超出控件自身边界，先以扩展边界判断是否与当前裁剪区相交 */
    int32_t pad_shadow = st.shadow_w + st.shadow_offset_y + 2;
    gui_clip_t ext_box = {
        slot->geom_x - pad_shadow,
        slot->geom_y - pad_shadow,
        slot->geom_x + slot->geom_width + pad_shadow,
        slot->geom_y + slot->geom_height + pad_shadow
    };
    gui_clip_t dummy;
    if (!gui_clip_intersect(ext_box, s->clip, &dummy)) {
        return;
    }

    /* 1. 阴影 */
    if (st.shadow_w > 0 && st.shadow_opa > 0u && slot->geom_width > 0 && slot->geom_height > 0) {
        gui_prim_draw_shadow(s, slot->geom_x, slot->geom_y, slot->geom_width, slot->geom_height,
                             st.radius, st.shadow_w, st.shadow_offset_y,
                             st.shadow_rgb, st.shadow_opa);
    }

    /* 2. 背景（SLIDER 自绘轨道与旋钮，不整块填满） */
    if (slot->kind != GUI_WIDGET_SLIDER && st.bg_opa > 0u &&
        slot->geom_width > 0 && slot->geom_height > 0) {
        gui_prim_fill_rounded_rect(s, slot->geom_x, slot->geom_y,
                                   slot->geom_width, slot->geom_height,
                                   st.radius, st.bg_rgb, st.bg_opa);
    }

    /* 3. 控件特有内容 */
    if (slot->kind == GUI_WIDGET_LABEL) {
        int32_t bx = slot->geom_x + slot->pad_left;
        int32_t by = slot->geom_y + slot->pad_top;
        int32_t bw = slot->geom_width - slot->pad_left - slot->pad_right;
        int32_t bh = slot->geom_height - slot->pad_top - slot->pad_bottom;
        render_label_text(platform, s, slot, &st, bx, by, bw, bh);
    } else if (slot->kind == GUI_WIDGET_SLIDER) {
        render_slider(s, slot, &st, enabled);
    } else if (slot->kind == GUI_WIDGET_TEXTINPUT) {
        render_textinput(platform, s, slot, &st, focused, enabled);
    } else if (slot->kind == GUI_WIDGET_BUTTON && slot->icon != GUI_ICON_NONE) {
        const uint8_t *bmp = gui_icon_get_bitmap(slot->icon);
        if (bmp) {
            int32_t ix = slot->geom_x + (slot->geom_width - GUI_ICON_SIZE) / 2;
            int32_t iy = slot->geom_y + (slot->geom_height - GUI_ICON_SIZE) / 2;
            gui_prim_blit_a8(s, ix, iy, GUI_ICON_SIZE, GUI_ICON_SIZE,
                             bmp, GUI_ICON_SIZE, st.text_rgb, st.text_opa);
        }
    }

    /* 4. 子控件（按创建顺序绘制，裁剪到父容器边界） */
    if (slot->first_child_idx >= 0) {
        gui_raster_target_t child_surf = *s;
        gui_clip_t self_box = {
            slot->geom_x,
            slot->geom_y,
            slot->geom_x + slot->geom_width,
            slot->geom_y + slot->geom_height
        };
        if (gui_clip_intersect(s->clip, self_box, &child_surf.clip)) {
            int32_t cidx = slot->first_child_idx;
            while (cidx >= 0 && cidx < GUI_WIDGET_REGISTRY_CAPACITY) {
                render_widget_recursive(platform, &child_surf, cidx, enabled);
                cidx = reg->slots[cidx].next_sibling_idx;
            }
        }
    }

    /* 5. 可滚动容器的细滚动条指示器 */
    if (slot->scroll_v && slot->content_h > slot->geom_height && slot->geom_height > 8) {
        const gui_theme_colors_t *c = gui_theme_colors();
        int32_t track_h = slot->geom_height - 4;
        int32_t thumb_h = (int32_t)(((int64_t)track_h * (int64_t)slot->geom_height)
                                    / (int64_t)slot->content_h);
        if (thumb_h < 12) thumb_h = 12;
        if (thumb_h > track_h) thumb_h = track_h;
        int32_t max_scroll = slot->content_h - slot->geom_height;
        int32_t thumb_y = slot->geom_y + 2;
        if (max_scroll > 0 && track_h > thumb_h) {
            thumb_y += (int32_t)(((int64_t)(track_h - thumb_h) * (int64_t)slot->scroll_y)
                                 / (int64_t)max_scroll);
        }
        gui_prim_fill_rounded_rect(s, slot->geom_x + slot->geom_width - 5, thumb_y,
                                   3, thumb_h, 1, c->outline_variant, 200u);
    }

    /* 6. 普通边框与焦点环（焦点环绘制在最外层，不被背景或子项遮挡） */
    if (st.border_w > 0 && st.border_opa > 0u && slot->geom_width > 0 && slot->geom_height > 0) {
        gui_prim_stroke_rounded_rect(s, slot->geom_x, slot->geom_y,
                                     slot->geom_width, slot->geom_height,
                                     st.radius, st.border_w, st.border_rgb, st.border_opa);
    }
    if (st.focus_ring_w > 0 && st.focus_ring_opa > 0u &&
        slot->geom_width > 0 && slot->geom_height > 0) {
        gui_prim_stroke_rounded_rect(s, slot->geom_x, slot->geom_y,
                                     slot->geom_width, slot->geom_height,
                                     st.radius, st.focus_ring_w,
                                     st.focus_ring_rgb, st.focus_ring_opa);
    }
}

static void render_region_into_surface(gui_platform_t *platform, const gui_raster_target_t *s)
{
    const gui_theme_colors_t *c = gui_theme_colors();

    /* 桌面壁纸底色（surface_dim = #D8D2E4） */
    gui_prim_fill_rect(s, s->clip.x1, s->clip.y1,
                       s->clip.x2 - s->clip.x1, s->clip.y2 - s->clip.y1,
                       c->surface, 255u);

    /* WB-4: 合成背景层（z_order < 0） */
    gui_layer_composite_pass(platform, s, false);

    /* 按创建顺序渲染顶层根控件 */
    if (platform->registry) {
        int32_t ridx = platform->registry->root_first_idx;
        while (ridx >= 0 && ridx < GUI_WIDGET_REGISTRY_CAPACITY) {
            render_widget_recursive(platform, s, ridx, true);
            ridx = platform->registry->slots[ridx].next_sibling_idx;
        }
    }

    /* WB-4: 合成前景层（z_order >= 0） */
    gui_layer_composite_pass(platform, s, true);

    /* 顶层叠加 ARGB8888 鼠标光标（窗口模式由合成器统一绘制，不自绘） */
    if (platform->mode != GUI_MODE_WINDOWED &&
        platform->input && platform->input->dispatch.cursor_shown) {
        gui_prim_blit_argb8888(s,
                               platform->input->dispatch.cursor_x,
                               platform->input->dispatch.cursor_y,
                               (int32_t)gui_cursor_icon.width,
                               (int32_t)gui_cursor_icon.height,
                               gui_cursor_icon.pixels,
                               (int32_t)gui_cursor_icon.width);
    }
}

void gui_render_frame(gui_platform_t *platform)
{
    if (!platform) {
        return;
    }

    memset(&platform->step_timing, 0, sizeof(platform->step_timing));

    if (platform->needs_layout) {
        uint64_t t0 = 0, t1 = 0;
        bool has_t0 = (gui_tick_now_ns(&t0) == 0);
        gui_layout_update(platform);
        if (has_t0 && gui_tick_now_ns(&t1) == 0) {
            platform->step_timing.layout_ns = gui_timing_delta_ns(t0, t1);
        }
    }

    if (!platform->render_full_dirty && platform->render_dirty_count == 0u) {
        return;
    }

    gfx_rect_t rects[GUI_DIRTY_MAX];
    uint32_t count = 0;
    bool was_full = platform->render_full_dirty;
    if (was_full) {
        rects[0].x = 0;
        rects[0].y = 0;
        rects[0].w = platform->width;
        rects[0].h = platform->height;
        count = 1;
    } else {
        count = platform->render_dirty_count;
        memcpy(rects, platform->render_dirty, count * sizeof(gfx_rect_t));
    }

    platform->render_full_dirty = false;
    platform->render_dirty_count = 0;

    platform->step_timing.full_frame = was_full ? 1u : 0u;
    platform->step_timing.dirty_rects = count;

    if (platform->mode == GUI_MODE_OFFSCREEN || platform->mode == GUI_MODE_WINDOWED) {
        if (!platform->shadow_canvas) {
            return;
        }
        uint64_t draw_ns = 0;
        uint64_t bytes = 0;
        for (uint32_t i = 0; i < count; i++) {
            gui_raster_target_t s;
            s.pixels = platform->shadow_canvas;
            s.width = (int32_t)platform->width;
            s.height = (int32_t)platform->height;
            s.stride_px = (int32_t)platform->width;
            s.origin_x = 0;
            s.origin_y = 0;
            s.clip.x1 = (int32_t)rects[i].x;
            s.clip.y1 = (int32_t)rects[i].y;
            s.clip.x2 = (int32_t)(rects[i].x + rects[i].w);
            s.clip.y2 = (int32_t)(rects[i].y + rects[i].h);

            uint64_t t0 = 0, t1 = 0;
            bool has_t0 = (gui_tick_now_ns(&t0) == 0);
            render_region_into_surface(platform, &s);
            if (has_t0 && gui_tick_now_ns(&t1) == 0) {
                draw_ns = gui_timing_sat_add(draw_ns, gui_timing_delta_ns(t0, t1));
            }
            if (platform->mode == GUI_MODE_OFFSCREEN) {
                bytes = gui_timing_sat_add(bytes,
                    (uint64_t)rects[i].w * (uint64_t)rects[i].h * 4ULL);
            }
            if (platform->mode == GUI_MODE_WINDOWED) {
                if (was_full) {
                    platform->dirty_overflow = true;
                } else {
                    record_present_dirty(platform, rects[i].x, rects[i].y,
                                         rects[i].w, rects[i].h);
                }
            }
            platform->flush_count++;
            platform->pending_present = true;
        }
        platform->step_timing.rendered = true;
        platform->step_timing.draw_ns = draw_ns;
        platform->step_timing.upload_bytes = bytes;
        return;
    }

    /* 屏幕模式：按 buffer_lines 分水平条带光栅化到 draw_buf 后经 gfx_sprite_blit 上传 */
    if (!platform->gfx || !platform->draw_buf || platform->buffer_lines == 0u) {
        return;
    }

    uint64_t draw_ns = 0;
    uint64_t blit_ns = 0;
    uint64_t bytes = 0;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t rx = rects[i].x;
        uint32_t ry = rects[i].y;
        uint32_t rw = rects[i].w;
        uint32_t rh = rects[i].h;
        uint32_t y_off = 0;

        while (y_off < rh) {
            uint32_t sh = rh - y_off;
            if (sh > platform->buffer_lines) {
                sh = platform->buffer_lines;
            }
            uint32_t sy = ry + y_off;

            gui_raster_target_t s;
            s.pixels = platform->draw_buf;
            s.width = (int32_t)rw;
            s.height = (int32_t)sh;
            s.stride_px = (int32_t)rw;
            s.origin_x = (int32_t)rx;
            s.origin_y = (int32_t)sy;
            s.clip.x1 = (int32_t)rx;
            s.clip.y1 = (int32_t)sy;
            s.clip.x2 = (int32_t)(rx + rw);
            s.clip.y2 = (int32_t)(sy + sh);

            uint64_t t0 = 0, t1 = 0, t2 = 0;
            bool has_t0 = (gui_tick_now_ns(&t0) == 0);
            render_region_into_surface(platform, &s);
            bool has_t1 = has_t0 && (gui_tick_now_ns(&t1) == 0);
            if (has_t1) {
                draw_ns = gui_timing_sat_add(draw_ns, gui_timing_delta_ns(t0, t1));
            }

            gfx_sprite_blit(platform->gfx, (int32_t)rx, (int32_t)sy,
                            platform->draw_buf, rw * 4u, rw, sh, false, 0);
            if (has_t1 && gui_tick_now_ns(&t2) == 0) {
                blit_ns = gui_timing_sat_add(blit_ns, gui_timing_delta_ns(t1, t2));
            }
            bytes = gui_timing_sat_add(bytes, (uint64_t)rw * (uint64_t)sh * 4ULL);

            if (was_full) {
                platform->dirty_overflow = true;
            } else {
                record_present_dirty(platform, rx, sy, rw, sh);
            }
            platform->pending_present = true;
            platform->flush_count++;

            y_off += sh;
        }
    }
    platform->step_timing.rendered = true;
    platform->step_timing.draw_ns = draw_ns;
    platform->step_timing.blit_ns = blit_ns;
    platform->step_timing.upload_bytes = bytes;
}
