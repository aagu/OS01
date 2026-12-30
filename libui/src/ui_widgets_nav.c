/* libui/src/ui_widgets_nav.c — MD3 containers, navigation, ScrollView & VirtualList.
 *
 * Card, ListItem, TopAppBar, NavigationRail (Up/Down), NavigationBar (Left/Right),
 * Tabs (Left/Right), ScrollView (with thin vertical thumb), and UI_VIRTUAL_LIST
 * (O(visible_items) Arena allocation for 10,000+ rows).
 * Pure C11, zero floating-point, zero per-frame heap allocation.
 */
#include "ui_internal.h"
#include <ui/widgets.h>

#include <gfx_m3.h>
#include <string.h>

/* ── Card Style Helper ───────────────────────────────────────────── */

ui_style_t ui_card_style(const ui_ctx_t *ctx, ui_card_variant_t variant, ui_style_t base)
{
    const ui_color_scheme_t *sc = ui_get_theme(ctx);
    if (base.radius_dp <= 0) {
        base.radius_dp = 12;
    }
    if (base.padding.left == 0 && base.padding.right == 0 &&
        base.padding.top == 0 && base.padding.bottom == 0) {
        base.padding = UI_EDGES_ALL(16);
    }
    switch (variant) {
    case UI_CARD_ELEVATED:
        if (base.bg_argb == 0u) base.bg_argb = sc->surface_container_low;
        if (base.elevation == 0u) base.elevation = 1u;
        break;
    case UI_CARD_FILLED:
        if (base.bg_argb == 0u) base.bg_argb = sc->surface_container_highest;
        break;
    case UI_CARD_OUTLINED:
    default:
        if (base.bg_argb == 0u) base.bg_argb = sc->surface;
        if (base.border_argb == 0u) base.border_argb = sc->outline_variant;
        if (base.border_w_dp <= 0) base.border_w_dp = 1;
        break;
    }
    return base;
}

/* ── ListItem ────────────────────────────────────────────────────── */

bool ui_list_item(ui_ctx_t *ctx, const char *id,
                  const char *headline, const char *supporting,
                  gfx_icon_id_t leading_icon, const char *trailing_text,
                  bool selected, bool enabled)
{
    if (!ctx || !ctx->in_frame) return false;
    const ui_color_scheme_t *sc = ui_get_theme(ctx);
    ui_interact_t inter = ui_query_interact(ctx, id);

    bool has_sup = (supporting && supporting[0] != '\0');
    int32_t h_dp = has_sup ? 64 : 48;
    if (ui_form_factor(ctx) == UI_FORM_MOBILE && h_dp < 52) {
        h_dp = 52;
    }

    uint32_t bg = selected ? sc->secondary_container : 0u;
    uint32_t fg = !enabled
        ? sc->on_surface_variant
        : (selected ? sc->on_secondary_container : sc->on_surface);
    uint32_t sub_fg = sc->on_surface_variant;

    ui_style_t row_st;
    memset(&row_st, 0, sizeof(row_st));
    row_st.dir = UI_DIR_ROW;
    row_st.w = UI_SIZE_GROW(1);
    row_st.h = UI_SIZE_FIXED(h_dp);
    row_st.padding = UI_EDGES_XY(16, 6);
    row_st.gap_dp = 12;
    row_st.align = UI_ALIGN_CENTER;
    row_st.bg_argb = bg;
    row_st.radius_dp = 8;
    row_st.border_argb = (enabled && inter.focused) ? sc->primary : 0u;
    row_st.border_w_dp = (enabled && inter.focused) ? 2 : 0;
    row_st.state_layer_argb = fg;
    row_st.flags = enabled
        ? (UI_FLAG_INTERACTIVE | UI_FLAG_FOCUSABLE | UI_FLAG_STATE_LAYER)
        : UI_FLAG_DISABLED;

    ui_style_t col_st;
    memset(&col_st, 0, sizeof(col_st));
    col_st.dir = UI_DIR_COLUMN;
    col_st.w = UI_SIZE_GROW(1);
    col_st.h = UI_SIZE_FIT();
    col_st.gap_dp = 2;

    UI_BOX(ctx, id, row_st) {
        if (leading_icon < GFX_ICON_COUNT) {
            ui_icon(ctx, NULL, leading_icon, 20, fg);
        }
        UI_BOX(ctx, NULL, col_st) {
            if (headline && headline[0] != '\0') {
                ui_text_style_t ts;
                memset(&ts, 0, sizeof(ts));
                ts.family = GFX_FONT_FAMILY_SANS;
                ts.size_dp = 14;
                ts.color_argb = fg;
                ui_text(ctx, NULL, headline, ts);
            }
            if (has_sup) {
                ui_text_style_t ss;
                memset(&ss, 0, sizeof(ss));
                ss.family = GFX_FONT_FAMILY_SANS;
                ss.size_dp = 12;
                ss.color_argb = sub_fg;
                ui_text(ctx, NULL, supporting, ss);
            }
        }
        if (trailing_text && trailing_text[0] != '\0') {
            ui_text_style_t tr;
            memset(&tr, 0, sizeof(tr));
            tr.family = GFX_FONT_FAMILY_SANS;
            tr.size_dp = 12;
            tr.color_argb = sub_fg;
            ui_text(ctx, NULL, trailing_text, tr);
        }
    }

    return enabled && inter.clicked;
}

