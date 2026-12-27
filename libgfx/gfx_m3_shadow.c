/*
 * libgfx/gfx_m3_shadow.c — Cached Level-1 / Level-2 9-Slice Shadows
 *
 * Pure C11 integer-only implementation:
 *  - Precomputes quadratic-falloff alpha ramps for Level 1 (blur=6px, dy=2px)
 *    and Level 2 (blur=14px, dy=6px).
 *  - Skips the opaque card/window interior completely (zero interior pixel
 *    writes) so drawing shadow before the card costs only the outer halo.
 *  - Respects gfx_surface_t clip (including rounded clip).
 */

#include "gfx_m3.h"

#include <stddef.h>
#include <stdint.h>

/* Integer sqrt floor(sqrt(n)) for n >= 0 (pure integer, zero float). */
static uint32_t isqrt_u64(uint64_t n)
{
    if (n == 0u) {
        return 0u;
    }
    uint64_t x = n;
    uint64_t y = (x + 1u) >> 1;
    while (y < x) {
        x = y;
        y = (x + n / x) >> 1;
    }
    return (uint32_t)x;
}

/* Precomputed 1D smooth quadratic falloff ramps (0..255) for distance d in
 * [0, spread] in 1/4-pixel fixed-point units. */
#define SHADOW_L1_SPREAD 6
#define SHADOW_L2_SPREAD 14
#define SHADOW_L1_DY     2
#define SHADOW_L2_DY     6

static uint8_t g_ramp_l1[SHADOW_L1_SPREAD * 4 + 1];
static uint8_t g_ramp_l2[SHADOW_L2_SPREAD * 4 + 1];
static int g_ramps_ready = 0;

static void build_ramp(uint8_t *dst, int32_t spread_px)
{
    int32_t max_q = spread_px * 4;
    for (int32_t q = 0; q <= max_q; q++) {
        int32_t rem = max_q - q;
        /* Quadratic ease-out: (rem / max_q)^2 * 255 */
        uint32_t num = (uint32_t)(rem * rem) * 255u;
        uint32_t den = (uint32_t)(max_q * max_q);
        dst[q] = (uint8_t)((num + den / 2u) / den);
    }
}

static void ensure_shadow_ramps(void)
{
    if (g_ramps_ready) {
        return;
    }
    build_ramp(g_ramp_l1, SHADOW_L1_SPREAD);
    build_ramp(g_ramp_l2, SHADOW_L2_SPREAD);
    g_ramps_ready = 1;
}

