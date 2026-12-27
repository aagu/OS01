/*
 * render_prim.c — 纯整数 XRGB8888 软件光栅化图元（GUI-4）
 *
 * 所有绘制均做严格裁剪，不依赖浮点运算，适用于 x86_64 与 aarch64
 * freestanding/userland 与宿主测试构建。
 */

#include <gui_render_private.h>

#include <stdbool.h>
#include <stdint.h>

uint32_t gui_color_blend_rgb(uint32_t dst_xrgb, uint32_t src_rgb, uint8_t alpha)
{
    if (alpha == 0u) {
        return dst_xrgb;
    }
    if (alpha == 255u) {
        return src_rgb & 0x00FFFFFFu;
    }
    uint32_t inv = 255u - (uint32_t)alpha;
    uint32_t dr = (dst_xrgb >> 16) & 0xFFu;
    uint32_t dg = (dst_xrgb >> 8) & 0xFFu;
    uint32_t db = dst_xrgb & 0xFFu;

    uint32_t sr = (src_rgb >> 16) & 0xFFu;
    uint32_t sg = (src_rgb >> 8) & 0xFFu;
    uint32_t sb = src_rgb & 0xFFu;

    uint32_t r = (sr * alpha + dr * inv + 127u) / 255u;
    uint32_t g = (sg * alpha + dg * inv + 127u) / 255u;
    uint32_t b = (sb * alpha + db * inv + 127u) / 255u;
    return (r << 16) | (g << 8) | b;
}

static inline void blend_pixel(const gui_raster_target_t *s, int32_t sx, int32_t sy,
                               uint32_t rgb, uint8_t alpha)
{
    int32_t bx = sx - s->origin_x;
    int32_t by = sy - s->origin_y;
    uint32_t *dst = &s->pixels[(size_t)by * (size_t)s->stride_px + (size_t)bx];
    if (alpha == 255u) {
        *dst = rgb & 0x00FFFFFFu;
    } else if (alpha > 0u) {
        *dst = gui_color_blend_rgb(*dst, rgb, alpha);
    }
}

void gui_prim_fill_rect(const gui_raster_target_t *s, int32_t x, int32_t y, int32_t w, int32_t h,
                        uint32_t rgb, uint8_t alpha)
{
    if (!s || !s->pixels || w <= 0 || h <= 0 || alpha == 0u) {
        return;
    }
    gui_clip_t box = { x, y, x + w, y + h };
    gui_clip_t vis;
    if (!gui_clip_intersect(box, s->clip, &vis)) {
        return;
    }

    uint32_t color = rgb & 0x00FFFFFFu;
    if (alpha == 255u) {
        for (int32_t py = vis.y1; py < vis.y2; py++) {
            uint32_t *row = &s->pixels[(size_t)(py - s->origin_y) * (size_t)s->stride_px
                                       + (size_t)(vis.x1 - s->origin_x)];
            int32_t len = vis.x2 - vis.x1;
            for (int32_t i = 0; i < len; i++) {
                row[i] = color;
            }
        }
    } else {
        for (int32_t py = vis.y1; py < vis.y2; py++) {
            uint32_t *row = &s->pixels[(size_t)(py - s->origin_y) * (size_t)s->stride_px
                                       + (size_t)(vis.x1 - s->origin_x)];
            int32_t len = vis.x2 - vis.x1;
            for (int32_t i = 0; i < len; i++) {
                row[i] = gui_color_blend_rgb(row[i], color, alpha);
            }
        }
    }
}

/*
 * 4x4 整数超采样计算圆角像素覆盖度（0..255）。
 * (px, py) 为屏幕像素坐标，(cx, cy) 为圆角圆心坐标（以半像素为单位：2*x），
 * r 为圆角半径（像素）。
 */
static uint8_t corner_coverage(int32_t px, int32_t py, int32_t cx, int32_t cy, int32_t r)
{
    /* 坐标放大 8 倍：每像素内 4 个子采样点位于 +1, +3, +5, +7。
     * 圆心在 (cx * 8, cy * 8)，半径 r * 8。 */
    int64_t r2 = (int64_t)r * 8 * (int64_t)r * 8;
    int64_t cx8 = (int64_t)cx * 8;
    int64_t cy8 = (int64_t)cy * 8;
    int32_t hits = 0;

    for (int32_t sy = 1; sy <= 7; sy += 2) {
        int64_t dy = (int64_t)py * 8 + sy - cy8;
        int64_t dy2 = dy * dy;
        for (int32_t sx = 1; sx <= 7; sx += 2) {
            int64_t dx = (int64_t)px * 8 + sx - cx8;
            if (dx * dx + dy2 <= r2) {
                hits++;
            }
        }
    }
    return (uint8_t)((hits * 255 + 8) / 16);
}