/* ── TopAppBar ───────────────────────────────────────────────────── */

void ui_begin_top_app_bar(ui_ctx_t *ctx, const char *id, const char *title,
                          gfx_icon_id_t nav_icon, bool *out_nav_clicked)
{
    if (out_nav_clicked) *out_nav_clicked = false;
    if (!ctx || !ctx->in_frame) return;
    const ui_color_scheme_t *sc = ui_get_theme(ctx);

    ui_style_t bar_st;
    memset(&bar_st, 0, sizeof(bar_st));
    bar_st.dir = UI_DIR_ROW;
    bar_st.w = UI_SIZE_GROW(1);
    bar_st.h = UI_SIZE_FIXED(56);
    bar_st.padding = UI_EDGES_XY(12, 0);
    bar_st.gap_dp = 8;
    bar_st.align = UI_ALIGN_CENTER;
    bar_st.bg_argb = sc->surface_container;
    bar_st.border_argb = sc->outline_variant;
    bar_st.border_w_dp = 1;

    ui_begin_box(ctx, id, bar_st);
    ui_push_id_str(ctx, id ? id : "top_app_bar");

    if (nav_icon < GFX_ICON_COUNT) {
        bool clicked = ui_icon_button(ctx, "nav", nav_icon,
                                      UI_ICON_BTN_STANDARD, false, true);
        if (out_nav_clicked) *out_nav_clicked = clicked;
    }

    if (title && title[0] != '\0') {
        ui_text_style_t ts;
        memset(&ts, 0, sizeof(ts));
        ts.family = GFX_FONT_FAMILY_SANS;
        ts.size_dp = 18;
        ts.color_argb = sc->on_surface;
        ui_text(ctx, NULL, title, ts);
    }

    ui_spacer(ctx, 1);
}

void ui_end_top_app_bar(ui_ctx_t *ctx)
{
    if (!ctx || !ctx->in_frame) return;
    ui_pop_id(ctx);
    ui_end_box(ctx);
}

/* ── Shared Arrow-Key Navigation Helper ──────────────────────────── */

static bool nav_handle_arrow_keys(ui_ctx_t *ctx, uint32_t count,
                                  int32_t *selected, bool vertical,
                                  bool any_focused)
{
    if (!any_focused || count == 0u || !selected) return false;
    uint32_t kcnt = ui_frame_key_count(ctx);
    bool changed = false;
    for (uint32_t i = 0; i < kcnt; i++) {
        const ui_key_event_t *ke = ui_frame_key_at(ctx, i);
        if (!ke || ke->consumed) continue;
        if (ke->action != UI_KEY_ACTION_DOWN && ke->action != UI_KEY_ACTION_REPEAT) continue;

        int32_t delta = 0;
        if (vertical) {
            if (ke->key == UI_KEY_UP) delta = -1;
            else if (ke->key == UI_KEY_DOWN) delta = 1;
        } else {
            if (ke->key == UI_KEY_LEFT) delta = -1;
            else if (ke->key == UI_KEY_RIGHT) delta = 1;
        }
        if (delta != 0) {
            ui_consume_frame_key(ctx, i);
            int32_t next = *selected + delta;
            if (next < 0) next = (int32_t)count - 1;
            if (next >= (int32_t)count) next = 0;
            if (next != *selected) {
                *selected = next;
                changed = true;
            }
        }
    }
    return changed;
}

