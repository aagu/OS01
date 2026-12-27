/*
 * libgui/src/gui_m3_buttons.c — Material 3 Theme Helpers + Button Family
 *
 * Implements:
 *   - gui_m3_theme_init / set_palette / set_scale / set_high_contrast
 *   - gui_m3_draw_state_layer (Hover 8%, Focus 10%, Pressed 12%, optional focus ring)
 *   - IconButton, Button, Chip, SegmentedButton
 */

#include <gui/gui_m3_widgets.h>

#include <stddef.h>
#include <stdint.h>

static uint32_t with_alpha(uint32_t argb, uint8_t a)
{
    return ((uint32_t)a << 24) | (argb & 0x00FFFFFFu);
}

void gui_m3_theme_init(gui_m3_theme_t *t, gfx_seed_t seed,
                       int dark_mode, uint32_t scale_pct)
{
    if (!t) {
        return;
    }
    t->seed = (seed >= 0 && seed < GFX_SEED_COUNT) ? seed : GFX_SEED_SAGE;
    t->dark_mode = dark_mode ? 1 : 0;
    t->scale_pct = gui_clamp_scale_pct(scale_pct);
    t->focus_ring_dp = GFX_FOCUS_RING_DP_DEFAULT;
    t->scheme = *gfx_palette_get(t->seed, t->dark_mode);
}

void gui_m3_theme_set_palette(gui_m3_theme_t *t, gfx_seed_t seed, int dark_mode)
{
    if (!t) {
        return;
    }
    t->seed = (seed >= 0 && seed < GFX_SEED_COUNT) ? seed : GFX_SEED_SAGE;
    t->dark_mode = dark_mode ? 1 : 0;
    t->scheme = *gfx_palette_get(t->seed, t->dark_mode);
}

void gui_m3_theme_set_scale(gui_m3_theme_t *t, uint32_t scale_pct)
{
    if (!t) {
        return;
    }
    t->scale_pct = gui_clamp_scale_pct(scale_pct);
}

void gui_m3_theme_set_high_contrast(gui_m3_theme_t *t, int enabled)
{
    if (!t) {
        return;
    }
    t->focus_ring_dp = enabled ? GFX_FOCUS_RING_DP_HIGH_CONTRAST
                               : GFX_FOCUS_RING_DP_DEFAULT;
}

void gui_m3_draw_state_layer(gfx_surface_t *s, const gui_m3_theme_t *t,
                             int32_t x, int32_t y, int32_t w, int32_t h,
                             int32_t radius_px, uint32_t content_argb,
                             uint32_t state_flags)
{
    if (!s || !t || (state_flags & GUI_M3_STATE_DISABLED)) {
        return;
    }
    uint8_t alpha = 0u;
    if (state_flags & GUI_M3_STATE_PRESSED) {
        alpha = GFX_STATE_ALPHA_PRESSED;
    } else if (state_flags & GUI_M3_STATE_FOCUSED) {
        alpha = GFX_STATE_ALPHA_FOCUS;
    } else if (state_flags & GUI_M3_STATE_HOVERED) {
        alpha = GFX_STATE_ALPHA_HOVER;
    }
    if (alpha > 0u) {
        gfx_m3_draw_state_layer(s, x, y, w, h, radius_px, content_argb, alpha);
    }
    if ((state_flags & GUI_M3_STATE_FOCUSED) && t->focus_ring_dp > 0) {
        int32_t ring = gui_dp_to_px(t->focus_ring_dp, t->scale_pct);
        if (ring < 1) ring = 1;
        gfx_m3_stroke_rrect(s, x - ring, y - ring,
                            w + ring * 2, h + ring * 2,
                            radius_px + ring, ring, t->scheme.primary);
    }
}

/* ── 1. IconButton ──────────────────────────────────────────────── */

