#include "terminal_wm_theme.h"

#include <stdio.h>
#include <string.h>

static uint32_t strip_alpha(uint32_t argb)
{
    return argb & 0x00FFFFFFu;
}

bool term_wm_theme_parse_seed(const char *name, ui_seed_t *out)
{
    return ui_theme_parse_seed(name, out);
}

const char *term_wm_theme_seed_name(ui_seed_t seed)
{
    return ui_theme_seed_name(seed);
}

void term_wm_theme_resolve(ui_seed_t seed, int dark, term_wm_theme_t *out)
{
    if (!out) return;
    uint32_t idx = ((uint32_t)seed < (uint32_t)UI_SEED_COUNT)
                   ? (uint32_t)seed : (uint32_t)UI_SEED_SAGE;
    int is_dark = dark ? 1 : 0;
    const ui_color_scheme_t *s = ui_theme_palette_get((ui_seed_t)idx, is_dark);

    out->seed = (ui_seed_t)idx;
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
