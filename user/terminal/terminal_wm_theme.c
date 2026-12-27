#include "terminal_wm_theme.h"

#include <stdio.h>
#include <string.h>

static uint32_t strip_alpha(uint32_t argb)
{
    return argb & 0x00FFFFFFu;
}

bool term_wm_theme_parse_seed(const char *name, gfx_seed_t *out)
{
    if (!name || !out) return false;
    if (strcmp(name, "sage") == 0) {
        *out = GFX_SEED_SAGE;
        return true;
    }
    if (strcmp(name, "slate") == 0) {
        *out = GFX_SEED_SLATE;
        return true;
    }
    if (strcmp(name, "orchid") == 0) {
        *out = GFX_SEED_ORCHID;
        return true;
    }
    if (strcmp(name, "clay") == 0) {
        *out = GFX_SEED_CLAY;
        return true;
    }
    return false;
}

const char *term_wm_theme_seed_name(gfx_seed_t seed)
{
    switch (seed) {
    case GFX_SEED_SLATE:  return "slate";
    case GFX_SEED_ORCHID: return "orchid";
    case GFX_SEED_CLAY:   return "clay";
    case GFX_SEED_SAGE:
    default:              return "sage";
    }
}

void term_wm_theme_resolve(gfx_seed_t seed, int dark, term_wm_theme_t *out)
{
    if (!out) return;
    uint32_t idx = ((uint32_t)seed < (uint32_t)GFX_SEED_COUNT)
                   ? (uint32_t)seed : (uint32_t)GFX_SEED_SAGE;
    int is_dark = dark ? 1 : 0;
    const gfx_color_scheme_t *s = gfx_palette_get((gfx_seed_t)idx, is_dark);

    out->seed = (gfx_seed_t)idx;
    out->dark = is_dark;
    out->fg = strip_alpha(s->on_surface);
    out->bg = strip_alpha(is_dark ? s->surface_container_low : s->surface);
    out->cursor_fg = strip_alpha(s->primary);
    out->cursor_unfocused_fg = strip_alpha(s->outline);
    out->selection_fg = strip_alpha(s->on_primary_container);
    out->selection_bg = strip_alpha(s->primary_container);
    out->sb_track = strip_alpha(s->surface_container);
    out->sb_thumb = strip_alpha(s->outline_variant);
    out->sb_thumb_active = strip_alpha(s->primary);
}

void term_wm_format_title(const char *explicit_title, uint32_t instance,
                          char *out, size_t cap)
{
    if (!out || cap == 0u) return;
    if (explicit_title && explicit_title[0] != '\0') {
        snprintf(out, cap, "%s", explicit_title);
    } else if (instance > 0u) {
        snprintf(out, cap, "Terminal #%u", (unsigned)instance);
    } else {
        snprintf(out, cap, "Terminal");
    }
}
