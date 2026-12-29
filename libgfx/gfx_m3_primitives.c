/*
 * libgfx/gfx_m3_primitives.c — AA Rounded Rectangles & Per-Scanline Rounded Clip
 *
 * Pure C11 integer-only software rasterizer:
 *  - Quarter-corner LUT for standard radii {4, 6, 8, 12, 16, 20, 24, 26, 32}
 *    (3,192 bytes total, < 4 KiB).
 *  - Pure-integer 4x4 subpixel coverage fallback for arbitrary radii (<= 1/255
 *    difference against the LUT).
 *  - Zero-scratch-buffer per-scanline rounded clip modulation.
 */

#include "gfx_m3.h"
#include "gfx_simd.h"

#include <stddef.h>
#include <stdint.h>

/* ── Pure-integer 4x4 subpixel corner coverage ────────────────────
 *
 * For a quarter-circle of radius r in a corner box [0, r) x [0, r):
 *   (0, 0) is the outermost corner pixel; the circle center is at (r, r).
 *   We evaluate 4x4 subpixel sample centers at:
 *     sx = dx + (i + 0.5) / 4 = (8*dx + 2*i + 1) / 8,  i in {0,1,2,3}
 *     sy = dy + (j + 0.5) / 4 = (8*dy + 2*j + 1) / 8,  j in {0,1,2,3}
 *   Distance squared from center (8*r, 8*r) in 1/8-pixel units:
 *     ux = 8*r - (8*dx + 2*i + 1)
 *     uy = 8*r - (8*dy + 2*j + 1)
 *     inside iff ux*ux + uy*uy <= (8*r)*(8*r)
 */
uint8_t gfx_m3_corner_alpha_fallback(int32_t r, int32_t dx, int32_t dy)
{
    if (r <= 0) {
        return 255u;
    }
    if (dx < 0 || dy < 0) {
        return 0u;
    }
    if (dx >= r || dy >= r) {
        return 255u;
    }
    /* Clamp radius to avoid int64 overflow even for huge pill inputs. */
    if (r > 16384) {
        r = 16384;
    }

    int64_t r8 = (int64_t)r * 8;
    int64_t r8_sq = r8 * r8;
    int64_t base_x = r8 - (int64_t)dx * 8;
    int64_t base_y = r8 - (int64_t)dy * 8;

    /* Fast reject/accept using bounding corners of the pixel cell. */
    int64_t min_ux = base_x - 8;
    int64_t min_uy = base_y - 8;
    if (min_ux > 0 && min_uy > 0 && (min_ux * min_ux + min_uy * min_uy) > r8_sq) {
        return 0u;
    }
    if ((base_x * base_x + base_y * base_y) <= r8_sq) {
        return 255u;
    }

    uint32_t hits = 0u;
    for (int j = 0; j < 4; j++) {
        int64_t uy = base_y - (int64_t)(2 * j + 1);
        int64_t uy2 = uy * uy;
        for (int i = 0; i < 4; i++) {
            int64_t ux = base_x - (int64_t)(2 * i + 1);
            if (ux * ux + uy2 <= r8_sq) {
                hits++;
            }
        }
    }
    return (uint8_t)((hits * 255u + 8u) / 16u);
}

/* ── Quarter-corner coverage LUT (< 4 KiB) ────────────────────────
 * Standard radii: 4, 6, 8, 12, 16, 20, 24, 26, 32
 * Total bytes: 16+36+64+144+256+400+576+676+1024 = 3,192 bytes.
 */
#define GFX_LUT_RADII_COUNT 9
#define GFX_LUT_TOTAL_BYTES (16 + 36 + 64 + 144 + 256 + 400 + 576 + 676 + 1024)

static const int32_t g_lut_radii[GFX_LUT_RADII_COUNT] = {
    4, 6, 8, 12, 16, 20, 24, 26, 32
};

