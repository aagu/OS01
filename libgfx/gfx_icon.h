/*
 * libgfx/gfx_icon.h — 22-Icon Material Symbols Outlined Vector Icon API (ICON-1)
 *
 * Renders Material Symbols Outlined glyphs from disk icons.ttf via FreeType2
 * (GFX_FONT_FAMILY_ICONS) with hinting and LRU-cached A8 coverage at any
 * logical/HiDPI pixel size. Zero embedded bitmap .rodata.
 */

#ifndef _LIBGFX_GFX_ICON_H
#define _LIBGFX_GFX_ICON_H

#include <stdbool.h>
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
    GFX_ICON_MENU,
    GFX_ICON_ARROW_BACK,
    GFX_ICON_ARROW_UP,
    GFX_ICON_MORE_VERT,
    GFX_ICON_COUNT
} gfx_icon_id_t;

void gfx_draw_icon(gfx_surface_t *s, gfx_icon_id_t id,
                   int32_t x, int32_t y, int32_t size_px, uint32_t tint_argb);

const uint8_t *gfx_icon_get_mask(gfx_icon_id_t id, int32_t size_px, int32_t *out_dim);

size_t gfx_icon_atlas_bytes(void);

uint32_t gfx_icon_codepoint(gfx_icon_id_t id);

/* Resolve an icon name (e.g. "monitor", "arrow_back") to a glyph ID.
 * Returns false for NULL/empty/unknown names and leaves *out untouched. */
bool gfx_icon_from_name(const char *name, gfx_icon_id_t *out);

uint32_t gfx_icon_glyph_count(void);

#ifdef __cplusplus
}
#endif

#endif /* _LIBGFX_GFX_ICON_H */
