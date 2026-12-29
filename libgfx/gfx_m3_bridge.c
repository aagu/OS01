/*
 * libgfx/gfx_m3_bridge.c — Controlled opaque-handle M3 bridge & rounded XRGB blit.
 *
 * Keeps struct gfx_handle private to libgfx while allowing user/wm and other
 * libgfx clients to render Material 3 primitives, icons, CJK text, and
 * rounded-corner-clipped client pixel buffers directly onto the offscreen buffer.
 */

#include "internal.h"
#include "gfx_m3.h"
#include "gfx_simd.h"

#include <string.h>

int gfx_handle_draw_m3(struct gfx_handle *h, gfx_m3_draw_cb_t cb, void *ctx)
{
    if (!h || !cb || !h->pixels || h->info.width == 0u || h->info.height == 0u) {
        return -1;
    }
    int32_t stride_px = (int32_t)(h->info.stride / 4u);
    if (stride_px <= 0) {
        return -1;
    }
    gfx_surface_t surface;
    gfx_surface_init(&surface, h->pixels,
                     (int32_t)h->info.width, (int32_t)h->info.height,
                     stride_px);
    gfx_set_clip_rect(&surface, h->clip_x, h->clip_y,
                      (int32_t)h->clip_w, (int32_t)h->clip_h);
    cb(&surface, ctx);
    return 0;
}

void gfx_m3_blit_xrgb(gfx_surface_t *dst, int32_t dx, int32_t dy,
                      const uint32_t *src, uint32_t src_stride_bytes,
                      uint32_t src_w, uint32_t src_h)
{
    if (!dst || !dst->pixels || !src || src_w == 0u || src_h == 0u ||
        dst->width <= 0 || dst->height <= 0 || dst->stride_px <= 0) {
        return;
    }
    uint32_t src_stride_px = src_stride_bytes / 4u;
    if (src_stride_px < src_w) {
        return;
    }

    int32_t clip_x0 = dst->clip.x;
    int32_t clip_y0 = dst->clip.y;
    int32_t clip_x1 = dst->clip.x + dst->clip.w;
    int32_t clip_y1 = dst->clip.y + dst->clip.h;
    if (clip_x0 < 0) clip_x0 = 0;
    if (clip_y0 < 0) clip_y0 = 0;
    if (clip_x1 > dst->width) clip_x1 = dst->width;
    if (clip_y1 > dst->height) clip_y1 = dst->height;

    int64_t sx1 = (int64_t)dx + (int64_t)src_w;
    int64_t sy1 = (int64_t)dy + (int64_t)src_h;
    int32_t x0 = dx > clip_x0 ? dx : clip_x0;
    int32_t y0 = dy > clip_y0 ? dy : clip_y0;
    int32_t x1 = sx1 < (int64_t)clip_x1 ? (int32_t)sx1 : clip_x1;
    int32_t y1 = sy1 < (int64_t)clip_y1 ? (int32_t)sy1 : clip_y1;
    if (x0 >= x1 || y0 >= y1) {
        return;
    }

    int32_t r = dst->clip.radius_px;
    if (r < 0) {
        r = 0;
    }
    int32_t inner_y0 = dst->clip.y + r;
    int32_t inner_y1 = dst->clip.y + dst->clip.h - r;
    int32_t inner_x0 = dst->clip.x + r;
    int32_t inner_x1 = dst->clip.x + dst->clip.w - r;

    for (int32_t y = y0; y < y1; ++y) {
        uint32_t *drow = dst->pixels + (size_t)y * (size_t)dst->stride_px;
        const uint32_t *srow = src + (size_t)(y - dy) * (size_t)src_stride_px;
        if (r == 0 || (y >= inner_y0 && y < inner_y1)) {
            gfx_simd_blit_opaque(drow + x0, srow + (x0 - dx), (size_t)(x1 - x0));
            continue;
        }
        /* Corner-band scanline: fast copy interior, AA-blend corner edges */
        int32_t left_end = inner_x0 < x1 ? inner_x0 : x1;
        for (int32_t x = x0; x < left_end; ++x) {
            uint8_t a = gfx_clip_alpha_at(&dst->clip, x, y);
            uint32_t spx = srow[x - dx];
            if (a == 255u) {
                drow[x] = spx;
            } else if (a > 0u) {
                drow[x] = gfx_blend_straight_alpha(drow[x], spx, a) & 0x00FFFFFFu;
            }
        }
        int32_t mid_x0 = x0 > inner_x0 ? x0 : inner_x0;
        int32_t mid_x1 = x1 < inner_x1 ? x1 : inner_x1;
        if (mid_x0 < mid_x1) {
            gfx_simd_blit_opaque(drow + mid_x0, srow + (mid_x0 - dx),
                                 (size_t)(mid_x1 - mid_x0));
        }
        int32_t right_start = inner_x1 > x0 ? inner_x1 : x0;
        for (int32_t x = right_start; x < x1; ++x) {
            uint8_t a = gfx_clip_alpha_at(&dst->clip, x, y);
            uint32_t spx = srow[x - dx];
            if (a == 255u) {
                drow[x] = spx;
            } else if (a > 0u) {
                drow[x] = gfx_blend_straight_alpha(drow[x], spx, a) & 0x00FFFFFFu;
            }
        }
    }
}
