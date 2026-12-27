/*
 * libgui/src/gui_m3_inputs.c — Material 3 Selection & Progress Widgets
 *
 * Implements:
 *   - Switch (52x32dp pill track, 16dp off / 24dp on circular thumb)
 *   - Slider (active/inactive track + 20dp circular thumb, integer value)
 *   - ProgressIndicator (Linear & Circular, determinate & indeterminate)
 */

#include <gui/gui_m3_widgets.h>

#include <stddef.h>
#include <stdint.h>

/* ── 9. Switch ──────────────────────────────────────────────────── */

void gui_m3_switch_draw(gfx_surface_t *s, const gui_m3_theme_t *t,
                        const gui_m3_switch_t *sw)
{
    if (!s || !t || !sw) {
        return;
    }
    const gfx_color_scheme_t *c = &t->scheme;
    int32_t w = gui_dp_to_px(52, t->scale_pct);
    int32_t h = gui_dp_to_px(32, t->scale_pct);
    int32_t stroke = gui_dp_to_px(2, t->scale_pct);
    if (stroke < 1) stroke = 1;

    uint32_t track_col = sw->checked ? c->primary : c->surface_container_highest;
    gfx_m3_fill_rrect(s, sw->x, sw->y, w, h, GFX_RADIUS_PILL, track_col);
    if (!sw->checked) {
        gfx_m3_stroke_rrect(s, sw->x, sw->y, w, h, GFX_RADIUS_PILL, stroke, c->outline);
    }

    int32_t thumb_r = sw->checked ? gui_dp_to_px(12, t->scale_pct)
                                  : gui_dp_to_px(8, t->scale_pct);
    int32_t cy = sw->y + h / 2;
    int32_t cx = sw->checked ? (sw->x + w - h / 2) : (sw->x + h / 2);
    uint32_t thumb_col = sw->checked ? c->on_primary : c->outline;

    gfx_m3_fill_circle(s, cx, cy, thumb_r, thumb_col);
    gui_m3_draw_state_layer(s, t, sw->x, sw->y, w, h, GFX_RADIUS_PILL,
                            sw->checked ? c->primary : c->on_surface, sw->state);
}

int gui_m3_switch_hit(const gui_m3_switch_t *sw, const gui_m3_theme_t *t,
                      int32_t px, int32_t py)
{
    if (!sw || !t || (sw->state & GUI_M3_STATE_DISABLED)) {
        return 0;
    }
    int32_t w = gui_dp_to_px(52, t->scale_pct);
    int32_t h = gui_dp_to_px(32, t->scale_pct);
    return gui_m3_rect_contains(sw->x, sw->y, w, h, px, py);
}

int gui_m3_switch_toggle(gui_m3_switch_t *sw)
{
    if (!sw || (sw->state & GUI_M3_STATE_DISABLED)) {
        return 0;
    }
    sw->checked = sw->checked ? 0 : 1;
    return sw->checked;
}

/* ── 10. Slider ─────────────────────────────────────────────────── */

