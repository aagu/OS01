/* libui/src/ui_widgets_basic.c — MD3 basic interactive controls.
 *
 * Button (4 variants), IconButton (4 variants), Switch, Checkbox, Radio,
 * Slider (integer drag + keyboard), and Chip (Assist/Filter/Input).
 * Pure C11, zero floating-point, zero per-frame heap allocation.
 */
#include "ui_internal.h"
#include <ui/widgets.h>

#include <gfx_m3.h>
#include <string.h>

static uint64_t hash_mix(uint64_t h, uint64_t v)
{
    h ^= v;
    h *= UI_ID_FNV_PRIME;
    return h ? h : 1ULL;
}

static int32_t touch_height_dp(const ui_ctx_t *ctx, int32_t desktop_dp)
{
    if (ui_form_factor(ctx) == UI_FORM_MOBILE && desktop_dp < 44) {
        return 44;
    }
    return desktop_dp;
}

/* ── Button ──────────────────────────────────────────────────────── */

bool ui_button(ui_ctx_t *ctx, const char *id, const char *label,
               gfx_icon_id_t icon, ui_btn_variant_t variant, bool enabled)
{
    if (!ctx || !ctx->in_frame) return false;
    const ui_color_scheme_t *sc = ui_get_theme(ctx);
    ui_interact_t inter = ui_query_interact(ctx, id);

    uint32_t bg = 0u;
    uint32_t fg = sc->primary;
    uint32_t border = 0u;
    int32_t border_w = 0;

    if (!enabled) {
        if (variant == UI_BTN_FILLED || variant == UI_BTN_TONAL) {
            bg = sc->surface_container_high;
        } else if (variant == UI_BTN_OUTLINED) {
            border = sc->outline_variant;
            border_w = 1;
        }
        fg = sc->on_surface_variant;
    } else {
        switch (variant) {
        case UI_BTN_FILLED:
            bg = sc->primary;
            fg = sc->on_primary;
            break;
        case UI_BTN_TONAL:
            bg = sc->secondary_container;
            fg = sc->on_secondary_container;
            break;
        case UI_BTN_OUTLINED:
            bg = 0u;
            fg = sc->primary;
            border = sc->outline;
            border_w = 1;
            break;
        case UI_BTN_TEXT:
        default:
            bg = 0u;
            fg = sc->primary;
            break;
        }
    }

    if (enabled && inter.focused) {
        border = sc->primary;
        border_w = 2;
    }

    int32_t h_dp = touch_height_dp(ctx, 40);
    int32_t pad_x = (variant == UI_BTN_TEXT) ? 12 : (icon < GFX_ICON_COUNT ? 16 : 24);

    ui_style_t st;
    memset(&st, 0, sizeof(st));
    st.dir = UI_DIR_ROW;
    st.w = UI_SIZE_FIT();
    st.h = UI_SIZE_FIXED(h_dp);
    st.padding = UI_EDGES_XY(pad_x, 0);
    st.gap_dp = 8;
    st.justify = UI_JUSTIFY_CENTER;
    st.align = UI_ALIGN_CENTER;
    st.bg_argb = bg;
    st.border_argb = border;
    st.border_w_dp = border_w;
    st.radius_dp = h_dp / 2;
    st.state_layer_argb = fg;
    st.flags = enabled
        ? (UI_FLAG_INTERACTIVE | UI_FLAG_FOCUSABLE | UI_FLAG_STATE_LAYER)
        : UI_FLAG_DISABLED;

    UI_BOX(ctx, id, st) {
        if (icon < GFX_ICON_COUNT) {
            ui_icon(ctx, NULL, icon, 18, fg);
        }
        if (label && label[0] != '\0') {
            ui_text_style_t ts;
            memset(&ts, 0, sizeof(ts));
            ts.family = GFX_FONT_FAMILY_SANS;
            ts.size_dp = 14;
            ts.color_argb = fg;
            ui_text(ctx, NULL, label, ts);
        }
    }

    return enabled && inter.clicked;
}

/* ── IconButton ──────────────────────────────────────────────────── */

