/* libui/src/ui_widgets_overlay.c — MD3 Dialog & Popover overlays.
 *
 * Dialog: full-viewport scrim, L2 elevation, 28dp corner radius, modal focus
 * trap (UI_FLAG_MODAL_SCOPE), Escape & backdrop click dismissal.
 * Popover: anchor-relative placement with viewport clamping/flip, Escape &
 * outside-click dismissal.
 * Pure C11, zero floating-point, zero per-frame heap allocation.
 */
#include "ui_internal.h"
#include <ui/widgets.h>

#include <string.h>

static bool consume_escape_key(ui_ctx_t *ctx)
{
    uint32_t kcnt = ui_frame_key_count(ctx);
    for (uint32_t i = 0; i < kcnt; i++) {
        const ui_key_event_t *ke = ui_frame_key_at(ctx, i);
        if (!ke || ke->consumed) continue;
        if (ke->action == UI_KEY_ACTION_DOWN && ke->key == UI_KEY_ESC) {
            ui_consume_frame_key(ctx, i);
            return true;
        }
    }
    return false;
}

/* ── Dialog ──────────────────────────────────────────────────────── */

bool ui_dialog_begin(ui_ctx_t *ctx, const char *id, const char *title, bool *open)
{
    if (!ctx || !ctx->in_frame || !open || !(*open)) return false;

    if (consume_escape_key(ctx)) {
        *open = false;
        return false;
    }

    ui_push_id_str(ctx, id ? id : "dialog");
    ui_interact_t scrim_inter = ui_query_interact(ctx, "scrim");
    if (scrim_inter.clicked) {
        ui_pop_id(ctx);
        *open = false;
        return false;
    }

    const ui_color_scheme_t *sc = ui_get_theme(ctx);

    ui_style_t scrim_st;
    memset(&scrim_st, 0, sizeof(scrim_st));
    scrim_st.dir = UI_DIR_COLUMN;
    scrim_st.w = UI_SIZE_GROW(1);
    scrim_st.h = UI_SIZE_GROW(1);
    scrim_st.justify = UI_JUSTIFY_CENTER;
    scrim_st.align = UI_ALIGN_CENTER;
    scrim_st.padding = UI_EDGES_ALL(24);
    scrim_st.bg_argb = 0x66000000u;
    scrim_st.flags = UI_FLAG_INTERACTIVE | UI_FLAG_MODAL_SCOPE;

    ui_begin_overlay_box(ctx, "scrim", scrim_st, 0, 0);

    ui_style_t card_st;
    memset(&card_st, 0, sizeof(card_st));
    card_st.dir = UI_DIR_COLUMN;
    card_st.w = UI_SIZE_FIT();
    card_st.h = UI_SIZE_FIT();
    card_st.min_w_dp = 280;
    card_st.max_w_dp = 520;
    card_st.padding = UI_EDGES_ALL(24);
    card_st.gap_dp = 16;
    card_st.bg_argb = sc->surface_container_high;
    card_st.border_argb = sc->outline_variant;
    card_st.border_w_dp = 1;
    card_st.radius_dp = 28;
    card_st.elevation = 2u;
    /* Interactive card absorbs clicks so clicking inside does not hit scrim */
    card_st.flags = UI_FLAG_INTERACTIVE;

    ui_begin_box(ctx, "card", card_st);

    if (title && title[0] != '\0') {
        ui_text_style_t ts;
        memset(&ts, 0, sizeof(ts));
        ts.family = GFX_FONT_FAMILY_SANS;
        ts.size_dp = 20;
        ts.color_argb = sc->on_surface;
        ui_text(ctx, NULL, title, ts);
    }

    return true;
}

void ui_dialog_end(ui_ctx_t *ctx)
{
    if (!ctx || !ctx->in_frame) return;
    ui_end_box(ctx); /* close card */
    ui_end_box(ctx); /* close scrim overlay */
    ui_pop_id(ctx);
}

/* ── Popover ─────────────────────────────────────────────────────── */

bool ui_popover_begin(ui_ctx_t *ctx, const char *id, ui_rect_t anchor_rect,
                      int32_t width_dp, bool *open)
{
    if (!ctx || !ctx->in_frame || !open || !(*open)) return false;

    if (consume_escape_key(ctx)) {
        *open = false;
        return false;
    }

    ui_push_id_str(ctx, id ? id : "popover");
    ui_interact_t pop_inter = ui_query_interact(ctx, "panel");

    /* Dismiss on pointer press outside both popover panel and anchor */
    if (ui_pointer_pressed(ctx) && !ui_rect_is_empty(pop_inter.rect)) {
        int32_t px = 0, py = 0;
        ui_pointer_pos(ctx, &px, &py);
        bool in_pop = ui_rect_contains(pop_inter.rect, px, py);
        bool in_anchor = ui_rect_contains(anchor_rect, px, py);
        if (!in_pop && !in_anchor) {
            ui_pop_id(ctx);
            *open = false;
            return false;
        }
    }

    const ui_color_scheme_t *sc = ui_get_theme(ctx);
    int32_t w_dp = (width_dp > 0) ? width_dp : 220;
    int32_t w_px = ui_dp_to_px(w_dp, ctx->scale_pct);
    int32_t margin_px = ui_dp_to_px(8, ctx->scale_pct);
    int32_t gap_px = ui_dp_to_px(4, ctx->scale_pct);
    int32_t est_h_px = (pop_inter.rect.h > 0)
        ? pop_inter.rect.h
        : ui_dp_to_px(160, ctx->scale_pct);

    int32_t x = anchor_rect.x;
    if (ctx->viewport_w > 0) {
        int32_t max_x = ctx->viewport_w - w_px - margin_px;
        if (x > max_x) x = max_x;
        if (x < margin_px) x = margin_px;
    }

    int32_t y = anchor_rect.y + anchor_rect.h + gap_px;
    if (ctx->viewport_h > 0 && y + est_h_px > ctx->viewport_h - margin_px) {
        int32_t above_y = anchor_rect.y - est_h_px - gap_px;
        if (above_y >= margin_px) {
            y = above_y;
        } else {
            y = ui_max_i32(margin_px, ctx->viewport_h - est_h_px - margin_px);
        }
    }
    if (y < margin_px) y = margin_px;

    ui_style_t panel_st;
    memset(&panel_st, 0, sizeof(panel_st));
    panel_st.dir = UI_DIR_COLUMN;
    panel_st.w = UI_SIZE_FIXED(w_dp);
    panel_st.h = UI_SIZE_FIT();
    panel_st.padding = UI_EDGES_ALL(12);
    panel_st.gap_dp = 8;
    panel_st.bg_argb = sc->surface_container_high;
    panel_st.border_argb = sc->outline_variant;
    panel_st.border_w_dp = 1;
    panel_st.radius_dp = 12;
    panel_st.elevation = 2u;
    panel_st.flags = UI_FLAG_INTERACTIVE;

    ui_begin_overlay_box(ctx, "panel", panel_st, x, y);
    return true;
}

void ui_popover_end(ui_ctx_t *ctx)
{
    if (!ctx || !ctx->in_frame) return;
    ui_end_box(ctx); /* close panel overlay */
    ui_pop_id(ctx);
}
