/*
 * libgfx/gfx_ttf_stb.c — Single-TU stb_truetype v1.26 isolation wrapper (FONT-1)
 *
 * Compiles stb_truetype.h with STBTT_STATIC so zero stbtt_* symbols are
 * exported. Maps standard math primitives to OS01 <math.h> and supplies tiny
 * static helpers for cos/acos/pow (not exported by OS01 libm).
 */

#include "gfx_ttf_stb.h"
#include "gfx_font.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static double gfx_stb_cos(double x)
{
    const double two_pi = 6.28318530717958647692;
    const double pi     = 3.14159265358979323846;
    x = fmod(x, two_pi);
    if (x < -pi) {
        x += two_pi;
    } else if (x > pi) {
        x -= two_pi;
    }
    double x2 = x * x;
    double term = 1.0;
    double sum = 1.0;
    for (int n = 1; n <= 9; n++) {
        term *= -x2 / (double)((2 * n - 1) * (2 * n));
        sum += term;
    }
    return sum;
}

static double gfx_stb_sin(double x)
{
    return gfx_stb_cos(1.57079632679489661923 - x);
}

static double gfx_stb_acos(double x)
{
    if (x <= -1.0) {
        return 3.14159265358979323846;
    }
    if (x >= 1.0) {
        return 0.0;
    }
    /* Newton-Raphson on cos(y) - x = 0 starting from linear approx. */
    double y = 1.57079632679489661923 - x * (1.0 + x * x * 0.16666666666666666);
    if (y < 0.0) {
        y = 0.05;
    } else if (y > 3.14159265358979323846) {
        y = 3.09;
    }
    for (int i = 0; i < 8; i++) {
        double s = gfx_stb_sin(y);
        if (fabs(s) < 1e-12) {
            break;
        }
        double dy = (gfx_stb_cos(y) - x) / s;
        y += dy;
        if (fabs(dy) < 1e-12) {
            break;
        }
    }
    return y;
}

static double gfx_stb_ln(double x)
{
    if (x <= 0.0) {
        return 0.0;
    }
    int k = 0;
    while (x > 1.4142135623730950488) {
        x *= 0.5;
        k++;
    }
    while (x < 0.7071067811865475244) {
        x *= 2.0;
        k--;
    }
    double y = (x - 1.0) / (x + 1.0);
    double y2 = y * y;
    double term = y;
    double sum = 0.0;
    for (int n = 1; n <= 19; n += 2) {
        sum += term / (double)n;
        term *= y2;
    }
    return 2.0 * sum + (double)k * 0.69314718055994530942;
}

static double gfx_stb_exp(double x)
{
    const double ln2 = 0.69314718055994530942;
    if (x > 700.0) {
        x = 700.0;
    } else if (x < -700.0) {
        return 0.0;
    }
    int k = (int)floor(x / ln2 + 0.5);
    double r = x - (double)k * ln2;
    double term = 1.0;
    double sum = 1.0;
    for (int n = 1; n <= 16; n++) {
        term *= r / (double)n;
        sum += term;
    }
    while (k > 0) {
        sum *= 2.0;
        k--;
    }
    while (k < 0) {
        sum *= 0.5;
        k++;
    }
    return sum;
}

static double gfx_stb_pow(double base, double exp_val)
{
    if (exp_val == 0.0) {
        return 1.0;
    }
    if (base == 0.0) {
        return 0.0;
    }
    /* Fast exact path for small integer exponents (e.g., CFF 10^e). */
    double rounded = floor(exp_val + 0.5);
    if (fabs(exp_val - rounded) < 1e-12 && fabs(rounded) < 1024.0) {
        int e = (int)rounded;
        int neg = e < 0;
        unsigned int ue = (unsigned int)(neg ? -e : e);
        double res = 1.0;
        double b = base;
        while (ue > 0u) {
            if (ue & 1u) {
                res *= b;
            }
            b *= b;
            ue >>= 1;
        }
        return neg ? (1.0 / res) : res;
    }
    if (base < 0.0) {
        return 0.0;
    }
    return gfx_stb_exp(exp_val * gfx_stb_ln(base));
}

