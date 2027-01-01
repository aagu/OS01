/*
 * libgfx/gfx_icon.c — Material Symbols Outlined Vector Icon Renderer (ICON-1)
 *
 * PIE-clean flat codepoint table mapping gfx_icon_id_t -> Material Symbols
 * Outlined Unicode PUA codepoints in icons.ttf, rendered via libgfx's
 * FreeType2 vector font engine (GFX_FONT_FAMILY_ICONS) with LRU A8 caching.
 */

#include "gfx_icon.h"
#include "gfx_font.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

static const uint32_t s_icon_codepoints[GFX_ICON_COUNT] = {
    [GFX_ICON_TERMINAL]   = 0xEB8Eu, /* terminal */
    [GFX_ICON_MONITOR]    = 0xEAA2u, /* monitor_heart */
    [GFX_ICON_FILES]      = 0xE2C7u, /* folder */
    [GFX_ICON_PACKAGES]   = 0xE1A1u, /* inventory_2 */
    [GFX_ICON_SETTINGS]   = 0xE8B8u, /* settings */
    [GFX_ICON_APPS]       = 0xE5C3u, /* apps */
    [GFX_ICON_OVERVIEW]   = 0xE53Bu, /* layers */
    [GFX_ICON_SPLIT]      = 0xE949u, /* vertical_split */
    [GFX_ICON_WIFI]       = 0xE63Eu, /* wifi */
    [GFX_ICON_SSH]        = 0xE899u, /* lock */
    [GFX_ICON_USB]        = 0xE1E0u, /* usb */
    [GFX_ICON_SUN]        = 0xE518u, /* light_mode */
    [GFX_ICON_MOON]       = 0xE51Cu, /* dark_mode */
    [GFX_ICON_BRIGHTNESS] = 0xE3ABu, /* brightness_6 */
    [GFX_ICON_VOLUME]     = 0xE050u, /* volume_up */
    [GFX_ICON_SEARCH]     = 0xEF7Au, /* search */
    [GFX_ICON_CLOSE]      = 0xE5CDu, /* close */
    [GFX_ICON_MINIMIZE]   = 0xE931u, /* minimize */
    [GFX_ICON_MAXIMIZE]   = 0xE3C6u, /* crop_square */
    [GFX_ICON_RESTORE]    = 0xE3E0u, /* filter_none */
    [GFX_ICON_POWER]      = 0xF8C7u, /* power_settings_new */
    [GFX_ICON_EDITOR]     = 0xF097u, /* edit */
    [GFX_ICON_MENU]       = 0xE5D2u, /* menu */
    [GFX_ICON_ARROW_BACK] = 0xE5C4u, /* arrow_back */
    [GFX_ICON_ARROW_UP]   = 0xE5D8u, /* arrow_upward */
    [GFX_ICON_MORE_VERT]  = 0xE5D4u, /* more_vert */
};

uint32_t gfx_icon_codepoint(gfx_icon_id_t id)
{
    if ((int)id < 0 || (int)id >= GFX_ICON_COUNT) {
        return 0u;
    }
    return s_icon_codepoints[id];
}

static const struct {
    const char *name;
    gfx_icon_id_t id;
} s_icon_names[] = {
    { "terminal",    GFX_ICON_TERMINAL },
    { "monitor",     GFX_ICON_MONITOR },
    { "files",       GFX_ICON_FILES },
    { "packages",    GFX_ICON_PACKAGES },
    { "settings",    GFX_ICON_SETTINGS },
    { "apps",        GFX_ICON_APPS },
    { "overview",    GFX_ICON_OVERVIEW },
    { "split",       GFX_ICON_SPLIT },
    { "wifi",        GFX_ICON_WIFI },
    { "ssh",         GFX_ICON_SSH },
    { "usb",         GFX_ICON_USB },
    { "sun",         GFX_ICON_SUN },
    { "moon",        GFX_ICON_MOON },
    { "brightness",  GFX_ICON_BRIGHTNESS },
    { "volume",      GFX_ICON_VOLUME },
    { "search",      GFX_ICON_SEARCH },
    { "close",       GFX_ICON_CLOSE },
    { "minimize",    GFX_ICON_MINIMIZE },
    { "maximize",    GFX_ICON_MAXIMIZE },
    { "restore",     GFX_ICON_RESTORE },
    { "power",       GFX_ICON_POWER },
    { "editor",      GFX_ICON_EDITOR },
    { "menu",        GFX_ICON_MENU },
    { "arrow_back",  GFX_ICON_ARROW_BACK },
    { "arrow_up",    GFX_ICON_ARROW_UP },
    { "more_vert",   GFX_ICON_MORE_VERT },
};

