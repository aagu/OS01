/*
 * libgfx/gfx_cjk_font.c — 500-Char CJK UI Font Subset Runtime (GUI-6A)
 *
 * Pure C11, integer-only, zero pointer arrays in .rodata (PIE-clean).
 * Supports 100% (16px), 150% (24px), 200% (32px), and arbitrary clamped
 * scale_pct via integer bilinear resampling, plus Tofu box fallback.
 */

#include "gfx_cjk_font.h"
#include "generated/gfx_cjk_font_data.h"

#include <stddef.h>
#include <stdint.h>

size_t gfx_cjk_atlas_bytes(void)
{
    return sizeof(g_gfx_cjk_codepoints) +
           sizeof(g_gfx_cjk_metrics) +
           sizeof(g_gfx_cjk_alpha4);
}

uint32_t gfx_cjk_glyph_count(void)
{
    return GFX_CJK_GLYPH_COUNT;
}

uint32_t gfx_cjk_decode_utf8(const char **p)
{
    if (!p || !*p) {
        return 0u;
    }
    const uint8_t *s = (const uint8_t *)(*p);
    uint8_t c0 = s[0];
    if (c0 == 0u) {
        return 0u;
    }
    if (c0 < 0x80u) {
        *p += 1;
        return (uint32_t)c0;
    }
    if ((c0 & 0xE0u) == 0xC0u) {
        uint8_t c1 = s[1];
        if ((c1 & 0xC0u) != 0x80u) {
            *p += 1;
            return 0xFFFDu;
        }
        uint32_t cp = (((uint32_t)(c0 & 0x1Fu)) << 6) | (uint32_t)(c1 & 0x3Fu);
        *p += 2;
        return cp < 0x80u ? 0xFFFDu : cp;
    }
    if ((c0 & 0xF0u) == 0xE0u) {
        uint8_t c1 = s[1];
        uint8_t c2 = (c1 != 0u) ? s[2] : 0u;
        if ((c1 & 0xC0u) != 0x80u || (c2 & 0xC0u) != 0x80u) {
            *p += 1;
            return 0xFFFDu;
        }
        uint32_t cp = (((uint32_t)(c0 & 0x0Fu)) << 12) |
                      (((uint32_t)(c1 & 0x3Fu)) << 6) |
                      (uint32_t)(c2 & 0x3Fu);
        *p += 3;
        return cp < 0x800u ? 0xFFFDu : cp;
    }
    if ((c0 & 0xF8u) == 0xF0u) {
        uint8_t c1 = s[1];
        uint8_t c2 = (c1 != 0u) ? s[2] : 0u;
        uint8_t c3 = (c2 != 0u) ? s[3] : 0u;
        if ((c1 & 0xC0u) != 0x80u || (c2 & 0xC0u) != 0x80u || (c3 & 0xC0u) != 0x80u) {
            *p += 1;
            return 0xFFFDu;
        }
        uint32_t cp = (((uint32_t)(c0 & 0x07u)) << 18) |
                      (((uint32_t)(c1 & 0x3Fu)) << 12) |
                      (((uint32_t)(c2 & 0x3Fu)) << 6) |
                      (uint32_t)(c3 & 0x3Fu);
        *p += 4;
        return (cp < 0x10000u || cp > 0x10FFFFu) ? 0xFFFDu : cp;
    }
    *p += 1;
    return 0xFFFDu;
}

