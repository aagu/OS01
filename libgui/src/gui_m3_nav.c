/*
 * libgui/src/gui_m3_nav.c — Material 3 Navigation & Container Widgets
 *
 * Implements:
 *   - NavigationRail (desktop vertical sidebar, 56x32dp active pill)
 *   - NavigationBar (horizontal bar, 64x32dp active pill)
 *   - SearchBar (pill search field with leading icon)
 *   - Card (Elevated with L1 shadow, Filled, Outlined; 16dp radius)
 */

#include <gui/gui_m3_widgets.h>

#include <stddef.h>
#include <stdint.h>

/* ── 5. NavigationRail ──────────────────────────────────────────── */

void gui_m3_nav_rail_draw(gfx_surface_t *s, const gui_m3_theme_t *t,
                          const gui_m3_nav_rail_t *rail)
{
    if (!s || !t || !rail || rail->w <= 0 || rail->h <= 0) {
        return;
    }
    const gfx_color_scheme_t *c = &t->scheme;
    gfx_m3_fill_rect(s, rail->x, rail->y, rail->w, rail->h, c->surface_container_low);

    int32_t count = rail->count > GUI_M3_NAV_MAX_ITEMS ? GUI_M3_NAV_MAX_ITEMS : rail->count;
    int32_t item_h = gui_dp_to_px(56, t->scale_pct);
    int32_t pill_w = gui_dp_to_px(56, t->scale_pct);
    int32_t pill_h = gui_dp_to_px(32, t->scale_pct);
    int32_t icon_sz = gui_dp_to_px(22, t->scale_pct);
    int32_t top_pad = gui_dp_to_px(12, t->scale_pct);

    if (pill_w > rail->w - 8) pill_w = rail->w - 8;

    for (int32_t i = 0; i < count; i++) {
        int32_t iy = rail->y + top_pad + i * item_h;
        int32_t px = rail->x + (rail->w - pill_w) / 2;
        int selected = (i == rail->selected_index);
        int hovered = (i == rail->hovered_index);

        if (selected) {
            gfx_m3_fill_rrect(s, px, iy, pill_w, pill_h, GFX_RADIUS_PILL, c->secondary_container);
        }
        uint32_t fg = selected ? c->on_secondary_container : c->on_surface_variant;
        if (hovered) {
            gfx_m3_draw_state_layer(s, px, iy, pill_w, pill_h, GFX_RADIUS_PILL,
                                    fg, GFX_STATE_ALPHA_HOVER);
        }
        if (rail->items[i].icon < GFX_ICON_COUNT) {
            gfx_draw_icon(s, rail->items[i].icon,
                          px + (pill_w - icon_sz) / 2,
                          iy + (pill_h - icon_sz) / 2,
                          icon_sz, fg);
        }
        if (rail->items[i].label && rail->items[i].label[0]) {
            int32_t tw = gfx_cjk_measure_text(rail->items[i].label, t->scale_pct);
            gfx_cjk_draw_text(s, rail->items[i].label,
                              rail->x + (rail->w - tw) / 2,
                              iy + pill_h + gui_dp_to_px(4, t->scale_pct),
                              t->scale_pct, selected ? c->on_surface : c->on_surface_variant);
        }
    }
}

int32_t gui_m3_nav_rail_hit(const gui_m3_nav_rail_t *rail, const gui_m3_theme_t *t,
                            int32_t px, int32_t py)
{
    if (!rail || !t || rail->count <= 0) {
        return -1;
    }
    if (!gui_m3_rect_contains(rail->x, rail->y, rail->w, rail->h, px, py)) {
        return -1;
    }
    int32_t top_pad = gui_dp_to_px(12, t->scale_pct);
    int32_t item_h = gui_dp_to_px(56, t->scale_pct);
    if (py < rail->y + top_pad || item_h <= 0) {
        return -1;
    }
    int32_t idx = (py - (rail->y + top_pad)) / item_h;
    int32_t count = rail->count > GUI_M3_NAV_MAX_ITEMS ? GUI_M3_NAV_MAX_ITEMS : rail->count;
    return (idx >= 0 && idx < count) ? idx : -1;
}

