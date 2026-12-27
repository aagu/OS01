/*
 * libgfx/gfx_icon.c — 22-Icon Alpha Mask Atlas Implementation (GUI-6A)
 *
 * Zero pointer arrays in .rodata (PIE-clean), pure integer straight-alpha
 * tinting and bilinear integer scaling for arbitrary HiDPI sizes.
 */

#include "gfx_icon.h"
#include "generated/gfx_icons_data.h"

#include <stddef.h>
#include <stdint.h>

const uint8_t *gfx_icon_get_mask(gfx_icon_id_t id, int32_t size_px, int32_t *out_dim)
{
    if ((int)id < 0 || (int)id >= GFX_ICON_ATLAS_COUNT) {
        if (out_dim) *out_dim = 0;
        return NULL;
    }
    if (size_px <= 18) {
        if (out_dim) *out_dim = 16;
        return &g_gfx_icon_alpha_16[(size_t)id * GFX_ICON_STRIDE_16];
    }
    if (out_dim) *out_dim = 24;
    return &g_gfx_icon_alpha_24[(size_t)id * GFX_ICON_STRIDE_24];
}

size_t gfx_icon_atlas_bytes(void)
{
    return sizeof(g_gfx_icon_alpha_16) + sizeof(g_gfx_icon_alpha_24);
}

static uint8_t sample_mask_bilinear(const uint8_t *mask, int32_t dim,
                                    int32_t dst_x, int32_t dst_y, int32_t dst_size)
{
    if (dst_size == dim) {
        return mask[(size_t)dst_y * (size_t)dim + (size_t)dst_x];
    }
    /* Map dst pixel center to src coordinate in 8.8 fixed point. */
    int32_t sx_fp = ((dst_x * 2 + 1) * dim * 128) / dst_size - 128;
    int32_t sy_fp = ((dst_y * 2 + 1) * dim * 128) / dst_size - 128;
    if (sx_fp < 0) sx_fp = 0;
    if (sy_fp < 0) sy_fp = 0;
    int32_t max_fp = (dim - 1) * 256;
    if (sx_fp > max_fp) sx_fp = max_fp;
    if (sy_fp > max_fp) sy_fp = max_fp;

    int32_t x0 = sx_fp >> 8;
    int32_t y0 = sy_fp >> 8;
    int32_t x1 = (x0 + 1 < dim) ? (x0 + 1) : x0;
    int32_t y1 = (y0 + 1 < dim) ? (y0 + 1) : y0;
    uint32_t fx = (uint32_t)(sx_fp & 255);
    uint32_t fy = (uint32_t)(sy_fp & 255);
    uint32_t ifx = 256u - fx;
    uint32_t ify = 256u - fy;

    uint32_t v00 = mask[(size_t)y0 * (size_t)dim + (size_t)x0];
    uint32_t v10 = mask[(size_t)y0 * (size_t)dim + (size_t)x1];
    uint32_t v01 = mask[(size_t)y1 * (size_t)dim + (size_t)x0];
    uint32_t v11 = mask[(size_t)y1 * (size_t)dim + (size_t)x1];

    uint32_t top = v00 * ifx + v10 * fx;
    uint32_t bot = v01 * ifx + v11 * fx;
    uint32_t val = (top * ify + bot * fy + 32768u) >> 16;
    return val > 255u ? 255u : (uint8_t)val;
}

void gfx_draw_icon(gfx_surface_t *s, gfx_icon_id_t id,
                   int32_t x, int32_t y, int32_t size_px, uint32_t tint_argb)
{
    if (!s || !s->pixels || size_px <= 0 || s->clip.w <= 0 || s->clip.h <= 0) {
        return;
    }
    uint8_t tint_a = (uint8_t)((tint_argb >> 24) & 0xFFu);
    if (tint_a == 0u) {
        return;
    }
    int32_t dim = 0;
    const uint8_t *mask = gfx_icon_get_mask(id, size_px, &dim);
    if (!mask || dim <= 0) {
        return;
    }

    int32_t x0 = x;
    int32_t y0 = y;
    int32_t x1 = x + size_px;
    int32_t y1 = y + size_px;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > s->width) x1 = s->width;
    if (y1 > s->height) y1 = s->height;
    if (x0 < s->clip.x) x0 = s->clip.x;
    if (y0 < s->clip.y) y0 = s->clip.y;
    if (x1 > s->clip.x + s->clip.w) x1 = s->clip.x + s->clip.w;
    if (y1 > s->clip.y + s->clip.h) y1 = s->clip.y + s->clip.h;
    if (x0 >= x1 || y0 >= y1) {
        return;
    }

    uint32_t rgb = tint_argb & 0x00FFFFFFu;
    for (int32_t py = y0; py < y1; py++) {
        uint32_t *row = &s->pixels[(size_t)py * (size_t)s->stride_px];
        for (int32_t px = x0; px < x1; px++) {
            uint8_t ma = sample_mask_bilinear(mask, dim, px - x, py - y, size_px);
            if (ma == 0u) {
                continue;
            }
            uint8_t a = (tint_a == 255u)
                ? ma
                : (uint8_t)(((uint32_t)ma * (uint32_t)tint_a + 127u) / 255u);
            if (s->clip.radius_px > 0) {
                uint8_t ca = gfx_clip_alpha_at(&s->clip, px, py);
                if (ca == 0u) continue;
                if (ca < 255u) {
                    a = (uint8_t)(((uint32_t)a * (uint32_t)ca + 127u) / 255u);
                }
            }
            if (a > 0u) {
                row[px] = gfx_blend_straight_alpha(row[px], rgb, a);
            }
        }
    }
}