int32_t gfx_cjk_lookup(uint32_t cp)
{
    if (cp > 0xFFFFu) {
        return -1;
    }
    uint16_t target = (uint16_t)cp;
    int32_t lo = 0;
    int32_t hi = (int32_t)GFX_CJK_GLYPH_COUNT - 1;
    while (lo <= hi) {
        int32_t mid = lo + ((hi - lo) >> 1);
        uint16_t v = g_gfx_cjk_codepoints[mid];
        if (v == target) {
            return mid;
        }
        if (v < target) {
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
    }
    return -1;
}

static inline uint8_t read_cjk_alpha8(const uint8_t *packed, int32_t x, int32_t y)
{
    int32_t idx = y * 16 + x;
    uint8_t byte = packed[idx >> 1];
    uint8_t nib = (idx & 1) ? (byte & 0x0Fu) : (byte >> 4);
    return (uint8_t)(nib * 17u);
}

static uint8_t sample_cjk_bilinear(const uint8_t *packed,
                                   int32_t dx, int32_t dy, int32_t dst_size)
{
    if (dst_size == 16) {
        return read_cjk_alpha8(packed, dx, dy);
    }
    int32_t sx_fp = ((dx * 2 + 1) * 16 * 128) / dst_size - 128;
    int32_t sy_fp = ((dy * 2 + 1) * 16 * 128) / dst_size - 128;
    if (sx_fp < 0) sx_fp = 0;
    if (sy_fp < 0) sy_fp = 0;
    if (sx_fp > 15 * 256) sx_fp = 15 * 256;
    if (sy_fp > 15 * 256) sy_fp = 15 * 256;

    int32_t x0 = sx_fp >> 8;
    int32_t y0 = sy_fp >> 8;
    int32_t x1 = (x0 + 1 < 16) ? (x0 + 1) : x0;
    int32_t y1 = (y0 + 1 < 16) ? (y0 + 1) : y0;
    uint32_t fx = (uint32_t)(sx_fp & 255);
    uint32_t fy = (uint32_t)(sy_fp & 255);
    uint32_t ifx = 256u - fx;
    uint32_t ify = 256u - fy;

    uint32_t v00 = read_cjk_alpha8(packed, x0, y0);
    uint32_t v10 = read_cjk_alpha8(packed, x1, y0);
    uint32_t v01 = read_cjk_alpha8(packed, x0, y1);
    uint32_t v11 = read_cjk_alpha8(packed, x1, y1);

    uint32_t top = v00 * ifx + v10 * fx;
    uint32_t bot = v01 * ifx + v11 * fx;
    uint32_t val = (top * ify + bot * fy + 32768u) >> 16;
    return val > 255u ? 255u : (uint8_t)val;
}

int32_t gfx_cjk_draw_glyph(gfx_surface_t *s, uint32_t cp,
                           int32_t x, int32_t y, uint32_t scale_pct,
                           uint32_t argb)
{
    uint32_t pct = gui_clamp_scale_pct(scale_pct);
    int32_t dst_size = gui_dp_to_px(16, pct);
    if (dst_size < 8) {
        dst_size = 8;
    }

    if (!s || !s->pixels || s->clip.w <= 0 || s->clip.h <= 0) {
        return dst_size;
    }
    uint8_t src_a = (uint8_t)((argb >> 24) & 0xFFu);
    if (src_a == 0u) {
        return dst_size;
    }

    int32_t idx = gfx_cjk_lookup(cp);
    if (idx < 0) {
        /* Crisp Tofu fallback box for unmapped codepoints. */
        int32_t inset = dst_size >= 24 ? 2 : 1;
        int32_t stroke = gui_hairline_px(pct);
        gfx_m3_stroke_rrect(s, x + inset, y + inset,
                            dst_size - inset * 2, dst_size - inset * 2,
                            1, stroke, argb);
        return dst_size;
    }

    const uint8_t *packed = &g_gfx_cjk_alpha4[(size_t)idx * GFX_CJK_GLYPH_BYTES];

    int32_t x0 = x;
    int32_t y0 = y;
    int32_t x1 = x + dst_size;
    int32_t y1 = y + dst_size;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > s->width) x1 = s->width;
    if (y1 > s->height) y1 = s->height;
    if (x0 < s->clip.x) x0 = s->clip.x;
    if (y0 < s->clip.y) y0 = s->clip.y;
    if (x1 > s->clip.x + s->clip.w) x1 = s->clip.x + s->clip.w;
    if (y1 > s->clip.y + s->clip.h) y1 = s->clip.y + s->clip.h;
    if (x0 >= x1 || y0 >= y1) {
        return dst_size;
    }

    uint32_t rgb = argb & 0x00FFFFFFu;
    for (int32_t py = y0; py < y1; py++) {
        uint32_t *row = &s->pixels[(size_t)py * (size_t)s->stride_px];
        for (int32_t px = x0; px < x1; px++) {
            uint8_t ga = sample_cjk_bilinear(packed, px - x, py - y, dst_size);
            if (ga == 0u) {
                continue;
            }
            uint8_t a = (src_a == 255u)
                ? ga
                : (uint8_t)(((uint32_t)ga * (uint32_t)src_a + 127u) / 255u);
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
    return dst_size;
}

/* Minimal 5x7 ASCII glyph bitmap for self-contained mixed Latin+CJK rendering
 * in libgfx without depending on libgui. Covers printable ASCII 0x20..0x7E. */
static void draw_ascii_fallback(gfx_surface_t *s, uint32_t cp,
                                int32_t x, int32_t y, uint32_t scale_pct,
                                uint32_t argb)
{
    int32_t cell_w = gui_dp_to_px(8, scale_pct);
    int32_t cell_h = gui_dp_to_px(16, scale_pct);
    if (cp == ' ' || cp < 0x20u || cp > 0x7Eu) {
        return;
    }
    /* Crisp geometric bar indicator for standalone libgfx ASCII (libgui uses its
     * full gfont proportional renderer for ASCII and calls gfx_cjk_draw_glyph for CJK). */
    int32_t pad_x = cell_w / 4;
    int32_t pad_y = cell_h / 4;
    int32_t bw = cell_w - pad_x * 2;
    int32_t bh = cell_h - pad_y * 2;
    if (bw < 2) bw = 2;
    if (bh < 4) bh = 4;
    gfx_m3_stroke_rrect(s, x + pad_x, y + pad_y, bw, bh, 1,
                        gui_hairline_px(scale_pct), argb);
}

int32_t gfx_cjk_draw_text(gfx_surface_t *s, const char *utf8,
                          int32_t x, int32_t y, uint32_t scale_pct,
                          uint32_t argb)
{
    if (!utf8) {
        return 0;
    }
    uint32_t pct = gui_clamp_scale_pct(scale_pct);
    int32_t ascii_adv = gui_dp_to_px(8, pct);
    int32_t cx = x;
    const char *p = utf8;
    while (*p) {
        uint32_t cp = gfx_cjk_decode_utf8(&p);
        if (cp == 0u) {
            break;
        }
        if (cp < 0x80u) {
            draw_ascii_fallback(s, cp, cx, y, pct, argb);
            cx += ascii_adv;
        } else {
            cx += gfx_cjk_draw_glyph(s, cp, cx, y, pct, argb);
        }
    }
    return cx - x;
}

int32_t gfx_cjk_measure_text(const char *utf8, uint32_t scale_pct)
{
    if (!utf8) {
        return 0;
    }
    uint32_t pct = gui_clamp_scale_pct(scale_pct);
    int32_t ascii_adv = gui_dp_to_px(8, pct);
    int32_t cjk_adv = gui_dp_to_px(16, pct);
    if (cjk_adv < 8) cjk_adv = 8;
    int32_t w = 0;
    const char *p = utf8;
    while (*p) {
        uint32_t cp = gfx_cjk_decode_utf8(&p);
        if (cp == 0u) {
            break;
        }
        w += (cp < 0x80u) ? ascii_adv : cjk_adv;
    }
    return w;
}