/* ── NavigationRail (Desktop / Compact, Up/Down) ─────────────────── */

bool ui_nav_rail(ui_ctx_t *ctx, const char *id,
                 const ui_nav_item_t *items, uint32_t count, int32_t *selected)
{
    if (!ctx || !ctx->in_frame || !items || count == 0u || !selected) return false;
    const ui_color_scheme_t *sc = ui_get_theme(ctx);

    bool changed = false;
    bool any_focused = false;
    ui_id_t item_ids[16];
    uint32_t capped = (count > 16u) ? 16u : count;

    ui_style_t rail_st;
    memset(&rail_st, 0, sizeof(rail_st));
    rail_st.dir = UI_DIR_COLUMN;
    rail_st.w = UI_SIZE_FIXED(84);
    rail_st.h = UI_SIZE_GROW(1);
    rail_st.padding = UI_EDGES_XY(6, 12);
    rail_st.gap_dp = 8;
    rail_st.align = UI_ALIGN_CENTER;
    rail_st.bg_argb = sc->surface_container;
    rail_st.border_argb = sc->outline_variant;
    rail_st.border_w_dp = 1;

    UI_BOX(ctx, id, rail_st) {
        UI_ID_SCOPE(ctx, id ? id : "nav_rail") {
            for (uint32_t i = 0; i < count; i++) {
                UI_ID_INDEX(ctx, i) {
                    ui_interact_t it = ui_query_interact(ctx, "item");
                    if (i < capped) item_ids[i] = ui_state_current_id(ctx, "item");
                    if (it.focused) any_focused = true;
                    if (it.clicked && *selected != (int32_t)i) {
                        *selected = (int32_t)i;
                        changed = true;
                    }
                }
            }
            if (nav_handle_arrow_keys(ctx, count, selected, true, any_focused)) {
                changed = true;
                if (*selected >= 0 && (uint32_t)(*selected) < capped) {
                    ui_set_focus(ctx, item_ids[*selected]);
                }
            }
            for (uint32_t i = 0; i < count; i++) {
                UI_ID_INDEX(ctx, i) {
                    bool is_sel = (*selected == (int32_t)i);
                    ui_interact_t it = ui_query_interact(ctx, "item");

                    ui_style_t cell_st;
                    memset(&cell_st, 0, sizeof(cell_st));
                    cell_st.dir = UI_DIR_COLUMN;
                    cell_st.w = UI_SIZE_FIXED(72);
                    cell_st.h = UI_SIZE_FIXED(56);
                    cell_st.justify = UI_JUSTIFY_CENTER;
                    cell_st.align = UI_ALIGN_CENTER;
                    cell_st.gap_dp = 4;
                    cell_st.radius_dp = 12;
                    cell_st.border_argb = it.focused ? sc->primary : 0u;
                    cell_st.border_w_dp = it.focused ? 2 : 0;
                    cell_st.state_layer_argb = sc->on_surface;
                    cell_st.flags = UI_FLAG_INTERACTIVE | UI_FLAG_FOCUSABLE | UI_FLAG_STATE_LAYER;

                    ui_style_t pill_st;
                    memset(&pill_st, 0, sizeof(pill_st));
                    pill_st.dir = UI_DIR_ROW;
                    pill_st.w = UI_SIZE_FIXED(56);
                    pill_st.h = UI_SIZE_FIXED(30);
                    pill_st.justify = UI_JUSTIFY_CENTER;
                    pill_st.align = UI_ALIGN_CENTER;
                    pill_st.radius_dp = 15;
                    pill_st.bg_argb = is_sel ? sc->secondary_container : 0u;

                    UI_BOX(ctx, "item", cell_st) {
                        UI_BOX(ctx, NULL, pill_st) {
                            if (items[i].icon < GFX_ICON_COUNT) {
                                ui_icon(ctx, NULL, items[i].icon, 18,
                                        is_sel ? sc->on_secondary_container : sc->on_surface_variant);
                            }
                        }
                        if (items[i].label) {
                            ui_text_style_t ts;
                            memset(&ts, 0, sizeof(ts));
                            ts.family = GFX_FONT_FAMILY_SANS;
                            ts.size_dp = 11;
                            ts.color_argb = is_sel ? sc->on_surface : sc->on_surface_variant;
                            ui_text(ctx, NULL, items[i].label, ts);
                        }
                    }
                }
            }
        }
    }
    return changed;
}