#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_ifloor(x)   ((int)floor(x))
#define STBTT_iceil(x)    ((int)ceil(x))
#define STBTT_sqrt(x)     sqrt(x)
#define STBTT_pow(x, y)   gfx_stb_pow((x), (y))
#define STBTT_fmod(x, y)  fmod((x), (y))
#define STBTT_cos(x)      gfx_stb_cos(x)
#define STBTT_acos(x)     gfx_stb_acos(x)
#define STBTT_fabs(x)     fabs(x)
#define STBTT_malloc(x,u) ((void)(u), malloc(x))
#define STBTT_free(x,u)   ((void)(u), free(x))
#define STBTT_assert(x)   ((void)0)
#define STBTT_strlen(x)   strlen(x)
#define STBTT_memcpy      memcpy
#define STBTT_memset      memset

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wsign-compare"
#endif

#include "thirdparty/stb_truetype.h"

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif

struct gfx_ttf_backend {
    stbtt_fontinfo info;
    size_t         data_size;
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

/* Pre-validate SFNT/TTC table directory bounds so truncated/corrupt files
 * cannot trigger out-of-bounds reads inside stb_truetype. */
static bool validate_sfnt_bounds(const uint8_t *data, size_t size,
                                 uint32_t ttc_index, int *out_offset)
{
    if (!data || size < 12u || !out_offset) {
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
    for (uint16_t i = 0u; i < num_tables; i++) {
        const uint8_t *rec = data + font_off + 12u + (size_t)i * 16u;
        uint32_t tbl_off = read_be32(rec + 8u);
        uint32_t tbl_len = read_be32(rec + 12u);
        if ((size_t)tbl_off > size || (size_t)tbl_len > size - (size_t)tbl_off) {
            return false;
        }
    }
    if (font_off > 0x7FFFFFFFu) {
        return false;
    }
    *out_offset = (int)font_off;
    return true;
}

GFX_TTF_INTERNAL gfx_ttf_backend_t *gfx_ttf_backend_create(const uint8_t *data,
                                                           size_t size,
                                                           uint32_t ttc_index)
{
    int offset = -1;
    if (!validate_sfnt_bounds(data, size, ttc_index, &offset)) {
        return NULL;
    }
    int stb_off = stbtt_GetFontOffsetForIndex(data, (int)ttc_index);
    if (stb_off < 0 || stb_off != offset) {
        return NULL;
    }

    gfx_ttf_backend_t *b = (gfx_ttf_backend_t *)calloc(1u, sizeof(*b));
    if (!b) {
        return NULL;
    }
    if (!stbtt_InitFont(&b->info, data, offset)) {
        free(b);
        return NULL;
    }
    if (b->info.numGlyphs <= 0) {
        free(b);
        return NULL;
    }
    b->data_size = size;
    return b;
}

GFX_TTF_INTERNAL void gfx_ttf_backend_destroy(gfx_ttf_backend_t *b)
{
    free(b);
}

GFX_TTF_INTERNAL uint32_t gfx_ttf_backend_num_glyphs(const gfx_ttf_backend_t *b)
{
    if (!b || b->info.numGlyphs <= 0) {
        return 0u;
    }
    return (uint32_t)b->info.numGlyphs;
}

GFX_TTF_INTERNAL int32_t gfx_ttf_backend_find_glyph(const gfx_ttf_backend_t *b,
                                                    uint32_t codepoint)
{
    if (!b || codepoint == 0u || codepoint > 0x10FFFFu) {
        return 0;
    }
    return (int32_t)stbtt_FindGlyphIndex(&b->info, (int)codepoint);
}

static int32_t round_float_to_i32(float v)
{
    return (int32_t)floor((double)v + 0.5);
}

GFX_TTF_INTERNAL void gfx_ttf_backend_vmetrics(const gfx_ttf_backend_t *b,
                                               uint16_t pixel_height,
                                               int16_t *out_ascender,
                                               int16_t *out_descender,
                                               int16_t *out_line_gap,
                                               uint16_t *out_line_height,
                                               uint16_t *out_advance_mono)
{
    if (!b || pixel_height == 0u) {
        return;
    }
    float scale = stbtt_ScaleForPixelHeight(&b->info, (float)pixel_height);
    int ascent = 0, descent = 0, line_gap = 0;
    stbtt_GetFontVMetrics(&b->info, &ascent, &descent, &line_gap);

    int32_t asc = round_float_to_i32((float)ascent * scale);
    int32_t desc = round_float_to_i32((float)descent * scale);
    int32_t gap = round_float_to_i32((float)line_gap * scale);
    int32_t lh = asc - desc + gap;
    if (lh < 1) {
        lh = (int32_t)pixel_height;
    }

    uint16_t mono_adv = 0u;
    int g_m = stbtt_FindGlyphIndex(&b->info, 'M');
    int g_i = stbtt_FindGlyphIndex(&b->info, 'i');
    int g_0 = stbtt_FindGlyphIndex(&b->info, '0');
    if (g_m > 0 && g_i > 0 && g_0 > 0) {
        int adv_m = 0, adv_i = 0, adv_0 = 0, lsb = 0;
        stbtt_GetGlyphHMetrics(&b->info, g_m, &adv_m, &lsb);
        stbtt_GetGlyphHMetrics(&b->info, g_i, &adv_i, &lsb);
        stbtt_GetGlyphHMetrics(&b->info, g_0, &adv_0, &lsb);
        if (adv_m > 0 && adv_m == adv_i && adv_m == adv_0) {
            int32_t ma = round_float_to_i32((float)adv_m * scale);
            if (ma < 1) {
                ma = 1;
            }
            if (ma > 65535) {
                ma = 65535;
            }
            mono_adv = (uint16_t)ma;
        }
    }

    if (out_ascender)     *out_ascender = (int16_t)asc;
    if (out_descender)    *out_descender = (int16_t)desc;
    if (out_line_gap)     *out_line_gap = (int16_t)gap;
    if (out_line_height)  *out_line_height = (uint16_t)(lh > 65535 ? 65535 : lh);
    if (out_advance_mono) *out_advance_mono = mono_adv;
}

GFX_TTF_INTERNAL bool gfx_ttf_backend_rasterize(const gfx_ttf_backend_t *b,
                                                int32_t glyph_index,
                                                uint16_t pixel_height,
                                                uint8_t **out_bitmap,
                                                uint16_t *out_width,
                                                uint16_t *out_height,
                                                int16_t *out_bearing_x,
                                                int16_t *out_bearing_y,
                                                uint16_t *out_advance)
{
    if (!b || glyph_index <= 0 || pixel_height == 0u || !out_bitmap) {
        return false;
    }

    float scale = stbtt_ScaleForPixelHeight(&b->info, (float)pixel_height);
    int adv_raw = 0, lsb_raw = 0;
    stbtt_GetGlyphHMetrics(&b->info, (int)glyph_index, &adv_raw, &lsb_raw);
    int32_t adv = round_float_to_i32((float)adv_raw * scale);
    if (adv < 0) {
        adv = 0;
    } else if (adv > 65535) {
        adv = 65535;
    }

    int ix0 = 0, iy0 = 0, ix1 = 0, iy1 = 0;
    stbtt_GetGlyphBitmapBox(&b->info, (int)glyph_index, scale, scale,
                            &ix0, &iy0, &ix1, &iy1);
    int w = ix1 - ix0;
    int h = iy1 - iy0;
    if (w < 0) w = 0;
    if (h < 0) h = 0;
    if ((uint32_t)w > GFX_FONT_MAX_GLYPH_DIM ||
        (uint32_t)h > GFX_FONT_MAX_GLYPH_DIM) {
        return false;
    }

    uint8_t *buf = NULL;
    if (w > 0 && h > 0) {
        size_t bytes = (size_t)w * (size_t)h;
        buf = (uint8_t *)malloc(bytes);
        if (!buf) {
            return false;
        }
        memset(buf, 0, bytes);
        stbtt_MakeGlyphBitmap(&b->info, buf, w, h, w, scale, scale,
                              (int)glyph_index);
    }

    *out_bitmap = buf;
    if (out_width)     *out_width = (uint16_t)w;
    if (out_height)    *out_height = (uint16_t)h;
    if (out_bearing_x) *out_bearing_x = (int16_t)ix0;
    if (out_bearing_y) *out_bearing_y = (int16_t)(-iy0);
    if (out_advance)   *out_advance = (uint16_t)adv;
    return true;
}