static inline void blend_shadow_pixel(gfx_surface_t *s, int32_t px, int32_t py,
                                      uint8_t alpha)
{
    if (alpha == 0u) {
        return;
    }
    if (s->clip.radius_px > 0) {
        uint8_t ca = gfx_clip_alpha_at(&s->clip, px, py);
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
    uint32_t *dst = &s->pixels[(size_t)py * (size_t)s->stride_px + (size_t)px];
    *dst = gfx_blend_straight_alpha(*dst, 0x00000000u, alpha);
}

void gfx_m3_draw_shadow(gfx_surface_t *s, int32_t x, int32_t y,
                        int32_t w, int32_t h, int32_t radius_px,
                        gfx_elevation_t level, int dark_mode)
{
    if (!s || !s->pixels || w <= 0 || h <= 0 || level == GFX_ELEVATION_0) {
        return;
    }
    if (s->clip.w <= 0 || s->clip.h <= 0) {
        return;
    }
    ensure_shadow_ramps();

    int32_t spread;
    int32_t dy_off;
    uint32_t peak_alpha;
    const uint8_t *ramp;

    if (level == GFX_ELEVATION_1) {
        spread = SHADOW_L1_SPREAD;
        dy_off = SHADOW_L1_DY;
        peak_alpha = dark_mode ? 61u : 26u;  /* ~24% dark, ~10% light */
        ramp = g_ramp_l1;
    } else {
        spread = SHADOW_L2_SPREAD;
        dy_off = SHADOW_L2_DY;
        peak_alpha = dark_mode ? 97u : 41u;  /* ~38% dark, ~16% light */
        ramp = g_ramp_l2;
    }

    int32_t r = radius_px;
    if (r < 0) r = 0;
    int32_t max_r = (w < h ? w : h) / 2;
    if (r > max_r) r = max_r;

    /* Shadow box is shifted down by dy_off, expanded by spread on all 4 sides. */
    int32_t sx = x;
    int32_t sy = y + dy_off;
    int32_t bx0 = sx - spread;
    int32_t by0 = sy - spread;
    int32_t bx1 = sx + w + spread;
    int32_t by1 = sy + h + spread;

    /* Clamp to surface and clip bounds. */
    if (bx0 < 0) bx0 = 0;
    if (by0 < 0) by0 = 0;
    if (bx1 > s->width) bx1 = s->width;
    if (by1 > s->height) by1 = s->height;
    if (bx0 < s->clip.x) bx0 = s->clip.x;
    if (by0 < s->clip.y) by0 = s->clip.y;
    if (bx1 > s->clip.x + s->clip.w) bx1 = s->clip.x + s->clip.w;
    if (by1 > s->clip.y + s->clip.h) by1 = s->clip.y + s->clip.h;
    if (bx0 >= bx1 || by0 >= by1) {
        return;
    }

    /* Strictly skip the opaque interior of the caster [x+r, x+w-r) x [y+r, y+h-r)
     * so shadow rendering NEVER touches interior pixels. */
    int32_t skip_x0 = x + r;
    int32_t skip_x1 = x + w - r;
    int32_t skip_y0 = y + r;
    int32_t skip_y1 = y + h - r;

    /* Inner corner centers of the shifted shadow caster (in 1/4-px units). */
    int32_t cx_left = sx + r;
    int32_t cx_right = sx + w - r;
    int32_t cy_top = sy + r;
    int32_t cy_bot = sy + h - r;
    int32_t r4 = r * 4;
    int32_t max_q = spread * 4;

    for (int32_t py = by0; py < by1; py++) {
        int skip_row = (py >= skip_y0 && py < skip_y1 && skip_x0 < skip_x1);
        int32_t py4 = py * 4 + 2;

        int32_t dy4 = 0;
        if (py4 < cy_top * 4) {
            dy4 = cy_top * 4 - py4;
        } else if (py4 > cy_bot * 4) {
            dy4 = py4 - cy_bot * 4;
        }

        for (int32_t px = bx0; px < bx1; px++) {
            if (skip_row && px == skip_x0) {
                px = skip_x1 - 1;
                continue;
            }
            /* Also skip any pixel strictly inside the unshifted card's
             * rectangular core bands [x+r, x+w-r) x [y, y+h) and
             * [x, x+w) x [y+r, y+h-r). */
            if ((px >= skip_x0 && px < skip_x1 && py >= y && py < y + h) ||
                (py >= skip_y0 && py < skip_y1 && px >= x && px < x + w)) {
                continue;
            }

            int32_t px4 = px * 4 + 2;
            int32_t dx4 = 0;
            if (px4 < cx_left * 4) {
                dx4 = cx_left * 4 - px4;
            } else if (px4 > cx_right * 4) {
                dx4 = px4 - cx_right * 4;
            }

            int32_t dist4;
            if (dx4 == 0) {
                dist4 = dy4 - r4;
            } else if (dy4 == 0) {
                dist4 = dx4 - r4;
            } else {
                uint64_t d2 = (uint64_t)(int64_t)dx4 * (uint64_t)(int64_t)dx4 +
                              (uint64_t)(int64_t)dy4 * (uint64_t)(int64_t)dy4;
                dist4 = (int32_t)isqrt_u64(d2) - r4;
            }

            if (dist4 <= 0) {
                /* Inside shifted shadow silhouette (e.g. bottom edge under card) */
                blend_shadow_pixel(s, px, py, (uint8_t)peak_alpha);
            } else if (dist4 < max_q) {
                uint32_t a = (peak_alpha * (uint32_t)ramp[dist4] + 127u) / 255u;
                blend_shadow_pixel(s, px, py, (uint8_t)a);
            }
        }
    }
}