/* ── NavigationBar (Mobile bottom bar, Left/Right) ───────────────── */

bool ui_nav_bar(ui_ctx_t *ctx, const char *id,
                const ui_nav_item_t *items, uint32_t count, int32_t *selected)
{
    if (!ctx || !ctx->in_frame || !items || count == 0u || !selected) return false;
    const ui_color_scheme_t *sc = ui_get_theme(ctx);

    bool changed = false;
    bool any_focused = false;
    ui_id_t item_ids[16];
    uint32_t capped = (count > 16u) ? 16u : count;

    ui_style_t bar_st;
    memset(&bar_st, 0, sizeof(bar_st));
    bar_st.dir = UI_DIR_ROW;
    bar_st.w = UI_SIZE_GROW(1);
    bar_st.h = UI_SIZE_FIXED(64);
    bar_st.padding = UI_EDGES_XY(8, 4);
    bar_st.gap_dp = 4;
    bar_st.align = UI_ALIGN_CENTER;
    bar_st.bg_argb = sc->surface_container;
    bar_st.border_argb = sc->outline_variant;
    bar_st.border_w_dp = 1;

    UI_BOX(ctx, id, bar_st) {
        UI_ID_SCOPE(ctx, id ? id : "nav_bar") {
            for (uint32_t i = 0; i < count; i++) {
                UI_ID_INDEX(ctx, i) {
                    ui_interact_t it = ui_query_interact(ctx, "item");
                    if (i < capped) item_ids[i] = ui_state_current_id(ctx, "item");
                    if (it.focused) any_focused = true;
                    if (it.clicked && *selected != (int32_t)i) {
                        *selected = (int32_t)i;
                        changed = true;
                    }
                }
            }
            if (nav_handle_arrow_keys(ctx, count, selected, false, any_focused)) {
                changed = true;
                if (*selected >= 0 && (uint32_t)(*selected) < capped) {
                    ui_set_focus(ctx, item_ids[*selected]);
                }
            }
            for (uint32_t i = 0; i < count; i++) {
                UI_ID_INDEX(ctx, i) {
                    bool is_sel = (*selected == (int32_t)i);
                    ui_interact_t it = ui_query_interact(ctx, "item");

                    ui_style_t cell_st;
                    memset(&cell_st, 0, sizeof(cell_st));
                    cell_st.dir = UI_DIR_COLUMN;
                    cell_st.w = UI_SIZE_GROW(1);
                    cell_st.h = UI_SIZE_FIXED(54);
                    cell_st.justify = UI_JUSTIFY_CENTER;
                    cell_st.align = UI_ALIGN_CENTER;
                    cell_st.gap_dp = 3;
                    cell_st.radius_dp = 12;
                    cell_st.border_argb = it.focused ? sc->primary : 0u;
                    cell_st.border_w_dp = it.focused ? 2 : 0;
                    cell_st.state_layer_argb = sc->on_surface;
                    cell_st.flags = UI_FLAG_INTERACTIVE | UI_FLAG_FOCUSABLE | UI_FLAG_STATE_LAYER;

                    ui_style_t pill_st;
                    memset(&pill_st, 0, sizeof(pill_st));
                    pill_st.dir = UI_DIR_ROW;
                    pill_st.w = UI_SIZE_FIXED(52);
                    pill_st.h = UI_SIZE_FIXED(28);
                    pill_st.justify = UI_JUSTIFY_CENTER;
                    pill_st.align = UI_ALIGN_CENTER;
                    pill_st.radius_dp = 14;
                    pill_st.bg_argb = is_sel ? sc->secondary_container : 0u;

                    UI_BOX(ctx, "item", cell_st) {
                        UI_BOX(ctx, NULL, pill_st) {
                            if (items[i].icon < GFX_ICON_COUNT) {
                                ui_icon(ctx, NULL, items[i].icon, 18,
                                        is_sel ? sc->on_secondary_container : sc->on_surface_variant);
                            }
                        }
                        if (items[i].label) {
                            ui_text_style_t ts;
                            memset(&ts, 0, sizeof(ts));
                            ts.family = GFX_FONT_FAMILY_SANS;
                            ts.size_dp = 11;
                            ts.color_argb = is_sel ? sc->on_surface : sc->on_surface_variant;
                            ui_text(ctx, NULL, items[i].label, ts);
                        }
                    }
                }
            }
        }
    }
    return changed;
}

