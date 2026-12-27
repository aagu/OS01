/*
 * libgfx/gfx_cjk_font.c — 500-Char CJK UI Font Subset Runtime (GUI-6A)
 *
 * Pure C11, integer-only, zero pointer arrays in .rodata (PIE-clean).
 * Supports 100% (16px), 150% (24px), 200% (32px), and arbitrary clamped
 * scale_pct via integer bilinear resampling, plus Tofu box fallback.
 */

#include "gfx_cjk_font.h"
#include "generated/gfx_ascii_font_data.h"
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
        if ((c1 & 0xC0u) == 0x80u) {
            uint32_t cp = (((uint32_t)(c0 & 0x1Fu)) << 6) | (uint32_t)(c1 & 0x3Fu);
            if (cp >= 0x80u) {
                *p += 2;
                return cp;
            }
        }
        *p += 1;
        return 0xFFFDu;
    }
    if ((c0 & 0xF0u) == 0xE0u) {
        uint8_t c1 = s[1];
        uint8_t c2 = (c1 != 0u) ? s[2] : 0u;
        if ((c1 & 0xC0u) == 0x80u && (c2 & 0xC0u) == 0x80u) {
            uint32_t cp = (((uint32_t)(c0 & 0x0Fu)) << 12) |
                          (((uint32_t)(c1 & 0x3Fu)) << 6) |
                          (uint32_t)(c2 & 0x3Fu);
            if (cp >= 0x800u && !(cp >= 0xD800u && cp <= 0xDFFFu)) {
                *p += 3;
                return cp;
            }
        }
        *p += 1;
        return 0xFFFDu;
    }
    if ((c0 & 0xF8u) == 0xF0u) {
        uint8_t c1 = s[1];
        uint8_t c2 = (c1 != 0u) ? s[2] : 0u;
        uint8_t c3 = (c2 != 0u) ? s[3] : 0u;
        if ((c1 & 0xC0u) == 0x80u && (c2 & 0xC0u) == 0x80u && (c3 & 0xC0u) == 0x80u) {
            uint32_t cp = (((uint32_t)(c0 & 0x07u)) << 18) |
                          (((uint32_t)(c1 & 0x3Fu)) << 12) |
                          (((uint32_t)(c2 & 0x3Fu)) << 6) |
                          (uint32_t)(c3 & 0x3Fu);
            if (cp >= 0x10000u && cp <= 0x10FFFFu) {
                *p += 4;
                return cp;
            }
        }
        *p += 1;
        return 0xFFFDu;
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

/* Map common CJK/fullwidth punctuation to the embedded ASCII glyphs so
 * labels like "恢复默认？" render punctuation instead of Tofu boxes. */
static uint32_t map_punctuation(uint32_t cp)
{
    switch (cp) {
    case 0x00B7u: return '-';  /* · middle dot */
    case 0x2013u: return '-';  /* – en dash */
    case 0x2014u: return '-';  /* — em dash */
    case 0x2018u: return '\''; /* ‘ */
    case 0x2019u: return '\''; /* ’ */
    case 0x201Cu: return '"';  /* “ */
    case 0x201Du: return '"';  /* ” */
    case 0x2026u: return '.';  /* … */
    case 0x3001u: return ',';  /* 、 */
    case 0x3002u: return '.';  /* 。 */
    case 0xFF01u: return '!';  /* ！ */
    case 0xFF08u: return '(';  /* （ */
    case 0xFF09u: return ')';  /* ） */
    case 0xFF0Cu: return ',';  /* ， */
    case 0xFF1Au: return ':';  /* ： */
    case 0xFF1Bu: return ';';  /* ； */
    case 0xFF1Fu: return '?';  /* ？ */
    default:      return cp;
    }
}

static const gfx_ascii_glyph_t *ascii_glyph_for(uint32_t cp)
{
    if (cp < GFX_ASCII_FIRST || cp > GFX_ASCII_LAST) {
        return NULL;
    }
    return &g_gfx_ascii_glyphs[cp - GFX_ASCII_FIRST];
}

static int32_t ascii_advance_px(uint32_t cp, uint32_t pct)
{
    const gfx_ascii_glyph_t *g = ascii_glyph_for(cp);
    if (!g) {
        return gui_dp_to_px(8, pct);
    }
    int32_t adv = gui_dp_to_px((int32_t)g->advance, pct);
    return adv > 0 ? adv : 1;
}

static uint8_t sample_ascii_bilinear(const uint8_t *bitmap,
                                     int32_t w, int32_t h,
                                     int32_t dx, int32_t dy,
                                     int32_t dst_w, int32_t dst_h)
{
    if (dx < 0 || dy < 0 || dx >= dst_w || dy >= dst_h) {
        return 0u;
    }
    if (dst_w == w && dst_h == h) {
        return bitmap[(size_t)dy * (size_t)w + (size_t)dx];
    }
    int32_t sx_fp = ((dx * 2 + 1) * w * 128) / dst_w - 128;
    int32_t sy_fp = ((dy * 2 + 1) * h * 128) / dst_h - 128;
    if (sx_fp < 0) sx_fp = 0;
    if (sy_fp < 0) sy_fp = 0;
    int32_t max_x = (w - 1) * 256;
    int32_t max_y = (h - 1) * 256;
    if (sx_fp > max_x) sx_fp = max_x;
    if (sy_fp > max_y) sy_fp = max_y;

    int32_t x0 = sx_fp >> 8;
    int32_t y0 = sy_fp >> 8;
    int32_t x1 = (x0 + 1 < w) ? (x0 + 1) : x0;
    int32_t y1 = (y0 + 1 < h) ? (y0 + 1) : y0;
    uint32_t fx = (uint32_t)(sx_fp & 255);
    uint32_t fy = (uint32_t)(sy_fp & 255);
    uint32_t ifx = 256u - fx;
    uint32_t ify = 256u - fy;

    uint32_t v00 = bitmap[(size_t)y0 * (size_t)w + (size_t)x0];
    uint32_t v10 = bitmap[(size_t)y0 * (size_t)w + (size_t)x1];
    uint32_t v01 = bitmap[(size_t)y1 * (size_t)w + (size_t)x0];
    uint32_t v11 = bitmap[(size_t)y1 * (size_t)w + (size_t)x1];
    uint32_t top = v00 * ifx + v10 * fx;
    uint32_t bot = v01 * ifx + v11 * fx;
    uint32_t val = (top * ify + bot * fy + 32768u) >> 16;
    return val > 255u ? 255u : (uint8_t)val;
}

static void draw_ascii_char(gfx_surface_t *s, uint32_t cp,
                            int32_t x, int32_t y, uint32_t pct, uint32_t argb)
{
    if (!s || !s->pixels || s->clip.w <= 0 || s->clip.h <= 0) {
        return;
    }
    uint8_t src_a = (uint8_t)((argb >> 24) & 0xFFu);
    if (src_a == 0u) {
        return;
    }
    const gfx_ascii_glyph_t *g = ascii_glyph_for(cp);
    if (!g || g->width == 0u || g->height == 0u) {
        return;
    }

    int32_t dst_w = gui_dp_to_px((int32_t)g->width, pct);
    int32_t dst_h = gui_dp_to_px((int32_t)g->height, pct);
    if (dst_w < 1) dst_w = 1;
    if (dst_h < 1) dst_h = 1;
    int32_t gx = x + gui_dp_to_px((int32_t)g->bearing_x, pct);
    int32_t gy = y + gui_dp_to_px((int32_t)GFX_ASCII_ASCENDER -
                                  (int32_t)g->bearing_y, pct);

    int32_t x0 = gx, y0 = gy, x1 = gx + dst_w, y1 = gy + dst_h;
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

    const uint8_t *bitmap = g_gfx_ascii_bitmap + g->data_offset;
    uint32_t rgb = argb & 0x00FFFFFFu;
    for (int32_t py = y0; py < y1; py++) {
        uint32_t *row = &s->pixels[(size_t)py * (size_t)s->stride_px];
        for (int32_t px = x0; px < x1; px++) {
            uint8_t ga = sample_ascii_bilinear(bitmap,
                                               (int32_t)g->width,
                                               (int32_t)g->height,
                                               px - gx, py - gy,
                                               dst_w, dst_h);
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
}

int32_t gfx_cjk_draw_glyph(gfx_surface_t *s, uint32_t cp,
                           int32_t x, int32_t y, uint32_t scale_pct,
                           uint32_t argb)
{
    uint32_t pct = gui_clamp_scale_pct(scale_pct);
    uint32_t mapped = map_punctuation(cp);
    if (mapped >= GFX_ASCII_FIRST && mapped <= GFX_ASCII_LAST) {
        draw_ascii_char(s, mapped, x, y, pct, argb);
        return ascii_advance_px(mapped, pct);
    }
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

int32_t gfx_cjk_draw_text(gfx_surface_t *s, const char *utf8,
                          int32_t x, int32_t y, uint32_t scale_pct,
                          uint32_t argb)
{
    if (!utf8) {
        return 0;
    }
    uint32_t pct = gui_clamp_scale_pct(scale_pct);
    int32_t cx = x;
    const char *p = utf8;
    while (*p) {
        uint32_t cp = gfx_cjk_decode_utf8(&p);
        if (cp == 0u) {
            break;
        }
        uint32_t mapped = map_punctuation(cp);
        if (mapped >= GFX_ASCII_FIRST && mapped <= GFX_ASCII_LAST) {
            draw_ascii_char(s, mapped, cx, y, pct, argb);
            cx += ascii_advance_px(mapped, pct);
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
    int32_t cjk_adv = gui_dp_to_px(16, pct);
    if (cjk_adv < 8) cjk_adv = 8;
    int32_t w = 0;
    const char *p = utf8;
    while (*p) {
        uint32_t cp = gfx_cjk_decode_utf8(&p);
        if (cp == 0u) {
            break;
        }
        uint32_t mapped = map_punctuation(cp);
        if (mapped >= GFX_ASCII_FIRST && mapped <= GFX_ASCII_LAST) {
            w += ascii_advance_px(mapped, pct);
        } else {
            w += cjk_adv;
        }
    }
    return w;
}