void gui_m3_icon_button_draw(gfx_surface_t *s, const gui_m3_theme_t *t,
                             const gui_m3_icon_button_t *b)
{
    if (!s || !t || !b || b->w <= 0 || b->h <= 0) {
        return;
    }
    const gfx_color_scheme_t *c = &t->scheme;
    int disabled = (b->state & GUI_M3_STATE_DISABLED) != 0u;
    int selected = (b->state & GUI_M3_STATE_SELECTED) != 0u;
    uint32_t bg = 0u;
    uint32_t fg = c->on_surface_variant;
    int has_border = 0;

    switch (b->variant) {
    case GUI_M3_ICON_BTN_FILLED:
        bg = disabled ? with_alpha(c->on_surface, GFX_STATE_ALPHA_DISABLED_CONTAINER)
                      : (selected ? c->primary : c->surface_container_highest);
        fg = disabled ? with_alpha(c->on_surface, GFX_STATE_ALPHA_DISABLED_CONTENT)
                      : (selected ? c->on_primary : c->primary);
        break;
    case GUI_M3_ICON_BTN_TONAL:
        bg = disabled ? with_alpha(c->on_surface, GFX_STATE_ALPHA_DISABLED_CONTAINER)
                      : (selected ? c->secondary_container : c->surface_container_high);
        fg = disabled ? with_alpha(c->on_surface, GFX_STATE_ALPHA_DISABLED_CONTENT)
                      : (selected ? c->on_secondary_container : c->on_surface_variant);
        break;
    case GUI_M3_ICON_BTN_OUTLINED:
        has_border = 1;
        bg = selected ? c->on_surface : 0u;
        fg = disabled ? with_alpha(c->on_surface, GFX_STATE_ALPHA_DISABLED_CONTENT)
                      : (selected ? c->surface : c->on_surface_variant);
        break;
    case GUI_M3_ICON_BTN_STANDARD:
    default:
        bg = 0u;
        fg = disabled ? with_alpha(c->on_surface, GFX_STATE_ALPHA_DISABLED_CONTENT)
                      : (selected ? c->primary : c->on_surface_variant);
        break;
    }

    if (bg != 0u) {
        gfx_m3_fill_rrect(s, b->x, b->y, b->w, b->h, GFX_RADIUS_PILL, bg);
    }
    if (has_border) {
        uint32_t border = disabled ? with_alpha(c->on_surface, GFX_STATE_ALPHA_DISABLED_CONTAINER)
                                   : c->outline;
        gfx_m3_stroke_rrect(s, b->x, b->y, b->w, b->h, GFX_RADIUS_PILL,
                            gui_hairline_px(t->scale_pct), border);
    }

    gui_m3_draw_state_layer(s, t, b->x, b->y, b->w, b->h, GFX_RADIUS_PILL, fg, b->state);

    int32_t icon_sz = gui_dp_to_px(20, t->scale_pct);
    if (icon_sz > b->w - 4) icon_sz = b->w - 4;
    if (icon_sz > b->h - 4) icon_sz = b->h - 4;
    if (icon_sz > 0 && b->icon < GFX_ICON_COUNT) {
        int32_t ix = b->x + (b->w - icon_sz) / 2;
        int32_t iy = b->y + (b->h - icon_sz) / 2;
        gfx_draw_icon(s, b->icon, ix, iy, icon_sz, fg);
    }
}

int gui_m3_icon_button_hit(const gui_m3_icon_button_t *b, int32_t px, int32_t py)
{
    if (!b || (b->state & GUI_M3_STATE_DISABLED)) {
        return 0;
    }
    return gui_m3_rect_contains(b->x, b->y, b->w, b->h, px, py);
}

/* ── 2. Button ──────────────────────────────────────────────────── */