/* ── Tabs (Horizontal Strip, Left/Right) ─────────────────────────── */

bool ui_tabs(ui_ctx_t *ctx, const char *id,
             const char *const *labels, uint32_t count, int32_t *selected)
{
    if (!ctx || !ctx->in_frame || !labels || count == 0u || !selected) return false;
    const ui_color_scheme_t *sc = ui_get_theme(ctx);

    bool changed = false;
    bool any_focused = false;
    ui_id_t item_ids[16];
    uint32_t capped = (count > 16u) ? 16u : count;

    ui_style_t strip_st;
    memset(&strip_st, 0, sizeof(strip_st));
    strip_st.dir = UI_DIR_ROW;
    strip_st.w = UI_SIZE_GROW(1);
    strip_st.h = UI_SIZE_FIXED(44);
    strip_st.bg_argb = sc->surface;
    strip_st.border_argb = sc->outline_variant;
    strip_st.border_w_dp = 1;

    UI_BOX(ctx, id, strip_st) {
        UI_ID_SCOPE(ctx, id ? id : "tabs") {
            for (uint32_t i = 0; i < count; i++) {
                UI_ID_INDEX(ctx, i) {
                    ui_interact_t it = ui_query_interact(ctx, "tab");
                    if (i < capped) item_ids[i] = ui_state_current_id(ctx, "tab");
                    if (it.focused) any_focused = true;
                    if (it.clicked && *selected != (int32_t)i) {
                        *selected = (int32_t)i;
                        changed = true;
                    }
                }
            }
            if (nav_handle_arrow_keys(ctx, count, selected, false, any_focused)) {
                changed = true;
                if (*selected >= 0 && (uint32_t)(*selected) < capped) {
                    ui_set_focus(ctx, item_ids[*selected]);
                }
            }
            for (uint32_t i = 0; i < count; i++) {
                UI_ID_INDEX(ctx, i) {
                    bool is_sel = (*selected == (int32_t)i);
                    ui_interact_t it = ui_query_interact(ctx, "tab");

                    ui_style_t tab_st;
                    memset(&tab_st, 0, sizeof(tab_st));
                    tab_st.dir = UI_DIR_COLUMN;
                    tab_st.w = UI_SIZE_GROW(1);
                    tab_st.h = UI_SIZE_GROW(1);
                    tab_st.justify = UI_JUSTIFY_END;
                    tab_st.align = UI_ALIGN_CENTER;
                    tab_st.border_argb = it.focused ? sc->primary : 0u;
                    tab_st.border_w_dp = it.focused ? 2 : 0;
                    tab_st.state_layer_argb = sc->primary;
                    tab_st.flags = UI_FLAG_INTERACTIVE | UI_FLAG_FOCUSABLE | UI_FLAG_STATE_LAYER;

                    ui_style_t lbl_box;
                    memset(&lbl_box, 0, sizeof(lbl_box));
                    lbl_box.dir = UI_DIR_ROW;
                    lbl_box.w = UI_SIZE_FIT();
                    lbl_box.h = UI_SIZE_GROW(1);
                    lbl_box.justify = UI_JUSTIFY_CENTER;
                    lbl_box.align = UI_ALIGN_CENTER;

                    ui_style_t ind_st;
                    memset(&ind_st, 0, sizeof(ind_st));
                    ind_st.w = UI_SIZE_FIXED(48);
                    ind_st.h = UI_SIZE_FIXED(3);
                    ind_st.radius_dp = 2;
                    ind_st.bg_argb = is_sel ? sc->primary : 0u;

                    UI_BOX(ctx, "tab", tab_st) {
                        UI_BOX(ctx, NULL, lbl_box) {
                            if (labels[i]) {
                                ui_text_style_t ts;
                                memset(&ts, 0, sizeof(ts));
                                ts.family = GFX_FONT_FAMILY_SANS;
                                ts.size_dp = 14;
                                ts.color_argb = is_sel ? sc->primary : sc->on_surface_variant;
                                ui_text(ctx, NULL, labels[i], ts);
                            }
                        }
                        ui_rect(ctx, NULL, ind_st);
                    }
                }
            }
        }
    }
    return changed;
}