static const uint16_t g_lut_offsets[GFX_LUT_RADII_COUNT] = {
    0,    /* r=4  (16)   */
    16,   /* r=6  (36)   */
    52,   /* r=8  (64)   */
    116,  /* r=12 (144)  */
    260,  /* r=16 (256)  */
    516,  /* r=20 (400)  */
    916,  /* r=24 (576)  */
    1492, /* r=26 (676)  */
    2168  /* r=32 (1024) */
};

static uint8_t g_corner_lut[GFX_LUT_TOTAL_BYTES];
static int g_corner_lut_ready = 0;

static void ensure_corner_lut(void)
{
    if (g_corner_lut_ready) {
        return;
    }
    for (int k = 0; k < GFX_LUT_RADII_COUNT; k++) {
        int32_t r = g_lut_radii[k];
        uint8_t *dst = &g_corner_lut[g_lut_offsets[k]];
        for (int32_t dy = 0; dy < r; dy++) {
            for (int32_t dx = 0; dx < r; dx++) {
                dst[dy * r + dx] = gfx_m3_corner_alpha_fallback(r, dx, dy);
            }
        }
    }
    g_corner_lut_ready = 1;
}

static int find_lut_index(int32_t r)
{
    switch (r) {
    case 4:  return 0;
    case 6:  return 1;
    case 8:  return 2;
    case 12: return 3;
    case 16: return 4;
    case 20: return 5;
    case 24: return 6;
    case 26: return 7;
    case 32: return 8;
    default: return -1;
    }
}

uint8_t gfx_m3_corner_alpha(int32_t r, int32_t dx, int32_t dy)
{
    if (r <= 0) {
        return 255u;
    }
    if (dx < 0 || dy < 0) {
        return 0u;
    }
    if (dx >= r || dy >= r) {
        return 255u;
    }
    int idx = find_lut_index(r);
    if (idx >= 0) {
        ensure_corner_lut();
        return g_corner_lut[g_lut_offsets[idx] + dy * r + dx];
    }
    return gfx_m3_corner_alpha_fallback(r, dx, dy);
}

size_t gfx_m3_corner_lut_bytes(void)
{
    return sizeof(g_corner_lut);
}

/* ── Surface & Clipping ─────────────────────────────────────────── */

static int32_t clamp_rrect_radius(int32_t w, int32_t h, int32_t r)
{
    if (r <= 0 || w <= 0 || h <= 0) {
        return 0;
    }
    int32_t max_r = (w < h ? w : h) / 2;
    return r > max_r ? max_r : r;
}

void gfx_surface_init(gfx_surface_t *s, uint32_t *pixels,
                      int32_t width, int32_t height, int32_t stride_px)
{
    if (!s) {
        return;
    }
    s->pixels = pixels;
    s->width = width > 0 ? width : 0;
    s->height = height > 0 ? height : 0;
    s->stride_px = stride_px > 0 ? stride_px : s->width;
    s->clip.x = 0;
    s->clip.y = 0;
    s->clip.w = s->width;
    s->clip.h = s->height;
    s->clip.radius_px = 0;
}

void gfx_set_clip_rect(gfx_surface_t *s, int32_t x, int32_t y,
                       int32_t w, int32_t h)
{
    if (!s) {
        return;
    }
    int32_t x0 = x < 0 ? 0 : x;
    int32_t y0 = y < 0 ? 0 : y;
    int32_t x1 = (w > 0) ? (x + w) : x0;
    int32_t y1 = (h > 0) ? (y + h) : y0;
    if (x1 > s->width) {
        x1 = s->width;
    }
    if (y1 > s->height) {
        y1 = s->height;
    }
    s->clip.x = x0;
    s->clip.y = y0;
    s->clip.w = x1 > x0 ? (x1 - x0) : 0;
    s->clip.h = y1 > y0 ? (y1 - y0) : 0;
    s->clip.radius_px = 0;
}