int32_t gui_m3_nav_rail_step(gui_m3_nav_rail_t *rail, int32_t delta)
{
    if (!rail || rail->count <= 0) {
        return -1;
    }
    int32_t count = rail->count > GUI_M3_NAV_MAX_ITEMS ? GUI_M3_NAV_MAX_ITEMS : rail->count;
    int32_t next = (rail->selected_index + delta) % count;
    if (next < 0) next += count;
    rail->selected_index = next;
    return next;
}

/* ── 6. NavigationBar ───────────────────────────────────────────── */

void gui_m3_nav_bar_draw(gfx_surface_t *s, const gui_m3_theme_t *t,
                         const gui_m3_nav_bar_t *bar)
{
    if (!s || !t || !bar || bar->w <= 0 || bar->h <= 0 || bar->count <= 0) {
        return;
    }
    const gfx_color_scheme_t *c = &t->scheme;
    gfx_m3_fill_rect(s, bar->x, bar->y, bar->w, bar->h, c->surface_container);

    int32_t count = bar->count > GUI_M3_NAV_MAX_ITEMS ? GUI_M3_NAV_MAX_ITEMS : bar->count;
    int32_t cell_w = bar->w / count;
    int32_t pill_w = gui_dp_to_px(64, t->scale_pct);
    int32_t pill_h = gui_dp_to_px(32, t->scale_pct);
    int32_t icon_sz = gui_dp_to_px(22, t->scale_pct);
    int32_t top_pad = gui_dp_to_px(8, t->scale_pct);

    if (pill_w > cell_w - 8) pill_w = cell_w - 8;

    for (int32_t i = 0; i < count; i++) {
        int32_t cx = bar->x + i * cell_w;
        int32_t px = cx + (cell_w - pill_w) / 2;
        int32_t py = bar->y + top_pad;
        int selected = (i == bar->selected_index);
        int hovered = (i == bar->hovered_index);

        if (selected) {
            gfx_m3_fill_rrect(s, px, py, pill_w, pill_h, GFX_RADIUS_PILL, c->secondary_container);
        }
        uint32_t fg = selected ? c->on_secondary_container : c->on_surface_variant;
        if (hovered) {
            gfx_m3_draw_state_layer(s, px, py, pill_w, pill_h, GFX_RADIUS_PILL,
                                    fg, GFX_STATE_ALPHA_HOVER);
        }
        if (bar->items[i].icon < GFX_ICON_COUNT) {
            gfx_draw_icon(s, bar->items[i].icon,
                          px + (pill_w - icon_sz) / 2,
                          py + (pill_h - icon_sz) / 2,
                          icon_sz, fg);
        }
        if (bar->items[i].label && bar->items[i].label[0]) {
            int32_t tw = gfx_cjk_measure_text(bar->items[i].label, t->scale_pct);
            gfx_cjk_draw_text(s, bar->items[i].label,
                              cx + (cell_w - tw) / 2,
                              py + pill_h + gui_dp_to_px(4, t->scale_pct),
                              t->scale_pct, selected ? c->on_surface : c->on_surface_variant);
        }
    }
}

int32_t gui_m3_nav_bar_hit(const gui_m3_nav_bar_t *bar, int32_t px, int32_t py)
{
    if (!bar || bar->count <= 0) {
        return -1;
    }
    if (!gui_m3_rect_contains(bar->x, bar->y, bar->w, bar->h, px, py)) {
        return -1;
    }
    int32_t count = bar->count > GUI_M3_NAV_MAX_ITEMS ? GUI_M3_NAV_MAX_ITEMS : bar->count;
    int32_t cell_w = bar->w / count;
    if (cell_w <= 0) {
        return 0;
    }
    int32_t idx = (px - bar->x) / cell_w;
    return (idx >= 0 && idx < count) ? idx : count - 1;
}

