#include "terminal_fonts.h"

#include <stddef.h>
#include <wm/wm_scale.h>

extern char _binary_terminal_font_psf_start[];
extern char _binary_terminal_font_psf_end[];

extern char _binary_terminal_font_10x20_psf_start[];
extern char _binary_terminal_font_10x20_psf_end[];

extern char _binary_terminal_font_12x24_psf_start[];
extern char _binary_terminal_font_12x24_psf_end[];

extern char _binary_terminal_font_16x32_psf_start[];
extern char _binary_terminal_font_16x32_psf_end[];

const psf2_t *term_font_for_scale(uint32_t scale_pct)
{
    static const psf2_t *cache[WM_SCALE_COUNT];
    static bool initialized[WM_SCALE_COUNT];

    uint32_t idx = wm_scale_index(scale_pct);
    if (idx >= WM_SCALE_COUNT) {
        idx = 0u;
    }

    if (!initialized[idx]) {
        const void *start = NULL;
        const void *end = NULL;
        switch (idx) {
        case 1u:
            start = _binary_terminal_font_10x20_psf_start;
            end = _binary_terminal_font_10x20_psf_end;
            break;
        case 2u:
            start = _binary_terminal_font_12x24_psf_start;
            end = _binary_terminal_font_12x24_psf_end;
            break;
        case 3u:
            start = _binary_terminal_font_16x32_psf_start;
            end = _binary_terminal_font_16x32_psf_end;
            break;
        default:
            start = _binary_terminal_font_psf_start;
            end = _binary_terminal_font_psf_end;
            break;
        }
        size_t sz = (size_t)((const char *)end - (const char *)start);
        const psf2_t *font = NULL;
        if (term_font_validate(start, sz, &font)) {
            cache[idx] = font;
        }
        initialized[idx] = true;
    }

    if (cache[idx]) {
        return cache[idx];
    }
    if (idx != 0u) {
        return term_font_for_scale(WM_SCALE_PCT_100);
    }
    return NULL;
}