void gfx_set_rounded_clip(gfx_surface_t *s, int32_t x, int32_t y,
                          int32_t w, int32_t h, int32_t radius_px)
{
    if (!s) {
        return;
    }
    if (w <= 0 || h <= 0) {
        s->clip.x = 0;
        s->clip.y = 0;
        s->clip.w = 0;
        s->clip.h = 0;
        s->clip.radius_px = 0;
        return;
    }
    s->clip.x = x;
    s->clip.y = y;
    s->clip.w = w;
    s->clip.h = h;
    s->clip.radius_px = clamp_rrect_radius(w, h, radius_px);
}

void gfx_clear_clip(gfx_surface_t *s)
{
    if (!s) {
        return;
    }
    s->clip.x = 0;
    s->clip.y = 0;
    s->clip.w = s->width;
    s->clip.h = s->height;
    s->clip.radius_px = 0;
}

static uint8_t rrect_alpha_at(int32_t rx, int32_t ry, int32_t rw, int32_t rh,
                              int32_t r, int32_t px, int32_t py)
{
    if (px < rx || py < ry || px >= rx + rw || py >= ry + rh) {
        return 0u;
    }
    if (r <= 0) {
        return 255u;
    }
    int32_t lx = px - rx;
    int32_t ly = py - ry;
    int32_t dx = -1;
    int32_t dy = -1;

    if (lx < r) {
        dx = lx;
    } else if (lx >= rw - r) {
        dx = (rw - 1) - lx;
    }
    if (dx < 0) {
        return 255u;
    }

    if (ly < r) {
        dy = ly;
    } else if (ly >= rh - r) {
        dy = (rh - 1) - ly;
    }
    if (dy < 0) {
        return 255u;
    }

    return gfx_m3_corner_alpha(r, dx, dy);
}

uint8_t gfx_clip_alpha_at(const gfx_clip_t *clip, int32_t px, int32_t py)
{
    if (!clip || clip->w <= 0 || clip->h <= 0) {
        return 0u;
    }
    return rrect_alpha_at(clip->x, clip->y, clip->w, clip->h,
                          clip->radius_px, px, py);
}

/* ── Internal pixel blend helper ────────────────────────────────── */

static inline void blend_at(gfx_surface_t *s, int32_t x, int32_t y,
                            uint32_t rgb, uint8_t alpha)
{
    if (alpha == 0u) {
        return;
    }
    if (s->clip.radius_px > 0) {
        uint8_t ca = gfx_clip_alpha_at(&s->clip, x, y);
        if (ca == 0u) {
            return;
        }
        if (ca < 255u) {
            alpha = (uint8_t)(((uint32_t)alpha * (uint32_t)ca + 127u) / 255u);
            if (alpha == 0u) {
                return;
            }
        }
    }
    uint32_t *dst = &s->pixels[(size_t)y * (size_t)s->stride_px + (size_t)x];
    *dst = gfx_blend_straight_alpha(*dst, rgb, alpha);
}

static int compute_visible_bounds(const gfx_surface_t *s,
                                  int32_t x, int32_t y, int32_t w, int32_t h,
                                  int32_t *out_x0, int32_t *out_y0,
                                  int32_t *out_x1, int32_t *out_y1)
{
    if (!s || !s->pixels || w <= 0 || h <= 0 || s->clip.w <= 0 || s->clip.h <= 0) {
        return 0;
    }
    int32_t x0 = x;
    int32_t y0 = y;
    int32_t x1 = x + w;
    int32_t y1 = y + h;

    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > s->width) x1 = s->width;
    if (y1 > s->height) y1 = s->height;

    if (x0 < s->clip.x) x0 = s->clip.x;
    if (y0 < s->clip.y) y0 = s->clip.y;
    if (x1 > s->clip.x + s->clip.w) x1 = s->clip.x + s->clip.w;
    if (y1 > s->clip.y + s->clip.h) y1 = s->clip.y + s->clip.h;

    if (x0 >= x1 || y0 >= y1) {
        return 0;
    }
    *out_x0 = x0;
    *out_y0 = y0;
    *out_x1 = x1;
    *out_y1 = y1;
    return 1;
}

/* ── Primitives ─────────────────────────────────────────────────── */

