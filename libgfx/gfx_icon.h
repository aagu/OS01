/*
 * libgfx/gfx_icon.h — 22-Icon Material Symbols Alpha Mask Atlas API (GUI-6A)
 *
 * Pure C11 integer-only tinted icon blitting with automatic 16x16 / 24x24
 * selection and integer HiDPI scaling.
 */

#ifndef _LIBGFX_GFX_ICON_H
#define _LIBGFX_GFX_ICON_H

#include <stddef.h>
#include <stdint.h>

#include "gfx_m3.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    GFX_ICON_TERMINAL = 0,
    GFX_ICON_MONITOR,
    GFX_ICON_FILES,
    GFX_ICON_PACKAGES,
    GFX_ICON_SETTINGS,
    GFX_ICON_APPS,
    GFX_ICON_OVERVIEW,
    GFX_ICON_SPLIT,
    GFX_ICON_WIFI,
    GFX_ICON_SSH,
    GFX_ICON_USB,
    GFX_ICON_SUN,
    GFX_ICON_MOON,
    GFX_ICON_BRIGHTNESS,
    GFX_ICON_VOLUME,
    GFX_ICON_SEARCH,
    GFX_ICON_CLOSE,
    GFX_ICON_MINIMIZE,
    GFX_ICON_MAXIMIZE,
    GFX_ICON_RESTORE,
    GFX_ICON_POWER,
    GFX_ICON_EDITOR,
    GFX_ICON_COUNT
} gfx_icon_id_t;

/* Draw icon `id` tinted with `tint_argb` at (x, y) scaled to size_px x size_px.
 * Respects gfx_surface_t clip (including rounded clip). */
void gfx_draw_icon(gfx_surface_t *s, gfx_icon_id_t id,
                   int32_t x, int32_t y, int32_t size_px, uint32_t tint_argb);

/* Raw alpha mask pointer (16x16 if size_px <= 18 else 24x24). Returns NULL if invalid. */
const uint8_t *gfx_icon_get_mask(gfx_icon_id_t id, int32_t size_px, int32_t *out_dim);

/* Static atlas byte footprint (18,304 bytes). */
size_t gfx_icon_atlas_bytes(void);

#ifdef __cplusplus
}
#endif

#endif /* _LIBGFX_GFX_ICON_H */