/* ── ScrollView (with thin vertical scrollbar thumb) ─────────────── */

typedef struct ui_scrollbar_draw_data {
    int32_t  scroll_y;
    int32_t  content_h;
    int32_t  inner_h;
    uint32_t thumb_argb;
} ui_scrollbar_draw_data_t;

static void draw_scrollbar_cb(gfx_surface_t *s, ui_rect_t bounds,
                              const ui_interact_t *inter, void *user_data)
{
    (void)inter;
    const ui_scrollbar_draw_data_t *d = (const ui_scrollbar_draw_data_t *)user_data;
    if (!s || !d || d->content_h <= d->inner_h || bounds.h <= 8 || bounds.w <= 0) return;

    int32_t track_h = bounds.h - 8;
    int32_t thumb_h = (int32_t)(((int64_t)d->inner_h * (int64_t)track_h) / (int64_t)d->content_h);
    if (thumb_h < 24) thumb_h = 24;
    if (thumb_h > track_h) thumb_h = track_h;

    int32_t max_scroll = d->content_h - d->inner_h;
    int32_t max_thumb_y = track_h - thumb_h;
    int32_t thumb_y = 0;
    if (max_scroll > 0 && max_thumb_y > 0) {
        thumb_y = (int32_t)(((int64_t)d->scroll_y * (int64_t)max_thumb_y) / (int64_t)max_scroll);
    }

    int32_t w = ui_max_i32(4, bounds.w);
    gfx_m3_fill_rrect(s, bounds.x, bounds.y + 4 + thumb_y, w, thumb_h,
                      w / 2, d->thumb_argb);
}

void ui_scroll_view_begin(ui_ctx_t *ctx, const char *id, ui_style_t style)
{
    if (!ctx || !ctx->in_frame) return;

    ui_style_t outer_st;
    memset(&outer_st, 0, sizeof(outer_st));
    outer_st.dir = UI_DIR_STACK;
    outer_st.w = style.w.kind == UI_SIZE_KIND_FIT ? UI_SIZE_GROW(1) : style.w;
    outer_st.h = style.h.kind == UI_SIZE_KIND_FIT ? UI_SIZE_GROW(1) : style.h;
    outer_st.min_w_dp = style.min_w_dp;
    outer_st.max_w_dp = style.max_w_dp;
    outer_st.min_h_dp = style.min_h_dp;
    outer_st.max_h_dp = style.max_h_dp;
    outer_st.align = UI_ALIGN_END;
    outer_st.justify = UI_JUSTIFY_START;

    ui_begin_box(ctx, NULL, outer_st);

    ui_style_t inner_st = ui_style_as_scroll(style);
    inner_st.dir = (style.dir == UI_DIR_ROW) ? UI_DIR_ROW : UI_DIR_COLUMN;
    inner_st.w = UI_SIZE_GROW(1);
    inner_st.h = UI_SIZE_GROW(1);
    ui_begin_box(ctx, id, inner_st);
}

