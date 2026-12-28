#include "terminal_fonts.h"

#include <stddef.h>
#include <string.h>
#include <wm/wm_scale.h>

#ifndef CONFIG_TERM_EMBED_FALLBACK
#define CONFIG_TERM_EMBED_FALLBACK 1
#endif

#if CONFIG_TERM_EMBED_FALLBACK
extern char _binary_terminal_font_psf_start[];
extern char _binary_terminal_font_psf_end[];
#endif

static term_font_t g_scale_cache[WM_SCALE_COUNT];
static bool        g_scale_init[WM_SCALE_COUNT];
static bool        g_scale_valid[WM_SCALE_COUNT];

bool term_font_from_psf2(const psf2_t *psf, term_font_t *out)
{
    if (!psf || !out)
        return false;
    if (psf->magic != PSF2_MAGIC || psf->headersize < sizeof(psf2_t))
        return false;
    if (psf->numglyph == 0u || psf->bytesperglyph == 0u)
        return false;
    if (psf->width == 0u || psf->height == 0u)
        return false;
    uint32_t row_bytes = (psf->width + 7u) / 8u;
    if (psf->height > UINT32_MAX / row_bytes)
        return false;
    if (psf->bytesperglyph < row_bytes * psf->height)
        return false;

    memset(out, 0, sizeof(*out));
    out->width = psf->width;
    out->height = psf->height;
    out->ascender = (int32_t)psf->height;
    out->pixel_height = 0u;
    out->is_ttf = false;
    out->psf2 = psf;
    return true;
}

bool term_font_is_valid(const term_font_t *f)
{
    if (!f || f->width == 0u || f->height == 0u)
        return false;
    if (f->is_ttf)
        return f->mono != NULL && f->pixel_height > 0u;
    if (!f->psf2)
        return false;
    const psf2_t *p = f->psf2;
    if (p->magic != PSF2_MAGIC || p->headersize < sizeof(psf2_t))
        return false;
    if (p->numglyph == 0u || p->bytesperglyph == 0u)
        return false;
    if (p->width == 0u || p->height == 0u)
        return false;
    uint32_t row_bytes = (p->width + 7u) / 8u;
    if (p->height > UINT32_MAX / row_bytes)
        return false;
    return p->bytesperglyph >= row_bytes * p->height;
}

static bool init_ttf_font_for_px(uint16_t px, term_font_t *out)
{
    gfx_font_face_t *mono = gfx_font_default(GFX_FONT_FAMILY_MONO);
    if (!mono)
        return false;

    gfx_font_metrics_t fm;
    if (!gfx_font_get_metrics(mono, px, &fm))
        return false;

    uint32_t cell_w = fm.advance_mono;
    if (cell_w == 0u)
        cell_w = ((uint32_t)px + 1u) / 2u;
    if (cell_w == 0u)
        cell_w = 8u;

    uint32_t cell_h = fm.line_height;
    if (cell_h < (uint32_t)px)
        cell_h = (uint32_t)px;
    if (cell_h == 0u)
        cell_h = 16u;

    int32_t asc = fm.ascender;
    if (asc <= 0)
        asc = (int32_t)((cell_h * 4u) / 5u);

    /* Merge ink bounds across printable ASCII (0x20..0x7e) so glyphs such as
     * '#', '%', '&', '_' are not clipped against the nominal monospace cell. */
    int64_t min_x = 0;
    int64_t max_x = (int64_t)cell_w;
    int64_t min_y = -(int64_t)asc;
    int64_t max_y = (int64_t)cell_h - (int64_t)asc;
    for (uint32_t cp = 0x20u; cp <= 0x7eu; cp++) {
        gfx_glyph_view_t gv;
        if (!gfx_font_get_glyph(mono, px, cp, &gv)) {
            if (gfx_font_has_codepoint(mono, cp))
                return false;
            continue;
        }
        if (gv.is_tofu || !gv.bitmap || gv.width == 0u || gv.height == 0u)
            continue;
        int64_t gx0 = (int64_t)gv.bearing_x;
        int64_t gx1 = gx0 + (int64_t)gv.width;
        int64_t gy0 = -(int64_t)gv.bearing_y;
        int64_t gy1 = gy0 + (int64_t)gv.height;
        if (gx0 < min_x) min_x = gx0;
        if (gx1 > max_x) max_x = gx1;
        if (gy0 < min_y) min_y = gy0;
        if (gy1 > max_y) max_y = gy1;
    }

    int64_t span_w = max_x - min_x;
    int64_t span_h = max_y - min_y;
    int64_t x_orig = (min_x < 0) ? -min_x : 0;
    int64_t new_asc = (min_y < 0) ? -min_y : 0;
    if (span_w <= 0 || span_w > 65535 ||
        span_h <= 0 || span_h > 65535 ||
        x_orig < INT32_MIN || x_orig > INT32_MAX ||
        new_asc < INT32_MIN || new_asc > INT32_MAX) {
        return false;
    }

    memset(out, 0, sizeof(*out));
    out->width = (uint32_t)span_w;
    out->height = (uint32_t)span_h;
    out->ascender = (int32_t)new_asc;
    out->x_origin = (int32_t)x_orig;
    out->pixel_height = px;
    out->is_ttf = true;
    out->mono = mono;
    out->cjk = gfx_font_default(GFX_FONT_FAMILY_CJK);
    out->psf2 = NULL;
    return true;
}

#if CONFIG_TERM_EMBED_FALLBACK
static bool init_embedded_psf2_fallback(term_font_t *out)
{
    const void *start = _binary_terminal_font_psf_start;
    const void *end = _binary_terminal_font_psf_end;
    size_t sz = (size_t)((const char *)end - (const char *)start);
    const psf2_t *psf = NULL;
    if (!term_font_validate(start, sz, &psf))
        return false;
    return term_font_from_psf2(psf, out);
}
#endif

const term_font_t *term_font_for_scale(uint32_t scale_pct)
{
    static const uint16_t k_scale_px[WM_SCALE_COUNT] = { 16u, 20u, 24u, 32u };

    uint32_t idx = wm_scale_index(scale_pct);
    if (idx >= WM_SCALE_COUNT)
        idx = 0u;

    if (!g_scale_init[idx]) {
        g_scale_init[idx] = true;
        if (init_ttf_font_for_px(k_scale_px[idx], &g_scale_cache[idx])) {
            g_scale_valid[idx] = true;
        }
#if CONFIG_TERM_EMBED_FALLBACK
        else if (init_embedded_psf2_fallback(&g_scale_cache[idx])) {
            g_scale_valid[idx] = true;
        }
#endif
        else {
            g_scale_valid[idx] = false;
        }
    }

    if (g_scale_valid[idx])
        return &g_scale_cache[idx];
    if (idx != 0u)
        return term_font_for_scale(WM_SCALE_PCT_100);
    return NULL;
}

void term_font_reset_cache_for_test(void)
{
    memset(g_scale_cache, 0, sizeof(g_scale_cache));
    memset(g_scale_init, 0, sizeof(g_scale_init));
    memset(g_scale_valid, 0, sizeof(g_scale_valid));
}