int32_t gui_m3_nav_bar_step(gui_m3_nav_bar_t *bar, int32_t delta)
{
    if (!bar || bar->count <= 0) {
        return -1;
    }
    int32_t count = bar->count > GUI_M3_NAV_MAX_ITEMS ? GUI_M3_NAV_MAX_ITEMS : bar->count;
    int32_t next = (bar->selected_index + delta) % count;
    if (next < 0) next += count;
    bar->selected_index = next;
    return next;
}

/* ── 7. SearchBar ───────────────────────────────────────────────── */

void gui_m3_search_bar_draw(gfx_surface_t *s, const gui_m3_theme_t *t,
                            const gui_m3_search_bar_t *sb)
{
    if (!s || !t || !sb || sb->w <= 0 || sb->h <= 0) {
        return;
    }
    const gfx_color_scheme_t *c = &t->scheme;
    gfx_m3_fill_rrect(s, sb->x, sb->y, sb->w, sb->h, GFX_RADIUS_PILL, c->surface_container_high);
    gui_m3_draw_state_layer(s, t, sb->x, sb->y, sb->w, sb->h, GFX_RADIUS_PILL,
                            c->on_surface, sb->state);

    int32_t pad = gui_dp_to_px(16, t->scale_pct);
    int32_t icon_sz = gui_dp_to_px(20, t->scale_pct);
    int32_t text_h = gui_dp_to_px(16, t->scale_pct);
    gfx_draw_icon(s, GFX_ICON_SEARCH,
                  sb->x + pad, sb->y + (sb->h - icon_sz) / 2,
                  icon_sz, c->on_surface_variant);

    const char *text = (sb->query && sb->query[0]) ? sb->query : sb->placeholder;
    uint32_t text_col = (sb->query && sb->query[0]) ? c->on_surface : c->on_surface_variant;
    if (text && text[0]) {
        gfx_cjk_draw_text(s, text,
                          sb->x + pad + icon_sz + gui_dp_to_px(12, t->scale_pct),
                          sb->y + (sb->h - text_h) / 2,
                          t->scale_pct, text_col);
    }
}

/* ── 8. Card ────────────────────────────────────────────────────── */

void gui_m3_card_draw(gfx_surface_t *s, const gui_m3_theme_t *t,
                      const gui_m3_card_t *card)
{
    if (!s || !t || !card || card->w <= 0 || card->h <= 0) {
        return;
    }
    const gfx_color_scheme_t *c = &t->scheme;
    int32_t r = gui_dp_to_px(GFX_RADIUS_CARD, t->scale_pct);

    switch (card->variant) {
    case GUI_M3_CARD_ELEVATED:
        gfx_m3_draw_shadow(s, card->x, card->y, card->w, card->h, r,
                           GFX_ELEVATION_1, t->dark_mode);
        gfx_m3_fill_rrect(s, card->x, card->y, card->w, card->h, r,
                          c->surface_container_low);
        break;
    case GUI_M3_CARD_OUTLINED:
        gfx_m3_fill_rrect(s, card->x, card->y, card->w, card->h, r, c->surface);
        gfx_m3_stroke_rrect(s, card->x, card->y, card->w, card->h, r,
                            gui_hairline_px(t->scale_pct), c->outline_variant);
        break;
    case GUI_M3_CARD_FILLED:
    default:
        gfx_m3_fill_rrect(s, card->x, card->y, card->w, card->h, r,
                          c->surface_container_highest);
        break;
    }

    gui_m3_draw_state_layer(s, t, card->x, card->y, card->w, card->h, r,
                            c->on_surface, card->state);

    int32_t pad = gui_dp_to_px(16, t->scale_pct);
    int32_t ty = card->y + pad;
    if (card->title && card->title[0]) {
        gfx_cjk_draw_text(s, card->title, card->x + pad, ty, t->scale_pct, c->on_surface);
        ty += gui_dp_to_px(22, t->scale_pct);
    }
    if (card->subtitle && card->subtitle[0]) {
        gfx_cjk_draw_text(s, card->subtitle, card->x + pad, ty, t->scale_pct, c->on_surface_variant);
    }
}