void gfx_m3_fill_rect(gfx_surface_t *s, int32_t x, int32_t y,
                      int32_t w, int32_t h, uint32_t argb)
{
    uint8_t alpha = (uint8_t)((argb >> 24) & 0xFFu);
    if (alpha == 0u) {
        return;
    }
    int32_t x0, y0, x1, y1;
    if (!compute_visible_bounds(s, x, y, w, h, &x0, &y0, &x1, &y1)) {
        return;
    }
    uint32_t rgb = argb & 0x00FFFFFFu;

    if (s->clip.radius_px <= 0) {
        size_t span = (size_t)(x1 - x0);
        if (alpha == 255u) {
            uint32_t solid = 0xFF000000u | rgb;
            for (int32_t py = y0; py < y1; py++) {
                uint32_t *row = &s->pixels[(size_t)py * (size_t)s->stride_px];
                gfx_simd_fill_u32(row + x0, span, solid);
            }
        } else {
            for (int32_t py = y0; py < y1; py++) {
                uint32_t *row = &s->pixels[(size_t)py * (size_t)s->stride_px];
                gfx_simd_blend_const(row + x0, span, rgb, alpha, 0xFF000000u);
            }
        }
        return;
    }

    for (int32_t py = y0; py < y1; py++) {
        for (int32_t px = x0; px < x1; px++) {
            blend_at(s, px, py, rgb, alpha);
        }
    }
}

void gfx_m3_fill_rrect(gfx_surface_t *s, int32_t x, int32_t y,
                       int32_t w, int32_t h, int32_t radius_px, uint32_t argb)
{
    uint8_t src_alpha = (uint8_t)((argb >> 24) & 0xFFu);
    if (src_alpha == 0u) {
        return;
    }
    int32_t r = clamp_rrect_radius(w, h, radius_px);
    if (r <= 0) {
        gfx_m3_fill_rect(s, x, y, w, h, argb);
        return;
    }

    int32_t x0, y0, x1, y1;
    if (!compute_visible_bounds(s, x, y, w, h, &x0, &y0, &x1, &y1)) {
        return;
    }
    uint32_t rgb = argb & 0x00FFFFFFu;
    uint32_t solid = 0xFF000000u | rgb;
    int32_t left_end = x + r;
    int32_t right_start = x + w - r;
    int32_t top_end = y + r;
    int32_t bot_start = y + h - r;

    for (int32_t py = y0; py < y1; py++) {
        int in_y_corner = (py < top_end || py >= bot_start);
        if (!in_y_corner) {
            if (s->clip.radius_px <= 0) {
                uint32_t *row = &s->pixels[(size_t)py * (size_t)s->stride_px];
                size_t span = (size_t)(x1 - x0);
                if (src_alpha == 255u) {
                    gfx_simd_fill_u32(row + x0, span, solid);
                } else {
                    gfx_simd_blend_const(row + x0, span, rgb, src_alpha, 0xFF000000u);
                }
            } else {
                for (int32_t px = x0; px < x1; px++) {
                    blend_at(s, px, py, rgb, src_alpha);
                }
            }
            continue;
        }

        int32_t dy = (py < top_end) ? (py - y) : ((y + h - 1) - py);

        /* Left corner band */
        int32_t lx1 = x1 < left_end ? x1 : left_end;
        for (int32_t px = x0; px < lx1; px++) {
            uint8_t cov = gfx_m3_corner_alpha(r, px - x, dy);
            uint8_t a = (uint8_t)(((uint32_t)src_alpha * (uint32_t)cov + 127u) / 255u);
            blend_at(s, px, py, rgb, a);
        }

        /* Middle solid span */
        int32_t mx0 = x0 > left_end ? x0 : left_end;
        int32_t mx1 = x1 < right_start ? x1 : right_start;
        if (mx0 < mx1) {
            if (s->clip.radius_px <= 0) {
                uint32_t *row = &s->pixels[(size_t)py * (size_t)s->stride_px];
                size_t span = (size_t)(mx1 - mx0);
                if (src_alpha == 255u) {
                    gfx_simd_fill_u32(row + mx0, span, solid);
                } else {
                    gfx_simd_blend_const(row + mx0, span, rgb, src_alpha, 0xFF000000u);
                }
            } else {
                for (int32_t px = mx0; px < mx1; px++) {
                    blend_at(s, px, py, rgb, src_alpha);
                }
            }
        }

        /* Right corner band */
        int32_t rx0 = x0 > right_start ? x0 : right_start;
        for (int32_t px = rx0; px < x1; px++) {
            uint8_t cov = gfx_m3_corner_alpha(r, (x + w - 1) - px, dy);
            uint8_t a = (uint8_t)(((uint32_t)src_alpha * (uint32_t)cov + 127u) / 255u);
            blend_at(s, px, py, rgb, a);
        }
    }
}