/* 判断屏幕点 (px, py) 相对于圆角矩形 [x, y, x+w, y+h] 半径 r 的覆盖度 (0..255)。 */
static uint8_t rrect_pixel_cov(int32_t px, int32_t py, int32_t x, int32_t y,
                               int32_t w, int32_t h, int32_t r)
{
    if (px < x || px >= x + w || py < y || py >= y + h) {
        return 0u;
    }
    if (r <= 0) {
        return 255u;
    }
    int32_t x_left = x + r;
    int32_t x_right = x + w - r;
    int32_t y_top = y + r;
    int32_t y_bot = y + h - r;

    if (px < x_left && py < y_top) {
        return corner_coverage(px, py, x_left, y_top, r);
    }
    if (px >= x_right && py < y_top) {
        return corner_coverage(px, py, x_right, y_top, r);
    }
    if (px < x_left && py >= y_bot) {
        return corner_coverage(px, py, x_left, y_bot, r);
    }
    if (px >= x_right && py >= y_bot) {
        return corner_coverage(px, py, x_right, y_bot, r);
    }
    return 255u;
}

void gui_prim_fill_rounded_rect(const gui_raster_target_t *s, int32_t x, int32_t y, int32_t w, int32_t h,
                                int32_t radius, uint32_t rgb, uint8_t alpha)
{
    if (!s || !s->pixels || w <= 0 || h <= 0 || alpha == 0u) {
        return;
    }
    if (radius <= 0) {
        gui_prim_fill_rect(s, x, y, w, h, rgb, alpha);
        return;
    }
    int32_t max_r = (w < h ? w : h) / 2;
    if (radius > max_r) {
        radius = max_r;
    }
    if (radius <= 0) {
        gui_prim_fill_rect(s, x, y, w, h, rgb, alpha);
        return;
    }

    gui_clip_t box = { x, y, x + w, y + h };
    gui_clip_t vis;
    if (!gui_clip_intersect(box, s->clip, &vis)) {
        return;
    }

    int32_t y_top = y + radius;
    int32_t y_bot = y + h - radius;
    int32_t x_left = x + radius;
    int32_t x_right = x + w - radius;

    /* 1. 中段整行快速填充（不含圆角区域） */
    if (y_top < y_bot) {
        gui_prim_fill_rect(s, x, y_top, w, y_bot - y_top, rgb, alpha);
    }
    /* 2. 顶/底中段快速填充 */
    if (x_left < x_right) {
        gui_prim_fill_rect(s, x_left, y, x_right - x_left, radius, rgb, alpha);
        gui_prim_fill_rect(s, x_left, y_bot, x_right - x_left, radius, rgb, alpha);
    }

    /* 3. 四个圆角区域逐像素 AA 混合 */
    const gui_clip_t corners[4] = {
        { x, y, x_left, y_top },
        { x_right, y, x + w, y_top },
        { x, y_bot, x_left, y + h },
        { x_right, y_bot, x + w, y + h },
    };
    const int32_t cx[4] = { x_left, x_right, x_left, x_right };
    const int32_t cy[4] = { y_top, y_top, y_bot, y_bot };

    for (int c = 0; c < 4; c++) {
        gui_clip_t cv;
        if (!gui_clip_intersect(corners[c], vis, &cv)) {
            continue;
        }
        for (int32_t py = cv.y1; py < cv.y2; py++) {
            for (int32_t px = cv.x1; px < cv.x2; px++) {
                uint8_t cov = corner_coverage(px, py, cx[c], cy[c], radius);
                if (cov == 0u) {
                    continue;
                }
                uint8_t eff = (alpha == 255u) ? cov : (uint8_t)(((uint32_t)cov * alpha + 127u) / 255u);
                if (eff > 0u) {
                    blend_pixel(s, px, py, rgb, eff);
                }
            }
        }
    }
}

