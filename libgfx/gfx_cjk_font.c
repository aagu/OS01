/*
 * libgfx/gfx_cjk_font.c — Mixed UTF-8 / CJK Font Facade over libgfx TTF Engine (FONT-1)
 *
 * Preserves the legacy gfx_cjk_font.h public API while delegating all glyph
 * lookup, metrics, and A8 anti-aliased rasterization to gfx_font_default()
 * (sans.ttf + cjk.ttf). Static embedded atlas footprint is 0 bytes.
 */

#include "gfx_cjk_font.h"
#include "gfx_font.h"

#include <stddef.h>
#include <stdint.h>

size_t gfx_cjk_atlas_bytes(void)
{
    return 0u;
}

uint32_t gfx_cjk_glyph_count(void)
{
    gfx_font_face_t *cjk = gfx_font_default(GFX_FONT_FAMILY_CJK);
    return gfx_font_face_glyph_count(cjk);
}

uint32_t gfx_cjk_decode_utf8(const char **p)
{
    return gfx_utf8_decode(p);
}

int32_t gfx_cjk_lookup(uint32_t cp)
{
    gfx_font_face_t *cjk = gfx_font_default(GFX_FONT_FAMILY_CJK);
    int32_t gid = gfx_font_find_glyph_index(cjk, cp);
    return gid > 0 ? gid : -1;
}

static uint16_t cjk_pixel_height(uint32_t scale_pct)
{
    uint32_t pct = gui_clamp_scale_pct(scale_pct);
    int32_t px = gui_dp_to_px(14, pct);
    if (px < 8) {
        px = 8;
    }
    if (px > (int32_t)GFX_FONT_MAX_PIXEL_HEIGHT) {
        px = (int32_t)GFX_FONT_MAX_PIXEL_HEIGHT;
    }
    return (uint16_t)px;
}

static size_t encode_utf8(uint32_t cp, char out[5])
{
    if (cp == 0u || cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) {
        cp = 0xFFFDu;
    }
    if (cp < 0x80u) {
        out[0] = (char)cp;
        out[1] = '\0';
        return 1u;
    }
    if (cp < 0x800u) {
        out[0] = (char)(0xC0u | (cp >> 6));
        out[1] = (char)(0x80u | (cp & 0x3Fu));
        out[2] = '\0';
        return 2u;
    }
    if (cp < 0x10000u) {
        out[0] = (char)(0xE0u | (cp >> 12));
        out[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        out[2] = (char)(0x80u | (cp & 0x3Fu));
        out[3] = '\0';
        return 3u;
    }
    out[0] = (char)(0xF0u | (cp >> 18));
    out[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
    out[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
    out[3] = (char)(0x80u | (cp & 0x3Fu));
    out[4] = '\0';
    return 4u;
}

int32_t gfx_cjk_draw_glyph(gfx_surface_t *s, uint32_t cp,
                           int32_t x, int32_t y, uint32_t scale_pct,
                           uint32_t argb)
{
    char buf[5];
    encode_utf8(cp, buf);
    return gfx_cjk_draw_text(s, buf, x, y, scale_pct, argb);
}

int32_t gfx_cjk_draw_text(gfx_surface_t *s, const char *utf8,
                          int32_t x, int32_t y, uint32_t scale_pct,
                          uint32_t argb)
{
    if (!utf8) {
        return 0;
    }
    uint16_t px = cjk_pixel_height(scale_pct);
    gfx_font_face_t *sans = gfx_font_default(GFX_FONT_FAMILY_SANS);
    gfx_font_face_t *cjk = gfx_font_default(GFX_FONT_FAMILY_CJK);
    return gfx_font_draw_text(s, sans, cjk, px, utf8, x, y, argb);
}

int32_t gfx_cjk_measure_text(const char *utf8, uint32_t scale_pct)
{
    if (!utf8) {
        return 0;
    }
    uint16_t px = cjk_pixel_height(scale_pct);
    gfx_font_face_t *sans = gfx_font_default(GFX_FONT_FAMILY_SANS);
    gfx_font_face_t *cjk = gfx_font_default(GFX_FONT_FAMILY_CJK);
    return gfx_font_measure_text(sans, cjk, px, utf8);
}