bool ui_icon_button(ui_ctx_t *ctx, const char *id, gfx_icon_id_t icon,
                    ui_icon_btn_variant_t variant, bool selected, bool enabled)
{
    if (!ctx || !ctx->in_frame) return false;
    const ui_color_scheme_t *sc = ui_get_theme(ctx);
    ui_interact_t inter = ui_query_interact(ctx, id);

    uint32_t bg = 0u;
    uint32_t fg = sc->on_surface_variant;
    uint32_t border = 0u;
    int32_t border_w = 0;

    if (!enabled) {
        if (variant == UI_ICON_BTN_FILLED || variant == UI_ICON_BTN_TONAL) {
            bg = sc->surface_container_high;
        } else if (variant == UI_ICON_BTN_OUTLINED) {
            border = sc->outline_variant;
            border_w = 1;
        }
        fg = sc->on_surface_variant;
    } else {
        switch (variant) {
        case UI_ICON_BTN_FILLED:
            bg = selected ? sc->primary : sc->surface_container_highest;
            fg = selected ? sc->on_primary : sc->primary;
            break;
        case UI_ICON_BTN_TONAL:
            bg = selected ? sc->secondary_container : sc->surface_container_high;
            fg = selected ? sc->on_secondary_container : sc->on_surface_variant;
            break;
        case UI_ICON_BTN_OUTLINED:
            bg = selected ? sc->on_surface : 0u;
            fg = selected ? sc->surface : sc->on_surface_variant;
            border = selected ? sc->on_surface : sc->outline;
            border_w = 1;
            break;
        case UI_ICON_BTN_STANDARD:
        default:
            bg = 0u;
            fg = selected ? sc->primary : sc->on_surface_variant;
            break;
        }
    }

    if (enabled && inter.focused) {
        border = sc->primary;
        border_w = 2;
    }

    int32_t sz_dp = touch_height_dp(ctx, 40);
    ui_style_t st;
    memset(&st, 0, sizeof(st));
    st.dir = UI_DIR_ROW;
    st.w = UI_SIZE_FIXED(sz_dp);
    st.h = UI_SIZE_FIXED(sz_dp);
    st.justify = UI_JUSTIFY_CENTER;
    st.align = UI_ALIGN_CENTER;
    st.bg_argb = bg;
    st.border_argb = border;
    st.border_w_dp = border_w;
    st.radius_dp = sz_dp / 2;
    st.state_layer_argb = fg;
    st.flags = enabled
        ? (UI_FLAG_INTERACTIVE | UI_FLAG_FOCUSABLE | UI_FLAG_STATE_LAYER)
        : UI_FLAG_DISABLED;

    UI_BOX(ctx, id, st) {
        if (icon < GFX_ICON_COUNT) {
            ui_icon(ctx, NULL, icon, 20, fg);
        }
    }

    return enabled && inter.clicked;
}

/* ── Switch ──────────────────────────────────────────────────────── */