static int32_t clamp_i32(int32_t v, int32_t lo, int32_t hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static int32_t slider_thumb_r(const gui_m3_theme_t *t)
{
    int32_t thumb_r = gui_dp_to_px(10, t->scale_pct);
    return thumb_r < 4 ? 4 : thumb_r;
}

void gui_m3_slider_draw(gfx_surface_t *s, const gui_m3_theme_t *t,
                        const gui_m3_slider_t *sl)
{
    if (!s || !t || !sl || sl->w <= 0 || sl->h <= 0) {
        return;
    }
    const gfx_color_scheme_t *c = &t->scheme;
    int32_t track_h = gui_dp_to_px(4, t->scale_pct);
    if (track_h < 2) track_h = 2;
    int32_t thumb_r = slider_thumb_r(t);

    int32_t cy = sl->y + sl->h / 2;
    int32_t tx0 = sl->x + thumb_r;
    int32_t tw = sl->w - thumb_r * 2;
    if (tw < 1) tw = 1;

    int32_t span = sl->max_val - sl->min_val;
    int32_t val = clamp_i32(sl->value, sl->min_val, sl->max_val);
    int32_t fill_w = (span > 0)
        ? (int32_t)(((int64_t)(val - sl->min_val) * (int64_t)tw) / (int64_t)span)
        : 0;

    /* Inactive track */
    gfx_m3_fill_rrect(s, tx0, cy - track_h / 2, tw, track_h,
                      GFX_RADIUS_PILL, c->surface_container_highest);
    /* Active track */
    if (fill_w > 0) {
        gfx_m3_fill_rrect(s, tx0, cy - track_h / 2, fill_w, track_h,
                          GFX_RADIUS_PILL, c->primary);
    }
    /* Thumb */
    int32_t thumb_x = tx0 + fill_w;
    gfx_m3_fill_circle(s, thumb_x, cy, thumb_r, c->primary);
    if (sl->state & (GUI_M3_STATE_HOVERED | GUI_M3_STATE_FOCUSED | GUI_M3_STATE_PRESSED)) {
        gui_m3_draw_state_layer(s, t, thumb_x - thumb_r - 4, cy - thumb_r - 4,
                                (thumb_r + 4) * 2, (thumb_r + 4) * 2,
                                GFX_RADIUS_PILL, c->primary, sl->state);
    }
}

int32_t gui_m3_slider_set_from_x(gui_m3_slider_t *sl, const gui_m3_theme_t *t,
                                 int32_t px)
{
    if (!sl || !t || (sl->state & GUI_M3_STATE_DISABLED) || sl->w <= 0) {
        return sl ? sl->value : 0;
    }
    int32_t span = sl->max_val - sl->min_val;
    if (span <= 0) {
        sl->value = sl->min_val;
        return sl->value;
    }
    int32_t thumb_r = slider_thumb_r(t);
    int32_t tx0 = sl->x + thumb_r;
    int32_t tw = sl->w - thumb_r * 2;
    if (tw < 1) tw = 1;
    int32_t rel = clamp_i32(px - tx0, 0, tw);
    sl->value = sl->min_val + (int32_t)(((int64_t)rel * (int64_t)span + tw / 2) / (int64_t)tw);
    sl->value = clamp_i32(sl->value, sl->min_val, sl->max_val);
    return sl->value;
}

int32_t gui_m3_slider_step(gui_m3_slider_t *sl, int32_t delta)
{
    if (!sl || (sl->state & GUI_M3_STATE_DISABLED)) {
        return sl ? sl->value : 0;
    }
    sl->value = clamp_i32(sl->value + delta, sl->min_val, sl->max_val);
    return sl->value;
}

/* ── 11. ProgressIndicator ──────────────────────────────────────── */

void gui_m3_progress_draw(gfx_surface_t *s, const gui_m3_theme_t *t,
                          const gui_m3_progress_t *p)
{
    if (!s || !t || !p || p->w <= 0 || p->h <= 0) {
        return;
    }
    const gfx_color_scheme_t *c = &t->scheme;
    int32_t permille = clamp_i32(p->permille, 0, 1000);

    if (p->style == GUI_M3_PROGRESS_LINEAR) {
        int32_t track_h = p->h > gui_dp_to_px(6, t->scale_pct) ? gui_dp_to_px(4, t->scale_pct) : p->h;
        if (track_h < 2) track_h = 2;
        int32_t ty = p->y + (p->h - track_h) / 2;

        gfx_m3_fill_rrect(s, p->x, ty, p->w, track_h, GFX_RADIUS_PILL,
                          c->surface_container_highest);
        if (p->indeterminate) {
            int32_t bar_w = p->w / 3;
            if (bar_w < 8) bar_w = 8;
            if (bar_w > p->w) bar_w = p->w;
            int32_t off = (p->w > bar_w)
                ? (int32_t)(((int64_t)(p->phase_permille % 1000u) *
                             (int64_t)(p->w - bar_w)) / 1000)
                : 0;
            gfx_m3_fill_rrect(s, p->x + off, ty, bar_w, track_h, GFX_RADIUS_PILL, c->primary);
        } else if (permille > 0) {
            int32_t bar_w = (int32_t)(((int64_t)p->w * (int64_t)permille) / 1000);
            if (bar_w > 0) {
                gfx_m3_fill_rrect(s, p->x, ty, bar_w, track_h, GFX_RADIUS_PILL, c->primary);
            }
        }
        return;
    }

    /* Circular ring indicator: draw outer track ring + clipped active quadrant(s). */
    int32_t dim = p->w < p->h ? p->w : p->h;
    int32_t stroke = gui_dp_to_px(4, t->scale_pct);
    if (stroke < 2) stroke = 2;
    int32_t ox = p->x + (p->w - dim) / 2;
    int32_t oy = p->y + (p->h - dim) / 2;

    gfx_m3_stroke_rrect(s, ox, oy, dim, dim, GFX_RADIUS_PILL, stroke,
                        c->surface_container_highest);

    int32_t active_w = p->indeterminate
        ? (dim / 2)
        : (int32_t)(((int64_t)dim * (int64_t)permille) / 1000);
    if (active_w > 0) {
        gfx_clip_t saved = s->clip;
        gfx_set_clip_rect(s, ox, oy, active_w, dim);
        gfx_m3_stroke_rrect(s, ox, oy, dim, dim, GFX_RADIUS_PILL, stroke, c->primary);
        s->clip = saved;
    }
}
