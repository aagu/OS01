#ifndef OS01_TERMINAL_FONTS_H
#define OS01_TERMINAL_FONTS_H

#include <stdint.h>
#include "terminal_render.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Return the validated embedded PSF2 font for the requested scale percentage
 * (100 -> 8x16, 125 -> 10x20, 150 -> 12x24, 200 -> 16x32).
 * Falls back to the 100% (8x16) font for unrecognized values, or NULL if
 * embedded font validation fails.
 */
const psf2_t *term_font_for_scale(uint32_t scale_pct);

#ifdef __cplusplus
}
#endif

#endif /* OS01_TERMINAL_FONTS_H */