bool ui_switch(ui_ctx_t *ctx, const char *id, const char *label,
               bool *checked, bool enabled)
{
    if (!ctx || !ctx->in_frame || !checked) return false;
    const ui_color_scheme_t *sc = ui_get_theme(ctx);
    ui_interact_t inter = ui_query_interact(ctx, id);

    bool changed = false;
    if (enabled && inter.clicked) {
        *checked = !(*checked);
        changed = true;
    }

    bool on = *checked;
    int32_t row_h = touch_height_dp(ctx, 40);

    ui_style_t row_st;
    memset(&row_st, 0, sizeof(row_st));
    row_st.dir = UI_DIR_ROW;
    row_st.w = UI_SIZE_FIT();
    row_st.h = UI_SIZE_FIXED(row_h);
    row_st.padding = UI_EDGES_XY(4, 0);
    row_st.gap_dp = 12;
    row_st.align = UI_ALIGN_CENTER;
    row_st.radius_dp = 8;
    row_st.border_argb = (enabled && inter.focused) ? sc->primary : 0u;
    row_st.border_w_dp = (enabled && inter.focused) ? 2 : 0;
    row_st.state_layer_argb = sc->on_surface;
    row_st.flags = enabled
        ? (UI_FLAG_INTERACTIVE | UI_FLAG_FOCUSABLE | UI_FLAG_STATE_LAYER)
        : UI_FLAG_DISABLED;

    ui_style_t track_st;
    memset(&track_st, 0, sizeof(track_st));
    track_st.dir = UI_DIR_ROW;
    track_st.w = UI_SIZE_FIXED(52);
    track_st.h = UI_SIZE_FIXED(32);
    track_st.padding = UI_EDGES_XY(4, 0);
    track_st.align = UI_ALIGN_CENTER;
    track_st.justify = on ? UI_JUSTIFY_END : UI_JUSTIFY_START;
    track_st.radius_dp = 16;
    if (!enabled) {
        track_st.bg_argb = sc->surface_container_high;
        track_st.border_argb = sc->outline_variant;
        track_st.border_w_dp = 2;
    } else if (on) {
        track_st.bg_argb = sc->primary;
    } else {
        track_st.bg_argb = sc->surface_container_highest;
        track_st.border_argb = sc->outline;
        track_st.border_w_dp = 2;
    }

    int32_t thumb_dp = on ? 24 : 16;
    ui_style_t thumb_st;
    memset(&thumb_st, 0, sizeof(thumb_st));
    thumb_st.w = UI_SIZE_FIXED(thumb_dp);
    thumb_st.h = UI_SIZE_FIXED(thumb_dp);
    thumb_st.radius_dp = thumb_dp / 2;
    if (!enabled) {
        thumb_st.bg_argb = sc->on_surface_variant;
    } else {
        thumb_st.bg_argb = on ? sc->on_primary : sc->outline;
    }

    UI_BOX(ctx, id, row_st) {
        UI_BOX(ctx, NULL, track_st) {
            ui_rect(ctx, NULL, thumb_st);
        }
        if (label && label[0] != '\0') {
            ui_text_style_t ts;
            memset(&ts, 0, sizeof(ts));
            ts.family = GFX_FONT_FAMILY_SANS;
            ts.size_dp = 14;
            ts.color_argb = enabled ? sc->on_surface : sc->on_surface_variant;
            ui_text(ctx, NULL, label, ts);
        }
    }

    return changed;
}

/* ── Checkbox (crisp integer checkmark via UI_CUSTOM_CANVAS) ─────── */

typedef struct ui_checkbox_draw_data {
    uint32_t fill_argb;
    uint32_t border_argb;
    uint32_t check_argb;
    int32_t  radius_px;
    int32_t  stroke_px;
    bool     checked;
} ui_checkbox_draw_data_t;

static void draw_checkbox_cb(gfx_surface_t *s, ui_rect_t bounds,
                             const ui_interact_t *inter, void *user_data)
{
    (void)inter;
    const ui_checkbox_draw_data_t *d = (const ui_checkbox_draw_data_t *)user_data;
    if (!s || !d || bounds.w <= 0 || bounds.h <= 0) return;

    if (d->checked) {
        gfx_m3_fill_rrect(s, bounds.x, bounds.y, bounds.w, bounds.h,
                          d->radius_px, d->fill_argb);
        /* Crisp integer checkmark: two thick segments inside bounds */
        int32_t t = ui_max_i32(2, bounds.w / 9);
        int32_t x0 = bounds.x + (bounds.w * 22) / 100;
        int32_t y0 = bounds.y + (bounds.h * 52) / 100;
        int32_t x1 = bounds.x + (bounds.w * 42) / 100;
        int32_t y1 = bounds.y + (bounds.h * 72) / 100;
        int32_t x2 = bounds.x + (bounds.w * 78) / 100;
        int32_t y2 = bounds.y + (bounds.h * 30) / 100;

        int32_t dx1 = ui_max_i32(1, x1 - x0);
        for (int32_t i = 0; i <= dx1; i++) {
            int32_t py = y0 + ((y1 - y0) * i) / dx1;
            gfx_m3_fill_rect(s, x0 + i, py, t, t, d->check_argb);
        }
        int32_t dx2 = ui_max_i32(1, x2 - x1);
        for (int32_t i = 0; i <= dx2; i++) {
            int32_t py = y1 + ((y2 - y1) * i) / dx2;
            gfx_m3_fill_rect(s, x1 + i, py, t, t, d->check_argb);
        }
    } else {
        gfx_m3_stroke_rrect(s, bounds.x, bounds.y, bounds.w, bounds.h,
                            d->radius_px, d->stroke_px, d->border_argb);
    }
}

