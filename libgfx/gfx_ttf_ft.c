/*
 * libgfx/gfx_ttf_ft.c — Single-TU FreeType2 hinting backend (FONT-2)
 *
 * Implements the six hidden gfx_ttf_backend_* entry points using minimal
 * FreeType 2.15.0 (integer fixed-point hinting + A8 grayscale rasterizer).
 * Target builds merge this object with libfreetype.a via ld -r and localize
 * all FreeType symbols so zero FT_* symbols are exported.
 */

#include "gfx_ttf_backend.h"
#include "gfx_font.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include <ft2build.h>
#include FT_FREETYPE_H

struct gfx_ttf_backend {
    FT_Library lib;
    FT_Face    face;
    FT_Int32   load_flags;
    uint32_t   num_glyphs;
    uint16_t   last_pixel_height;
};

static uint32_t read_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) |
           ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  |
           (uint32_t)p[3];
}

static uint16_t read_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

/* Pre-validate SFNT/TTC table directory bounds and inspect table tags to
 * choose between native TrueType bytecode hinting and forced auto-hinting. */
static bool validate_sfnt_bounds(const uint8_t *data, size_t size,
                                 uint32_t ttc_index,
                                 bool *out_force_autohint)
{
    if (!data || size < 12u || !out_force_autohint) {
        return false;
    }
    /* Reject values > 0xFFFF so high bits cannot select named instances. */
    if (ttc_index > 0xFFFFu) {
        return false;
    }

    uint32_t tag = read_be32(data);
    uint32_t font_off = 0u;

    if (tag == 0x74746366u) { /* 'ttcf' */
        if (size < 16u) {
            return false;
        }
        uint32_t num_fonts = read_be32(data + 8u);
        if (num_fonts == 0u || ttc_index >= num_fonts) {
            return false;
        }
        if ((size_t)num_fonts > (size - 12u) / 4u) {
            return false;
        }
        font_off = read_be32(data + 12u + (size_t)ttc_index * 4u);
        if (font_off > size || size - font_off < 12u) {
            return false;
        }
    } else if (tag == 0x00010000u || tag == 0x4F54544Fu ||
               tag == 0x74727565u || tag == 0x74797031u) {
        if (ttc_index != 0u) {
            return false;
        }
        font_off = 0u;
    } else {
        return false;
    }

    uint16_t num_tables = read_be16(data + font_off + 4u);
    if (num_tables == 0u || (size_t)num_tables > (size - font_off - 12u) / 16u) {
        return false;
    }

    bool has_cff = false;
    bool has_fpgm = false;
    bool has_prep = false;
    bool has_cvt = false;

    for (uint16_t i = 0u; i < num_tables; i++) {
        const uint8_t *rec = data + font_off + 12u + (size_t)i * 16u;
        uint32_t tbl_tag = read_be32(rec);
        uint32_t tbl_off = read_be32(rec + 8u);
        uint32_t tbl_len = read_be32(rec + 12u);
        if ((size_t)tbl_off > size || (size_t)tbl_len > size - (size_t)tbl_off) {
            return false;
        }
        if (tbl_tag == 0x43464620u) has_cff = true;  /* 'CFF ' */
        if (tbl_tag == 0x6670676Du) has_fpgm = true; /* 'fpgm' */
        if (tbl_tag == 0x70726570u) has_prep = true; /* 'prep' */
        if (tbl_tag == 0x63767420u) has_cvt = true;  /* 'cvt ' */
    }

    /* CFF outlines or TrueType lacking all three global hinting tables
     * (fpgm/prep/cvt ) use FreeType's auto-hinter. */
    *out_force_autohint = has_cff || (!has_fpgm && !has_prep && !has_cvt);
    return true;
}

/* Round 26.6 fixed-point integer to nearest integer, half away from zero. */
static bool round_26_6_to_i64(FT_Pos val, int64_t *out)
{
    if (!out) {
        return false;
    }
    int64_t v = (int64_t)val;
    if (v >= 0) {
        if (v > INT64_MAX - 32) {
            return false;
        }
        *out = (v + 32) / 64;
    } else {
        if (v < INT64_MIN + 32) {
            return false;
        }
        *out = -((-v + 32) / 64);
    }
    return true;
}

static bool ensure_pixel_size(gfx_ttf_backend_t *b, uint16_t pixel_height)
{
    if (!b || !b->face || pixel_height == 0u) {
        return false;
    }
    if (b->last_pixel_height == pixel_height) {
        return true;
    }
    b->last_pixel_height = 0u;
    if (FT_Set_Pixel_Sizes(b->face, 0u, (FT_UInt)pixel_height) != 0) {
        return false;
    }
    b->last_pixel_height = pixel_height;
    return true;
}