bool gfx_icon_from_name(const char *name, gfx_icon_id_t *out)
{
    if (!name || name[0] == '\0' || !out) {
        return false;
    }
    char norm[32];
    size_t len = strlen(name);
    if (len >= sizeof(norm)) {
        return false;
    }
    for (size_t i = 0; i <= len; i++) {
        norm[i] = (name[i] == '-') ? '_' : name[i];
    }
    for (size_t i = 0; i < sizeof(s_icon_names) / sizeof(s_icon_names[0]); i++) {
        if (strcmp(norm, s_icon_names[i].name) == 0) {
            *out = s_icon_names[i].id;
            return true;
        }
    }
    return false;
}

uint32_t gfx_icon_glyph_count(void)
{
    gfx_font_face_t *face = gfx_font_default(GFX_FONT_FAMILY_ICONS);
    return face ? gfx_font_face_glyph_count(face) : 0u;
}

const uint8_t *gfx_icon_get_mask(gfx_icon_id_t id, int32_t size_px, int32_t *out_dim)
{
    (void)id;
    (void)size_px;
    if (out_dim) {
        *out_dim = 0;
    }
    return NULL;
}

size_t gfx_icon_atlas_bytes(void)
{
    return 0u;
}

void gfx_draw_icon(gfx_surface_t *s, gfx_icon_id_t id,
                   int32_t x, int32_t y, int32_t size_px, uint32_t tint_argb)
{
    if (!s || !s->pixels || size_px <= 0 || s->clip.w <= 0 || s->clip.h <= 0) {
        return;
    }
    uint8_t tint_a = (uint8_t)((tint_argb >> 24) & 0xFFu);
    if (tint_a == 0u) {
        return;
    }
    uint32_t cp = gfx_icon_codepoint(id);
    if (cp == 0u) {
        return;
    }

    gfx_font_face_t *face = gfx_font_default(GFX_FONT_FAMILY_ICONS);
    if (!face) {
        return;
    }

    int32_t px_clamped = size_px;
    if (px_clamped > (int32_t)GFX_FONT_MAX_PIXEL_HEIGHT) {
        px_clamped = (int32_t)GFX_FONT_MAX_PIXEL_HEIGHT;
    }

    gfx_glyph_view_t gv;
    if (!gfx_font_get_glyph(face, (uint16_t)px_clamped, cp, &gv) ||
        !gv.bitmap || gv.width == 0u || gv.height == 0u) {
        return;
    }

    int32_t clamp_pad = (size_px - px_clamped) / 2;
    int32_t adv_pad = (gv.advance > 0u && (int32_t)gv.advance < px_clamped)
        ? (px_clamped - (int32_t)gv.advance) / 2
        : 0;
    int32_t gx = x + clamp_pad + adv_pad + (int32_t)gv.bearing_x;
    int32_t gy = y + clamp_pad + px_clamped - (int32_t)gv.bearing_y;

    int32_t x0 = gx;
    int32_t y0 = gy;
    int32_t x1 = gx + (int32_t)gv.width;
    int32_t y1 = gy + (int32_t)gv.height;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > s->width) x1 = s->width;
    if (y1 > s->height) y1 = s->height;
    if (x0 < s->clip.x) x0 = s->clip.x;
    if (y0 < s->clip.y) y0 = s->clip.y;
    if (x1 > s->clip.x + s->clip.w) x1 = s->clip.x + s->clip.w;
    if (y1 > s->clip.y + s->clip.h) y1 = s->clip.y + s->clip.h;
    if (x0 >= x1 || y0 >= y1) {
        return;
    }

    uint32_t rgb = tint_argb & 0x00FFFFFFu;
    for (int32_t py = y0; py < y1; py++) {
        const uint8_t *src_row = &gv.bitmap[(size_t)(py - gy) * (size_t)gv.width];
        uint32_t *dst_row = &s->pixels[(size_t)py * (size_t)s->stride_px];
        for (int32_t px = x0; px < x1; px++) {
            uint8_t ma = src_row[px - gx];
            if (ma == 0u) {
                continue;
            }
            uint8_t a = (tint_a == 255u)
                ? ma
                : (uint8_t)(((uint32_t)ma * (uint32_t)tint_a + 127u) / 255u);
            if (s->clip.radius_px > 0) {
                uint8_t ca = gfx_clip_alpha_at(&s->clip, px, py);
                if (ca == 0u) continue;
                if (ca < 255u) {
                    a = (uint8_t)(((uint32_t)a * (uint32_t)ca + 127u) / 255u);
                }
            }
            if (a > 0u) {
                dst_row[px] = gfx_blend_straight_alpha(dst_row[px], rgb, a);
            }
        }
    }
}