bool ui_checkbox(ui_ctx_t *ctx, const char *id, const char *label,
                 bool *checked, bool enabled)
{
    if (!ctx || !ctx->in_frame || !checked) return false;
    const ui_color_scheme_t *sc = ui_get_theme(ctx);
    ui_interact_t inter = ui_query_interact(ctx, id);

    bool changed = false;
    if (enabled && inter.clicked) {
        *checked = !(*checked);
        changed = true;
    }

    int32_t row_h = touch_height_dp(ctx, 40);
    ui_style_t row_st;
    memset(&row_st, 0, sizeof(row_st));
    row_st.dir = UI_DIR_ROW;
    row_st.w = UI_SIZE_FIT();
    row_st.h = UI_SIZE_FIXED(row_h);
    row_st.padding = UI_EDGES_XY(6, 0);
    row_st.gap_dp = 10;
    row_st.align = UI_ALIGN_CENTER;
    row_st.radius_dp = 8;
    row_st.border_argb = (enabled && inter.focused) ? sc->primary : 0u;
    row_st.border_w_dp = (enabled && inter.focused) ? 2 : 0;
    row_st.state_layer_argb = sc->on_surface;
    row_st.flags = enabled
        ? (UI_FLAG_INTERACTIVE | UI_FLAG_FOCUSABLE | UI_FLAG_STATE_LAYER)
        : UI_FLAG_DISABLED;

    ui_checkbox_draw_data_t *dd = (ui_checkbox_draw_data_t *)ui_arena_alloc_zero(
        &ctx->arena, sizeof(ui_checkbox_draw_data_t), 8u);
    if (dd) {
        dd->checked = *checked;
        dd->fill_argb = enabled ? sc->primary : sc->outline_variant;
        dd->border_argb = enabled ? sc->on_surface_variant : sc->outline_variant;
        dd->check_argb = sc->on_primary;
        dd->radius_px = ui_max_i32(2, ui_dp_to_px(2, ctx->scale_pct));
        dd->stroke_px = ui_max_i32(2, ui_dp_to_px(2, ctx->scale_pct));
    }

    uint64_t ver = UI_ID_FNV_OFFSET;
    ver = hash_mix(ver, (uint64_t)(*checked ? 1u : 0u));
    ver = hash_mix(ver, (uint64_t)(enabled ? 1u : 0u));
    ver = hash_mix(ver, (uint64_t)(dd ? dd->fill_argb : 0u));
    ver = hash_mix(ver, (uint64_t)(dd ? dd->border_argb : 0u));

    ui_style_t box_st;
    memset(&box_st, 0, sizeof(box_st));
    box_st.w = UI_SIZE_FIXED(18);
    box_st.h = UI_SIZE_FIXED(18);

    UI_BOX(ctx, id, row_st) {
        ui_custom_canvas(ctx, NULL, box_st, draw_checkbox_cb, dd, ver);
        if (label && label[0] != '\0') {
            ui_text_style_t ts;
            memset(&ts, 0, sizeof(ts));
            ts.family = GFX_FONT_FAMILY_SANS;
            ts.size_dp = 14;
            ts.color_argb = enabled ? sc->on_surface : sc->on_surface_variant;
            ui_text(ctx, NULL, label, ts);
        }
    }

    return changed;
}

/* ── Radio ───────────────────────────────────────────────────────── */