void ui_scroll_view_end(ui_ctx_t *ctx, const char *id)
{
    if (!ctx || !ctx->in_frame) return;
    ui_end_box(ctx); /* close scroll box */

    if (id && id[0] != '\0') {
        ui_id_t sid = ui_state_current_id(ctx, id);
        const ui_state_entry_t *e = ui_state_pool_find(&ctx->state_pool, sid);
        if (e && e->content_h > e->inner_h && e->inner_h > 0) {
            const ui_color_scheme_t *sc = ui_get_theme(ctx);
            ui_scrollbar_draw_data_t *dd = (ui_scrollbar_draw_data_t *)ui_arena_alloc_zero(
                &ctx->arena, sizeof(ui_scrollbar_draw_data_t), 8u);
            if (dd) {
                dd->scroll_y = e->scroll_y;
                dd->content_h = e->content_h;
                dd->inner_h = e->inner_h;
                dd->thumb_argb = (sc->outline & 0x00FFFFFFu) | 0x80000000u;
            }
            uint64_t ver = UI_ID_FNV_OFFSET;
            ver ^= (uint64_t)(uint32_t)e->scroll_y; ver *= UI_ID_FNV_PRIME;
            ver ^= (uint64_t)(uint32_t)e->content_h; ver *= UI_ID_FNV_PRIME;
            ver ^= (uint64_t)(uint32_t)e->inner_h; ver *= UI_ID_FNV_PRIME;
            ver ^= (uint64_t)sc->outline; ver *= UI_ID_FNV_PRIME;

            ui_style_t sb_st;
            memset(&sb_st, 0, sizeof(sb_st));
            sb_st.w = UI_SIZE_FIXED(6);
            sb_st.h = UI_SIZE_GROW(1);
            ui_custom_canvas(ctx, NULL, sb_st, draw_scrollbar_cb, dd, ver);
        }
    }

    ui_end_box(ctx); /* close outer stack */
}

/* ── Virtual List (O(visible_items) Arena allocation) ────────────── */

ui_vlist_range_t ui_vlist_begin(ui_ctx_t *ctx, const char *id,
                                uint32_t total_count, int32_t item_h_dp,
                                ui_style_t style)
{
    ui_vlist_range_t r;
    memset(&r, 0, sizeof(r));
    if (!ctx || !ctx->in_frame) return r;
    if (item_h_dp <= 0) item_h_dp = 48;

    style.dir = UI_DIR_COLUMN;
    style.gap_dp = 0; /* exact virtual math: item_h_dp * total_count */
    ui_scroll_view_begin(ctx, id, style);

    if (total_count == 0u) return r;

    int32_t scroll_y_px = 0;
    int32_t view_h_px = ctx->viewport_h > 0 ? ctx->viewport_h : 600;
    if (id && id[0] != '\0') {
        ui_id_t sid = ui_state_current_id(ctx, id);
        const ui_state_entry_t *e = ui_state_pool_find(&ctx->state_pool, sid);
        if (e) {
            scroll_y_px = ui_max_i32(0, e->scroll_y);
            if (e->inner_h > 0) view_h_px = e->inner_h;
        }
    }

    int32_t scroll_y_dp = ui_px_to_dp(scroll_y_px, ctx->scale_pct);
    int32_t view_h_dp = ui_max_i32(item_h_dp, ui_px_to_dp(view_h_px, ctx->scale_pct));

    int64_t first_i = (int64_t)scroll_y_dp / (int64_t)item_h_dp;
    if (first_i > 0) first_i -= 1; /* 1-row overscan above */
    if (first_i < 0) first_i = 0;
    if (first_i > (int64_t)total_count) first_i = (int64_t)total_count;

    int64_t end_i = ((int64_t)scroll_y_dp + (int64_t)view_h_dp) / (int64_t)item_h_dp + 2;
    if (end_i < first_i) end_i = first_i;
    if (end_i > (int64_t)total_count) end_i = (int64_t)total_count;

    r.first = (uint32_t)first_i;
    r.end = (uint32_t)end_i;
    r.top_pad_dp = ui_clamp_i32_from_i64(first_i * (int64_t)item_h_dp);
    r.bot_pad_dp = ui_clamp_i32_from_i64(((int64_t)total_count - end_i) * (int64_t)item_h_dp);

    if (r.top_pad_dp > 0) {
        ui_style_t sp;
        memset(&sp, 0, sizeof(sp));
        sp.w = UI_SIZE_GROW(1);
        sp.h = UI_SIZE_FIXED(r.top_pad_dp);
        ui_rect(ctx, NULL, sp);
    }

    return r;
}

void ui_vlist_end(ui_ctx_t *ctx, const char *id, int32_t bot_pad_dp)
{
    if (!ctx || !ctx->in_frame) return;
    if (bot_pad_dp > 0) {
        ui_style_t sp;
        memset(&sp, 0, sizeof(sp));
        sp.w = UI_SIZE_GROW(1);
        sp.h = UI_SIZE_FIXED(bot_pad_dp);
        ui_rect(ctx, NULL, sp);
    }
    ui_scroll_view_end(ctx, id);
}