void gui_m3_button_draw(gfx_surface_t *s, const gui_m3_theme_t *t,
                        const gui_m3_button_t *b)
{
    if (!s || !t || !b || b->w <= 0 || b->h <= 0) {
        return;
    }
    const gfx_color_scheme_t *c = &t->scheme;
    int disabled = (b->state & GUI_M3_STATE_DISABLED) != 0u;
    uint32_t bg = 0u;
    uint32_t fg = c->primary;
    int has_border = 0;

    switch (b->variant) {
    case GUI_M3_BTN_FILLED:
        bg = disabled ? with_alpha(c->on_surface, GFX_STATE_ALPHA_DISABLED_CONTAINER)
                      : c->primary;
        fg = disabled ? with_alpha(c->on_surface, GFX_STATE_ALPHA_DISABLED_CONTENT)
                      : c->on_primary;
        break;
    case GUI_M3_BTN_TONAL:
        bg = disabled ? with_alpha(c->on_surface, GFX_STATE_ALPHA_DISABLED_CONTAINER)
                      : c->secondary_container;
        fg = disabled ? with_alpha(c->on_surface, GFX_STATE_ALPHA_DISABLED_CONTENT)
                      : c->on_secondary_container;
        break;
    case GUI_M3_BTN_OUTLINED:
        has_border = 1;
        bg = 0u;
        fg = disabled ? with_alpha(c->on_surface, GFX_STATE_ALPHA_DISABLED_CONTENT)
                      : c->primary;
        break;
    case GUI_M3_BTN_TEXT:
    default:
        bg = 0u;
        fg = disabled ? with_alpha(c->on_surface, GFX_STATE_ALPHA_DISABLED_CONTENT)
                      : c->primary;
        break;
    }

    if (bg != 0u) {
        gfx_m3_fill_rrect(s, b->x, b->y, b->w, b->h, GFX_RADIUS_PILL, bg);
    }
    if (has_border) {
        uint32_t border = disabled ? with_alpha(c->on_surface, GFX_STATE_ALPHA_DISABLED_CONTAINER)
                                   : c->outline;
        gfx_m3_stroke_rrect(s, b->x, b->y, b->w, b->h, GFX_RADIUS_PILL,
                            gui_hairline_px(t->scale_pct), border);
    }

    gui_m3_draw_state_layer(s, t, b->x, b->y, b->w, b->h, GFX_RADIUS_PILL, fg, b->state);

    int has_icon = (b->icon < GFX_ICON_COUNT);
    int32_t icon_sz = has_icon ? gui_dp_to_px(18, t->scale_pct) : 0;
    int32_t gap = (has_icon && b->label && b->label[0]) ? gui_dp_to_px(8, t->scale_pct) : 0;
    int32_t text_w = (b->label && b->label[0]) ? gfx_cjk_measure_text(b->label, t->scale_pct) : 0;
    int32_t text_h = gui_dp_to_px(16, t->scale_pct);
    int32_t content_w = icon_sz + gap + text_w;
    int32_t cx = b->x + (b->w - content_w) / 2;

    if (has_icon) {
        gfx_draw_icon(s, b->icon, cx, b->y + (b->h - icon_sz) / 2, icon_sz, fg);
        cx += icon_sz + gap;
    }
    if (b->label && b->label[0]) {
        gfx_cjk_draw_text(s, b->label, cx, b->y + (b->h - text_h) / 2, t->scale_pct, fg);
    }
}

int gui_m3_button_hit(const gui_m3_button_t *b, int32_t px, int32_t py)
{
    if (!b || (b->state & GUI_M3_STATE_DISABLED)) {
        return 0;
    }
    return gui_m3_rect_contains(b->x, b->y, b->w, b->h, px, py);
}

/* ── 3. Chip ────────────────────────────────────────────────────── */

void gui_m3_chip_draw(gfx_surface_t *s, const gui_m3_theme_t *t,
                      const gui_m3_chip_t *ch)
{
    if (!s || !t || !ch || ch->w <= 0 || ch->h <= 0) {
        return;
    }
    const gfx_color_scheme_t *c = &t->scheme;
    int disabled = (ch->state & GUI_M3_STATE_DISABLED) != 0u;
    int selected = (ch->state & GUI_M3_STATE_SELECTED) != 0u;
    int32_t r = gui_dp_to_px(8, t->scale_pct);

    uint32_t bg = selected ? c->secondary_container : 0u;
    uint32_t fg = disabled ? with_alpha(c->on_surface, GFX_STATE_ALPHA_DISABLED_CONTENT)
                           : (selected ? c->on_secondary_container : c->on_surface_variant);

    if (bg != 0u) {
        gfx_m3_fill_rrect(s, ch->x, ch->y, ch->w, ch->h, r, bg);
    } else {
        uint32_t border = disabled ? with_alpha(c->on_surface, GFX_STATE_ALPHA_DISABLED_CONTAINER)
                                   : c->outline;
        gfx_m3_stroke_rrect(s, ch->x, ch->y, ch->w, ch->h, r,
                            gui_hairline_px(t->scale_pct), border);
    }

    gui_m3_draw_state_layer(s, t, ch->x, ch->y, ch->w, ch->h, r, fg, ch->state);

    int has_icon = (ch->icon < GFX_ICON_COUNT);
    int32_t icon_sz = has_icon ? gui_dp_to_px(16, t->scale_pct) : 0;
    int32_t pad = gui_dp_to_px(12, t->scale_pct);
    int32_t gap = has_icon ? gui_dp_to_px(6, t->scale_pct) : 0;
    int32_t text_h = gui_dp_to_px(16, t->scale_pct);
    int32_t cx = ch->x + pad;

    if (has_icon) {
        gfx_draw_icon(s, ch->icon, cx, ch->y + (ch->h - icon_sz) / 2, icon_sz, fg);
        cx += icon_sz + gap;
    }
    if (ch->label && ch->label[0]) {
        gfx_cjk_draw_text(s, ch->label, cx, ch->y + (ch->h - text_h) / 2, t->scale_pct, fg);
    }
}