bool ui_radio(ui_ctx_t *ctx, const char *id, const char *label,
              int32_t *group_value, int32_t option_value, bool enabled)
{
    if (!ctx || !ctx->in_frame || !group_value) return false;
    const ui_color_scheme_t *sc = ui_get_theme(ctx);
    ui_interact_t inter = ui_query_interact(ctx, id);

    bool changed = false;
    if (enabled && inter.clicked && *group_value != option_value) {
        *group_value = option_value;
        changed = true;
    }

    bool selected = (*group_value == option_value);
    int32_t row_h = touch_height_dp(ctx, 40);

    ui_style_t row_st;
    memset(&row_st, 0, sizeof(row_st));
    row_st.dir = UI_DIR_ROW;
    row_st.w = UI_SIZE_FIT();
    row_st.h = UI_SIZE_FIXED(row_h);
    row_st.padding = UI_EDGES_XY(6, 0);
    row_st.gap_dp = 10;
    row_st.align = UI_ALIGN_CENTER;
    row_st.radius_dp = 8;
    row_st.border_argb = (enabled && inter.focused) ? sc->primary : 0u;
    row_st.border_w_dp = (enabled && inter.focused) ? 2 : 0;
    row_st.state_layer_argb = sc->on_surface;
    row_st.flags = enabled
        ? (UI_FLAG_INTERACTIVE | UI_FLAG_FOCUSABLE | UI_FLAG_STATE_LAYER)
        : UI_FLAG_DISABLED;

    uint32_t ring_col = !enabled
        ? sc->outline_variant
        : (selected ? sc->primary : sc->on_surface_variant);

    ui_style_t outer_st;
    memset(&outer_st, 0, sizeof(outer_st));
    outer_st.dir = UI_DIR_ROW;
    outer_st.w = UI_SIZE_FIXED(20);
    outer_st.h = UI_SIZE_FIXED(20);
    outer_st.justify = UI_JUSTIFY_CENTER;
    outer_st.align = UI_ALIGN_CENTER;
    outer_st.radius_dp = 10;
    outer_st.border_argb = ring_col;
    outer_st.border_w_dp = 2;

    ui_style_t dot_st;
    memset(&dot_st, 0, sizeof(dot_st));
    dot_st.w = UI_SIZE_FIXED(10);
    dot_st.h = UI_SIZE_FIXED(10);
    dot_st.radius_dp = 5;
    dot_st.bg_argb = ring_col;

    UI_BOX(ctx, id, row_st) {
        UI_BOX(ctx, NULL, outer_st) {
            if (selected) {
                ui_rect(ctx, NULL, dot_st);
            }
        }
        if (label && label[0] != '\0') {
            ui_text_style_t ts;
            memset(&ts, 0, sizeof(ts));
            ts.family = GFX_FONT_FAMILY_SANS;
            ts.size_dp = 14;
            ts.color_argb = enabled ? sc->on_surface : sc->on_surface_variant;
            ui_text(ctx, NULL, label, ts);
        }
    }

    return changed;
}

/* ── Slider (pure-integer drag + keyboard) ───────────────────────── */

typedef struct ui_slider_draw_data {
    int32_t  value;
    int32_t  min_val;
    int32_t  max_val;
    uint32_t active_track;
    uint32_t inactive_track;
    uint32_t thumb_argb;
    uint32_t halo_argb;
    int32_t  track_h_px;
    int32_t  thumb_r_px;
    int32_t  halo_r_px;
    bool     show_halo;
} ui_slider_draw_data_t;

static void draw_slider_cb(gfx_surface_t *s, ui_rect_t bounds,
                           const ui_interact_t *inter, void *user_data)
{
    (void)inter;
    const ui_slider_draw_data_t *d = (const ui_slider_draw_data_t *)user_data;
    if (!s || !d || bounds.w <= 0 || bounds.h <= 0) return;

    int32_t pad = d->thumb_r_px + 2;
    int32_t track_x = bounds.x + pad;
    int32_t track_w = ui_max_i32(1, bounds.w - pad * 2);
    int32_t cy = bounds.y + bounds.h / 2;
    int32_t track_y = cy - d->track_h_px / 2;
    int32_t track_r = ui_max_i32(1, d->track_h_px / 2);

    int64_t range = (int64_t)d->max_val - (int64_t)d->min_val;
    int32_t frac_px = 0;
    if (range > 0) {
        int64_t num = ((int64_t)d->value - (int64_t)d->min_val) * (int64_t)track_w;
        frac_px = (int32_t)(num / range);
    }
    if (frac_px < 0) frac_px = 0;
    if (frac_px > track_w) frac_px = track_w;

    gfx_m3_fill_rrect(s, track_x, track_y, track_w, d->track_h_px,
                      track_r, d->inactive_track);
    if (frac_px > 0) {
        gfx_m3_fill_rrect(s, track_x, track_y, frac_px, d->track_h_px,
                          track_r, d->active_track);
    }

    int32_t thumb_cx = track_x + frac_px;
    if (d->show_halo) {
        gfx_m3_fill_circle(s, thumb_cx, cy, d->halo_r_px, d->halo_argb);
    }
    gfx_m3_fill_circle(s, thumb_cx, cy, d->thumb_r_px, d->thumb_argb);
}