GFX_TTF_INTERNAL gfx_ttf_backend_t *gfx_ttf_backend_create(const uint8_t *data,
                                                           size_t size,
                                                           uint32_t ttc_index)
{
    if (size > (size_t)LONG_MAX) {
        return NULL;
    }
    bool force_autohint = false;
    if (!validate_sfnt_bounds(data, size, ttc_index, &force_autohint)) {
        return NULL;
    }

    gfx_ttf_backend_t *b = (gfx_ttf_backend_t *)calloc(1u, sizeof(*b));
    if (!b) {
        return NULL;
    }
    if (FT_Init_FreeType(&b->lib) != 0 || !b->lib) {
        free(b);
        return NULL;
    }
    if (FT_New_Memory_Face(b->lib, (const FT_Byte *)data,
                           (FT_Long)size, (FT_Long)ttc_index, &b->face) != 0 ||
        !b->face) {
        FT_Done_FreeType(b->lib);
        free(b);
        return NULL;
    }
    if (!FT_IS_SCALABLE(b->face) ||
        b->face->num_glyphs <= 0 ||
        b->face->num_glyphs > (FT_Long)INT32_MAX) {
        FT_Done_Face(b->face);
        FT_Done_FreeType(b->lib);
        free(b);
        return NULL;
    }
    if (FT_Select_Charmap(b->face, FT_ENCODING_UNICODE) != 0) {
        FT_Done_Face(b->face);
        FT_Done_FreeType(b->lib);
        free(b);
        return NULL;
    }

    b->num_glyphs = (uint32_t)b->face->num_glyphs;
    b->load_flags = FT_LOAD_RENDER | FT_LOAD_TARGET_NORMAL | FT_LOAD_NO_BITMAP;
    if (force_autohint) {
        b->load_flags |= FT_LOAD_FORCE_AUTOHINT;
    }
    b->last_pixel_height = 0u;
    return b;
}

GFX_TTF_INTERNAL void gfx_ttf_backend_destroy(gfx_ttf_backend_t *b)
{
    if (!b) {
        return;
    }
    if (b->face) {
        FT_Done_Face(b->face);
        b->face = NULL;
    }
    if (b->lib) {
        FT_Done_FreeType(b->lib);
        b->lib = NULL;
    }
    free(b);
}

GFX_TTF_INTERNAL uint32_t gfx_ttf_backend_num_glyphs(const gfx_ttf_backend_t *b)
{
    if (!b) {
        return 0u;
    }
    return b->num_glyphs;
}

GFX_TTF_INTERNAL int32_t gfx_ttf_backend_find_glyph(const gfx_ttf_backend_t *b,
                                                    uint32_t codepoint)
{
    if (!b || !b->face || codepoint == 0u || codepoint > 0x10FFFFu) {
        return 0;
    }
    FT_UInt gid = FT_Get_Char_Index(b->face, (FT_ULong)codepoint);
    if (gid == 0u || gid >= b->num_glyphs) {
        return 0;
    }
    return (int32_t)gid;
}

static bool probe_glyph_advance(gfx_ttf_backend_t *b, uint32_t cp,
                                bool *out_found, int64_t *out_adv)
{
    *out_found = false;
    *out_adv = 0;
    FT_UInt gid = FT_Get_Char_Index(b->face, (FT_ULong)cp);
    if (gid == 0u || gid >= b->num_glyphs) {
        return true;
    }
    if (FT_Load_Glyph(b->face, gid, b->load_flags) != 0) {
        return false;
    }
    if (!b->face->glyph) {
        return false;
    }
    if (!round_26_6_to_i64(b->face->glyph->advance.x, out_adv)) {
        return false;
    }
    if (*out_adv < 0 || *out_adv > 65535) {
        return false;
    }
    *out_found = true;
    return true;
}

GFX_TTF_INTERNAL bool gfx_ttf_backend_vmetrics(gfx_ttf_backend_t *b,
                                               uint16_t pixel_height,
                                               int16_t *out_ascender,
                                               int16_t *out_descender,
                                               int16_t *out_line_gap,
                                               uint16_t *out_line_height,
                                               uint16_t *out_advance_mono)
{
    if (!b || !b->face || pixel_height == 0u) {
        return false;
    }
    if (!ensure_pixel_size(b, pixel_height)) {
        return false;
    }
    if (!b->face->size) {
        return false;
    }

    const FT_Size_Metrics *m = &b->face->size->metrics;
    int64_t a = 0, d = 0, h = 0;
    if (!round_26_6_to_i64(m->ascender, &a) ||
        !round_26_6_to_i64(m->descender, &d) ||
        !round_26_6_to_i64(m->height, &h)) {
        return false;
    }

    if (a < INT16_MIN || a > INT16_MAX ||
        d < INT16_MIN || d > INT16_MAX) {
        return false;
    }

    int64_t span = a - d;
    if (span < 0) {
        return false;
    }
    int64_t lh = 1;
    if ((int64_t)pixel_height > lh) lh = (int64_t)pixel_height;
    if (h > lh) lh = h;
    if (span > lh) lh = span;
    int64_t gap = lh - span;

    if (lh < 1 || lh > UINT16_MAX ||
        gap < INT16_MIN || gap > INT16_MAX) {
        return false;
    }

    uint16_t mono_adv = 0u;
    bool fm = false, fi = false, f0 = false;
    int64_t am = 0, ai = 0, a0 = 0;
    if (!probe_glyph_advance(b, 'M', &fm, &am) ||
        !probe_glyph_advance(b, 'i', &fi, &ai) ||
        !probe_glyph_advance(b, '0', &f0, &a0)) {
        return false;
    }
    if (fm && fi && f0 && am > 0 && am == ai && am == a0) {
        mono_adv = (uint16_t)am;
    }

    if (out_ascender)     *out_ascender = (int16_t)a;
    if (out_descender)    *out_descender = (int16_t)d;
    if (out_line_gap)     *out_line_gap = (int16_t)gap;
    if (out_line_height)  *out_line_height = (uint16_t)lh;
    if (out_advance_mono) *out_advance_mono = mono_adv;
    return true;
}