void gui_prim_stroke_rounded_rect(const gui_raster_target_t *s, int32_t x, int32_t y, int32_t w,
                                  int32_t h, int32_t radius, int32_t border_w, uint32_t rgb,
                                  uint8_t alpha)
{
    if (!s || !s->pixels || w <= 0 || h <= 0 || border_w <= 0 || alpha == 0u) {
        return;
    }
    if (border_w * 2 >= w || border_w * 2 >= h) {
        gui_prim_fill_rounded_rect(s, x, y, w, h, radius, rgb, alpha);
        return;
    }
    if (radius <= 0) {
        /* 直角矩形四边快速填充 */
        gui_prim_fill_rect(s, x, y, w, border_w, rgb, alpha);
        gui_prim_fill_rect(s, x, y + h - border_w, w, border_w, rgb, alpha);
        gui_prim_fill_rect(s, x, y + border_w, border_w, h - 2 * border_w, rgb, alpha);
        gui_prim_fill_rect(s, x + w - border_w, y + border_w, border_w, h - 2 * border_w,
                           rgb, alpha);
        return;
    }

    int32_t max_r = (w < h ? w : h) / 2;
    if (radius > max_r) {
        radius = max_r;
    }
    int32_t inner_x = x + border_w;
    int32_t inner_y = y + border_w;
    int32_t inner_w = w - 2 * border_w;
    int32_t inner_h = h - 2 * border_w;
    int32_t inner_r = radius > border_w ? (radius - border_w) : 0;

    gui_clip_t box = { x, y, x + w, y + h };
    gui_clip_t vis;
    if (!gui_clip_intersect(box, s->clip, &vis)) {
        return;
    }

    int32_t band = radius > border_w ? radius : border_w;

    /* 4 条直边快速填充 */
    if (w > 2 * band) {
        gui_prim_fill_rect(s, x + band, y, w - 2 * band, border_w, rgb, alpha);
        gui_prim_fill_rect(s, x + band, y + h - border_w, w - 2 * band, border_w, rgb, alpha);
    }
    if (h > 2 * band) {
        gui_prim_fill_rect(s, x, y + band, border_w, h - 2 * band, rgb, alpha);
        gui_prim_fill_rect(s, x + w - border_w, y + band, border_w, h - 2 * band, rgb, alpha);
    }

    /* 4 个圆角区域按内外覆盖度差值绘制环 */
    const gui_clip_t corners[4] = {
        { x, y, x + band, y + band },
        { x + w - band, y, x + w, y + band },
        { x, y + h - band, x + band, y + h },
        { x + w - band, y + h - band, x + w, y + h },
    };

    for (int c = 0; c < 4; c++) {
        gui_clip_t cv;
        if (!gui_clip_intersect(corners[c], vis, &cv)) {
            continue;
        }
        for (int32_t py = cv.y1; py < cv.y2; py++) {
            for (int32_t px = cv.x1; px < cv.x2; px++) {
                uint8_t outer = rrect_pixel_cov(px, py, x, y, w, h, radius);
                if (outer == 0u) {
                    continue;
                }
                uint8_t inner = rrect_pixel_cov(px, py, inner_x, inner_y, inner_w, inner_h,
                                                inner_r);
                if (outer <= inner) {
                    continue;
                }
                uint8_t cov = (uint8_t)(outer - inner);
                uint8_t eff = (alpha == 255u) ? cov : (uint8_t)(((uint32_t)cov * alpha + 127u) / 255u);
                if (eff > 0u) {
                    blend_pixel(s, px, py, rgb, eff);
                }
            }
        }
    }
}

void gui_prim_draw_shadow(const gui_raster_target_t *s, int32_t x, int32_t y, int32_t w, int32_t h,
                          int32_t radius, int32_t shadow_w, int32_t offset_y, uint32_t rgb,
                          uint8_t max_opa)
{
    if (!s || !s->pixels || w <= 0 || h <= 0 || shadow_w <= 0 || max_opa == 0u) {
        return;
    }
    int32_t layers = shadow_w > 4 ? 4 : shadow_w;
    for (int32_t i = layers; i >= 1; i--) {
        int32_t spread = (shadow_w * i) / layers;
        uint8_t opa = (uint8_t)((uint32_t)max_opa / (uint32_t)(layers + 1));
        if (opa == 0u) {
            opa = 1u;
        }
        gui_prim_fill_rounded_rect(s, x - spread, y + offset_y - spread / 2,
                                   w + 2 * spread, h + spread,
                                   radius + spread / 2, rgb, opa);
    }
}