int gui_m3_chip_toggle(gui_m3_chip_t *ch)
{
    if (!ch || (ch->state & GUI_M3_STATE_DISABLED)) {
        return 0;
    }
    ch->state ^= GUI_M3_STATE_SELECTED;
    return (ch->state & GUI_M3_STATE_SELECTED) != 0u;
}

/* ── 4. SegmentedButton ─────────────────────────────────────────── */

void gui_m3_segmented_draw(gfx_surface_t *s, const gui_m3_theme_t *t,
                           const gui_m3_segmented_button_t *sb)
{
    if (!s || !t || !sb || sb->w <= 0 || sb->h <= 0 || sb->count <= 0) {
        return;
    }
    int32_t count = sb->count > GUI_M3_SEGMENTED_MAX ? GUI_M3_SEGMENTED_MAX : sb->count;
    const gfx_color_scheme_t *c = &t->scheme;
    int32_t seg_w = sb->w / count;
    int32_t stroke = gui_hairline_px(t->scale_pct);

    /* Clip interior fills to the outer pill capsule (zero scratch buffer). */
    gfx_clip_t saved_clip = s->clip;
    gfx_set_rounded_clip(s, sb->x, sb->y, sb->w, sb->h, GFX_RADIUS_PILL);

    for (int32_t i = 0; i < count; i++) {
        int32_t sx = sb->x + i * seg_w;
        int32_t sw = (i == count - 1) ? (sb->x + sb->w - sx) : seg_w;
        int selected = (i == sb->selected_index);
        if (selected) {
            gfx_m3_fill_rect(s, sx, sb->y, sw, sb->h, c->secondary_container);
        }
        if (i > 0) {
            gfx_m3_fill_rect(s, sx, sb->y, stroke, sb->h, c->outline);
        }
        if (sb->labels[i] && sb->labels[i][0]) {
            uint32_t fg = selected ? c->on_secondary_container : c->on_surface;
            int32_t tw = gfx_cjk_measure_text(sb->labels[i], t->scale_pct);
            int32_t th = gui_dp_to_px(16, t->scale_pct);
            gfx_cjk_draw_text(s, sb->labels[i],
                              sx + (sw - tw) / 2, sb->y + (sb->h - th) / 2,
                              t->scale_pct, fg);
        }
    }

    s->clip = saved_clip;
    gfx_m3_stroke_rrect(s, sb->x, sb->y, sb->w, sb->h, GFX_RADIUS_PILL, stroke, c->outline);
}

int32_t gui_m3_segmented_hit(const gui_m3_segmented_button_t *sb,
                             int32_t px, int32_t py)
{
    if (!sb || sb->count <= 0 || (sb->state & GUI_M3_STATE_DISABLED)) {
        return -1;
    }
    if (!gui_m3_rect_contains(sb->x, sb->y, sb->w, sb->h, px, py)) {
        return -1;
    }
    int32_t count = sb->count > GUI_M3_SEGMENTED_MAX ? GUI_M3_SEGMENTED_MAX : sb->count;
    int32_t seg_w = sb->w / count;
    if (seg_w <= 0) {
        return 0;
    }
    int32_t idx = (px - sb->x) / seg_w;
    if (idx < 0) idx = 0;
    if (idx >= count) idx = count - 1;
    return idx;
}

int32_t gui_m3_segmented_step(gui_m3_segmented_button_t *sb, int32_t delta)
{
    if (!sb || sb->count <= 0 || (sb->state & GUI_M3_STATE_DISABLED)) {
        return -1;
    }
    int32_t count = sb->count > GUI_M3_SEGMENTED_MAX ? GUI_M3_SEGMENTED_MAX : sb->count;
    int32_t next = (sb->selected_index + delta) % count;
    if (next < 0) next += count;
    sb->selected_index = next;
    return next;
}