static int32_t clamp_slider_val(int32_t v, int32_t min_val, int32_t max_val)
{
    if (v < min_val) return min_val;
    if (v > max_val) return max_val;
    return v;
}

bool ui_slider(ui_ctx_t *ctx, const char *id, int32_t *value,
               int32_t min_val, int32_t max_val, int32_t step, bool enabled)
{
    if (!ctx || !ctx->in_frame || !value) return false;
    if (max_val < min_val) {
        int32_t tmp = min_val;
        min_val = max_val;
        max_val = tmp;
    }
    if (step <= 0) step = 1;

    *value = clamp_slider_val(*value, min_val, max_val);
    const ui_color_scheme_t *sc = ui_get_theme(ctx);
    ui_interact_t inter = ui_query_interact(ctx, id);

    bool changed = false;
    int32_t thumb_r = ui_max_i32(6, ui_dp_to_px(10, ctx->scale_pct));
    int32_t pad = thumb_r + 2;

    /* Pointer drag tracking */
    if (enabled && inter.active && inter.rect.w > pad * 2 && max_val > min_val) {
        int32_t px = 0, py = 0;
        ui_pointer_pos(ctx, &px, &py);
        int32_t track_x = inter.rect.x + pad;
        int32_t track_w = inter.rect.w - pad * 2;
        int32_t rel = px - track_x;
        if (rel < 0) rel = 0;
        if (rel > track_w) rel = track_w;

        int64_t range = (int64_t)max_val - (int64_t)min_val;
        int64_t raw = (int64_t)min_val + (rel * range + track_w / 2) / track_w;
        int64_t snapped = (int64_t)min_val + (((raw - (int64_t)min_val) + step / 2) / step) * step;
        int32_t next = clamp_slider_val(ui_clamp_i32_from_i64(snapped), min_val, max_val);
        if (next != *value) {
            *value = next;
            changed = true;
        }
    }

    /* Keyboard stepping when focused */
    if (enabled && inter.focused) {
        uint32_t kcnt = ui_frame_key_count(ctx);
        for (uint32_t i = 0; i < kcnt; i++) {
            const ui_key_event_t *ke = ui_frame_key_at(ctx, i);
            if (!ke || ke->consumed) continue;
            if (ke->action != UI_KEY_ACTION_DOWN && ke->action != UI_KEY_ACTION_REPEAT) continue;

            int32_t next = *value;
            bool handled = true;
            if (ke->key == UI_KEY_LEFT || ke->key == UI_KEY_DOWN) {
                next = clamp_slider_val(ui_clamp_i32_from_i64((int64_t)*value - step), min_val, max_val);
            } else if (ke->key == UI_KEY_RIGHT || ke->key == UI_KEY_UP) {
                next = clamp_slider_val(ui_clamp_i32_from_i64((int64_t)*value + step), min_val, max_val);
            } else if (ke->key == UI_KEY_HOME) {
                next = min_val;
            } else if (ke->key == UI_KEY_END) {
                next = max_val;
            } else {
                handled = false;
            }
            if (handled) {
                ui_consume_frame_key(ctx, i);
                if (next != *value) {
                    *value = next;
                    changed = true;
                }
            }
        }
    }

    ui_slider_draw_data_t *dd = (ui_slider_draw_data_t *)ui_arena_alloc_zero(
        &ctx->arena, sizeof(ui_slider_draw_data_t), 8u);
    if (dd) {
        dd->value = *value;
        dd->min_val = min_val;
        dd->max_val = max_val;
        dd->active_track = enabled ? sc->primary : sc->outline_variant;
        dd->inactive_track = sc->surface_container_highest;
        dd->thumb_argb = enabled ? sc->primary : sc->on_surface_variant;
        dd->halo_argb = (sc->primary & 0x00FFFFFFu) | 0x26000000u;
        dd->track_h_px = ui_max_i32(4, ui_dp_to_px(4, ctx->scale_pct));
        dd->thumb_r_px = thumb_r;
        dd->halo_r_px = ui_max_i32(thumb_r + 4, ui_dp_to_px(16, ctx->scale_pct));
        dd->show_halo = enabled && (inter.hovered || inter.active || inter.focused);
    }

    uint64_t ver = UI_ID_FNV_OFFSET;
    ver = hash_mix(ver, (uint64_t)(uint32_t)(*value));
    ver = hash_mix(ver, (uint64_t)(uint32_t)min_val);
    ver = hash_mix(ver, (uint64_t)(uint32_t)max_val);
    ver = hash_mix(ver, (uint64_t)((enabled ? 1u : 0u) |
                                   (inter.hovered ? 2u : 0u) |
                                   (inter.active ? 4u : 0u) |
                                   (inter.focused ? 8u : 0u)));
    ver = hash_mix(ver, (uint64_t)sc->primary);
    ver = hash_mix(ver, (uint64_t)sc->surface_container_highest);

    int32_t h_dp = touch_height_dp(ctx, 36);
    ui_style_t st;
    memset(&st, 0, sizeof(st));
    st.w = UI_SIZE_GROW(1);
    st.h = UI_SIZE_FIXED(h_dp);
    st.min_w_dp = 120;
    st.radius_dp = 8;
    st.border_argb = (enabled && inter.focused) ? sc->primary : 0u;
    st.border_w_dp = (enabled && inter.focused) ? 2 : 0;
    st.flags = enabled ? (UI_FLAG_INTERACTIVE | UI_FLAG_FOCUSABLE) : UI_FLAG_DISABLED;

    ui_custom_canvas(ctx, id, st, draw_slider_cb, dd, ver);
    return changed;
}