void gui_prim_blit_a8(const gui_raster_target_t *s, int32_t x, int32_t y, int32_t w, int32_t h,
                      const uint8_t *alpha_map, int32_t map_stride, uint32_t rgb, uint8_t opa)
{
    if (!s || !s->pixels || !alpha_map || w <= 0 || h <= 0 || opa == 0u) {
        return;
    }
    gui_clip_t box = { x, y, x + w, y + h };
    gui_clip_t vis;
    if (!gui_clip_intersect(box, s->clip, &vis)) {
        return;
    }

    uint32_t color = rgb & 0x00FFFFFFu;
    for (int32_t py = vis.y1; py < vis.y2; py++) {
        const uint8_t *src_row = alpha_map + (size_t)(py - y) * (size_t)map_stride + (size_t)(vis.x1 - x);
        uint32_t *dst_row = &s->pixels[(size_t)(py - s->origin_y) * (size_t)s->stride_px
                                       + (size_t)(vis.x1 - s->origin_x)];
        int32_t len = vis.x2 - vis.x1;
        for (int32_t i = 0; i < len; i++) {
            uint8_t a = src_row[i];
            if (a == 0u) {
                continue;
            }
            if (opa != 255u) {
                a = (uint8_t)(((uint32_t)a * opa + 127u) / 255u);
                if (a == 0u) {
                    continue;
                }
            }
            dst_row[i] = (a == 255u) ? color : gui_color_blend_rgb(dst_row[i], color, a);
        }
    }
}

void gui_prim_blit_argb8888(const gui_raster_target_t *s, int32_t x, int32_t y, int32_t w, int32_t h,
                            const uint32_t *src_argb, int32_t src_stride)
{
    if (!s || !s->pixels || !src_argb || w <= 0 || h <= 0) {
        return;
    }
    gui_clip_t box = { x, y, x + w, y + h };
    gui_clip_t vis;
    if (!gui_clip_intersect(box, s->clip, &vis)) {
        return;
    }

    for (int32_t py = vis.y1; py < vis.y2; py++) {
        const uint32_t *src_row = src_argb + (size_t)(py - y) * (size_t)src_stride + (size_t)(vis.x1 - x);
        uint32_t *dst_row = &s->pixels[(size_t)(py - s->origin_y) * (size_t)s->stride_px
                                       + (size_t)(vis.x1 - s->origin_x)];
        int32_t len = vis.x2 - vis.x1;
        for (int32_t i = 0; i < len; i++) {
            uint32_t px = src_row[i];
            uint8_t a = (uint8_t)(px >> 24);
            if (a == 0u) {
                continue;
            }
            uint32_t rgb = px & 0x00FFFFFFu;
            dst_row[i] = (a == 255u) ? rgb : gui_color_blend_rgb(dst_row[i], rgb, a);
        }
    }
}

void gui_prim_blit_a8_scaled(const gui_raster_target_t *s, int32_t dst_x, int32_t dst_y,
                             int32_t dst_w, int32_t dst_h,
                             const uint8_t *alpha_map, int32_t src_w, int32_t src_h,
                             int32_t map_stride, uint32_t rgb, uint8_t opa)
{
    if (!s || !s->pixels || !alpha_map || dst_w <= 0 || dst_h <= 0 ||
        src_w <= 0 || src_h <= 0 || opa == 0u) {
        return;
    }
    if (dst_w == src_w && dst_h == src_h) {
        gui_prim_blit_a8(s, dst_x, dst_y, dst_w, dst_h, alpha_map, map_stride, rgb, opa);
        return;
    }
    gui_clip_t box = { dst_x, dst_y, dst_x + dst_w, dst_y + dst_h };
    gui_clip_t vis;
    if (!gui_clip_intersect(box, s->clip, &vis)) {
        return;
    }
    uint32_t color = rgb & 0x00FFFFFFu;
    for (int32_t py = vis.y1; py < vis.y2; py++) {
        int32_t sy = (int32_t)(((int64_t)(py - dst_y) * (int64_t)src_h) / (int64_t)dst_h);
        if (sy >= src_h) sy = src_h - 1;
        const uint8_t *src_row = alpha_map + (size_t)sy * (size_t)map_stride;
        uint32_t *dst_row = &s->pixels[(size_t)(py - s->origin_y) * (size_t)s->stride_px
                                       + (size_t)(vis.x1 - s->origin_x)];
        int32_t len = vis.x2 - vis.x1;
        for (int32_t i = 0; i < len; i++) {
            int32_t sx = (int32_t)(((int64_t)(vis.x1 + i - dst_x) * (int64_t)src_w) / (int64_t)dst_w);
            if (sx >= src_w) sx = src_w - 1;
            uint8_t a = src_row[sx];
            if (a == 0u) continue;
            if (opa != 255u) {
                a = (uint8_t)(((uint32_t)a * opa + 127u) / 255u);
                if (a == 0u) continue;
            }
            dst_row[i] = (a == 255u) ? color : gui_color_blend_rgb(dst_row[i], color, a);
        }
    }
}