void gfx_m3_stroke_rrect(gfx_surface_t *s, int32_t x, int32_t y,
                         int32_t w, int32_t h, int32_t radius_px,
                         int32_t stroke_px, uint32_t argb)
{
    uint8_t src_alpha = (uint8_t)((argb >> 24) & 0xFFu);
    if (src_alpha == 0u || stroke_px <= 0) {
        return;
    }
    if (2 * stroke_px >= w || 2 * stroke_px >= h) {
        gfx_m3_fill_rrect(s, x, y, w, h, radius_px, argb);
        return;
    }

    int32_t outer_r = clamp_rrect_radius(w, h, radius_px);
    int32_t ix = x + stroke_px;
    int32_t iy = y + stroke_px;
    int32_t iw = w - 2 * stroke_px;
    int32_t ih = h - 2 * stroke_px;
    int32_t inner_r = clamp_rrect_radius(iw, ih, outer_r > stroke_px ? (outer_r - stroke_px) : 0);

    int32_t x0, y0, x1, y1;
    if (!compute_visible_bounds(s, x, y, w, h, &x0, &y0, &x1, &y1)) {
        return;
    }
    uint32_t rgb = argb & 0x00FFFFFFu;

    /* Interior skip box where outer=255 and inner=255 */
    int32_t skip_x0 = ix + inner_r;
    int32_t skip_x1 = ix + iw - inner_r;
    int32_t skip_y0 = iy + inner_r;
    int32_t skip_y1 = iy + ih - inner_r;

    for (int32_t py = y0; py < y1; py++) {
        int can_skip_row = (py >= skip_y0 && py < skip_y1 && skip_x0 < skip_x1);
        for (int32_t px = x0; px < x1; px++) {
            if (can_skip_row && px == skip_x0) {
                px = skip_x1 - 1;
                continue;
            }
            uint8_t out_a = rrect_alpha_at(x, y, w, h, outer_r, px, py);
            if (out_a == 0u) {
                continue;
            }
            uint8_t in_a = rrect_alpha_at(ix, iy, iw, ih, inner_r, px, py);
            if (out_a <= in_a) {
                continue;
            }
            uint8_t ring_a = (uint8_t)(out_a - in_a);
            uint8_t a = (uint8_t)(((uint32_t)src_alpha * (uint32_t)ring_a + 127u) / 255u);
            blend_at(s, px, py, rgb, a);
        }
    }
}

void gfx_m3_fill_circle(gfx_surface_t *s, int32_t cx, int32_t cy,
                        int32_t radius_px, uint32_t argb)
{
    if (radius_px <= 0) {
        return;
    }
    gfx_m3_fill_rrect(s, cx - radius_px, cy - radius_px,
                      radius_px * 2, radius_px * 2, radius_px, argb);
}

void gfx_m3_draw_state_layer(gfx_surface_t *s, int32_t x, int32_t y,
                             int32_t w, int32_t h, int32_t radius_px,
                             uint32_t content_rgb, uint8_t state_alpha)
{
    if (state_alpha == 0u) {
        return;
    }
    uint32_t argb = ((uint32_t)state_alpha << 24) | (content_rgb & 0x00FFFFFFu);
    gfx_m3_fill_rrect(s, x, y, w, h, radius_px, argb);
}