GFX_TTF_INTERNAL bool gfx_ttf_backend_rasterize(gfx_ttf_backend_t *b,
                                                int32_t glyph_index,
                                                uint16_t pixel_height,
                                                uint8_t **out_bitmap,
                                                uint16_t *out_width,
                                                uint16_t *out_height,
                                                int16_t *out_bearing_x,
                                                int16_t *out_bearing_y,
                                                uint16_t *out_advance)
{
    if (out_bitmap)    *out_bitmap = NULL;
    if (out_width)     *out_width = 0u;
    if (out_height)    *out_height = 0u;
    if (out_bearing_x) *out_bearing_x = 0;
    if (out_bearing_y) *out_bearing_y = 0;
    if (out_advance)   *out_advance = 0u;

    if (!b || !b->face || !out_bitmap ||
        glyph_index <= 0 || (uint32_t)glyph_index >= b->num_glyphs ||
        pixel_height == 0u) {
        return false;
    }
    if (!ensure_pixel_size(b, pixel_height)) {
        return false;
    }
    if (FT_Load_Glyph(b->face, (FT_UInt)glyph_index, b->load_flags) != 0) {
        return false;
    }
    FT_GlyphSlot slot = b->face->glyph;
    if (!slot) {
        return false;
    }

    int64_t adv = 0;
    if (!round_26_6_to_i64(slot->advance.x, &adv)) {
        return false;
    }
    if (adv < 0 || adv > UINT16_MAX) {
        return false;
    }
    FT_Int bx = slot->bitmap_left;
    FT_Int by = slot->bitmap_top;
    if (bx < INT16_MIN || bx > INT16_MAX ||
        by < INT16_MIN || by > INT16_MAX) {
        return false;
    }

    const FT_Bitmap *bm = &slot->bitmap;
    if (bm->width == 0u || bm->rows == 0u) {
        /* Blank glyph (e.g. space): NULL bitmap, zero dimensions, valid advance. */
        if (out_bearing_x) *out_bearing_x = (int16_t)bx;
        if (out_bearing_y) *out_bearing_y = (int16_t)by;
        if (out_advance)   *out_advance = (uint16_t)adv;
        return true;
    }

    if (bm->pixel_mode != FT_PIXEL_MODE_GRAY ||
        bm->num_grays != 256 ||
        !bm->buffer) {
        return false;
    }
    if (bm->width > GFX_FONT_MAX_GLYPH_DIM ||
        bm->rows > GFX_FONT_MAX_GLYPH_DIM) {
        return false;
    }

    int64_t pitch = (int64_t)bm->pitch;
    int64_t abs_pitch = (pitch >= 0) ? pitch : -pitch;
    if (abs_pitch < (int64_t)bm->width) {
        return false;
    }
    if ((uint64_t)bm->rows > (uint64_t)SIZE_MAX / (uint64_t)bm->width) {
        return false;
    }
    size_t bytes = (size_t)bm->width * (size_t)bm->rows;
    if (bm->rows > 1u &&
        (uint64_t)(bm->rows - 1u) > (uint64_t)SIZE_MAX / (uint64_t)abs_pitch) {
        return false;
    }

    uint8_t *buf = (uint8_t *)malloc(bytes);
    if (!buf) {
        return false;
    }
    for (uint32_t row = 0u; row < bm->rows; row++) {
        const uint8_t *src = bm->buffer + (ptrdiff_t)row * (ptrdiff_t)pitch;
        memcpy(buf + (size_t)row * (size_t)bm->width, src, (size_t)bm->width);
    }

    *out_bitmap = buf;
    if (out_width)     *out_width = (uint16_t)bm->width;
    if (out_height)    *out_height = (uint16_t)bm->rows;
    if (out_bearing_x) *out_bearing_x = (int16_t)bx;
    if (out_bearing_y) *out_bearing_y = (int16_t)by;
    if (out_advance)   *out_advance = (uint16_t)adv;
    return true;
}