/* ── Chip (Assist / Filter / Input) ──────────────────────────────── */

bool ui_chip(ui_ctx_t *ctx, const char *id, const char *label,
             gfx_icon_id_t icon, ui_chip_variant_t variant,
             bool *selected, bool enabled)
{
    if (!ctx || !ctx->in_frame) return false;
    const ui_color_scheme_t *sc = ui_get_theme(ctx);
    ui_interact_t inter = ui_query_interact(ctx, id);

    bool clicked = enabled && inter.clicked;
    if (clicked && variant == UI_CHIP_FILTER && selected) {
        *selected = !(*selected);
    }

    bool is_sel = (selected != NULL) && (*selected);
    uint32_t bg = 0u;
    uint32_t fg = sc->on_surface;
    uint32_t border = sc->outline;
    int32_t border_w = 1;

    if (!enabled) {
        bg = is_sel ? sc->surface_container_high : 0u;
        fg = sc->on_surface_variant;
        border = sc->outline_variant;
        border_w = is_sel ? 0 : 1;
    } else if (is_sel && (variant == UI_CHIP_FILTER || variant == UI_CHIP_INPUT)) {
        bg = sc->secondary_container;
        fg = sc->on_secondary_container;
        border = 0u;
        border_w = 0;
    }

    if (enabled && inter.focused) {
        border = sc->primary;
        border_w = 2;
    }

    int32_t h_dp = (ui_form_factor(ctx) == UI_FORM_MOBILE) ? 36 : 32;
    ui_style_t st;
    memset(&st, 0, sizeof(st));
    st.dir = UI_DIR_ROW;
    st.w = UI_SIZE_FIT();
    st.h = UI_SIZE_FIXED(h_dp);
    st.padding = UI_EDGES_XY(12, 0);
    st.gap_dp = 6;
    st.align = UI_ALIGN_CENTER;
    st.bg_argb = bg;
    st.border_argb = border;
    st.border_w_dp = border_w;
    st.radius_dp = 8;
    st.state_layer_argb = fg;
    st.flags = enabled
        ? (UI_FLAG_INTERACTIVE | UI_FLAG_FOCUSABLE | UI_FLAG_STATE_LAYER)
        : UI_FLAG_DISABLED;

    UI_BOX(ctx, id, st) {
        if (icon < GFX_ICON_COUNT) {
            ui_icon(ctx, NULL, icon, 16, fg);
        }
        if (label && label[0] != '\0') {
            ui_text_style_t ts;
            memset(&ts, 0, sizeof(ts));
            ts.family = GFX_FONT_FAMILY_SANS;
            ts.size_dp = 13;
            ts.color_argb = fg;
            ui_text(ctx, NULL, label, ts);
        }
        if (variant == UI_CHIP_INPUT) {
            ui_icon(ctx, NULL, GFX_ICON_CLOSE, 14, fg);
        }
    }

    return clicked;
}
