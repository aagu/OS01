/*
 * libgui/src/gui_m3_overlays.c — Material 3 Overlays & 16 MiB On-Demand Surface Pool
 *
 * Implements:
 *   - Snackbar (high-contrast toast bar + optional action, Level-2 shadow)
 *   - Dialog (scrim + 26dp sheet container, Level-2 shadow, title/body/actions)
 *   - gui_m3_overlay_pool_t (16 MiB budget, allocate-on-open, free-on-close,
 *     graceful NULL degradation on OOM)
 */

#include <gui/gui_m3_widgets.h>

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* ── 12. Snackbar ───────────────────────────────────────────────── */

void gui_m3_snackbar_draw(gfx_surface_t *s, const gui_m3_theme_t *t,
                          const gui_m3_snackbar_t *sb)
{
    if (!s || !t || !sb || !sb->visible || sb->w <= 0 || sb->h <= 0) {
        return;
    }
    const gfx_color_scheme_t *c = &t->scheme;
    int32_t r = gui_dp_to_px(12, t->scale_pct);

    /* High-contrast inverse surface for toast visibility in both light & dark modes. */
    uint32_t bg = t->dark_mode ? c->on_surface : c->on_surface;
    uint32_t fg = t->dark_mode ? c->surface : c->surface;
    uint32_t action_col = c->primary_container;

    gfx_m3_draw_shadow(s, sb->x, sb->y, sb->w, sb->h, r, GFX_ELEVATION_2, t->dark_mode);
    gfx_m3_fill_rrect(s, sb->x, sb->y, sb->w, sb->h, r, bg);

    int32_t pad = gui_dp_to_px(16, t->scale_pct);
    int32_t text_h = gui_dp_to_px(16, t->scale_pct);
    int32_t ty = sb->y + (sb->h - text_h) / 2;

    if (sb->message && sb->message[0]) {
        gfx_cjk_draw_text(s, sb->message, sb->x + pad, ty, t->scale_pct, fg);
    }
    if (sb->action_label && sb->action_label[0]) {
        int32_t aw = gfx_cjk_measure_text(sb->action_label, t->scale_pct);
        gfx_cjk_draw_text(s, sb->action_label,
                          sb->x + sb->w - pad - aw, ty,
                          t->scale_pct, action_col);
    }
}

/* ── 13. Dialog ─────────────────────────────────────────────────── */

void gui_m3_dialog_draw(gfx_surface_t *s, const gui_m3_theme_t *t,
                        const gui_m3_dialog_t *dlg)
{
    if (!s || !t || !dlg || !dlg->visible || dlg->w <= 0 || dlg->h <= 0) {
        return;
    }
    const gfx_color_scheme_t *c = &t->scheme;
    int32_t r = gui_dp_to_px(GFX_RADIUS_SHEET, t->scale_pct);

    /* Subtle translucent scrim behind dialog */
    gfx_m3_fill_rect(s, 0, 0, s->width, s->height, 0x52000000u);

    gfx_m3_draw_shadow(s, dlg->x, dlg->y, dlg->w, dlg->h, r, GFX_ELEVATION_2, t->dark_mode);
    gfx_m3_fill_rrect(s, dlg->x, dlg->y, dlg->w, dlg->h, r, c->surface_container_high);

    int32_t pad = gui_dp_to_px(24, t->scale_pct);
    int32_t cy = dlg->y + pad;

    if (dlg->title && dlg->title[0]) {
        gfx_cjk_draw_text(s, dlg->title, dlg->x + pad, cy, t->scale_pct, c->on_surface);
        cy += gui_dp_to_px(28, t->scale_pct);
    }
    if (dlg->body && dlg->body[0]) {
        gfx_cjk_draw_text(s, dlg->body, dlg->x + pad, cy, t->scale_pct, c->on_surface_variant);
    }

    int32_t btn_h = gui_dp_to_px(36, t->scale_pct);
    int32_t btn_w = gui_dp_to_px(88, t->scale_pct);
    int32_t gap = gui_dp_to_px(8, t->scale_pct);
    int32_t by = dlg->y + dlg->h - pad - btn_h;
    int32_t rx = dlg->x + dlg->w - pad;

    if (dlg->confirm_label && dlg->confirm_label[0]) {
        rx -= btn_w;
        gui_m3_button_t ok_btn = {
            .x = rx, .y = by, .w = btn_w, .h = btn_h,
            .label = dlg->confirm_label,
            .icon = GFX_ICON_COUNT,
            .variant = GUI_M3_BTN_FILLED,
            .state = GUI_M3_STATE_NORMAL,
        };
        gui_m3_button_draw(s, t, &ok_btn);
        rx -= gap;
    }
    if (dlg->cancel_label && dlg->cancel_label[0]) {
        rx -= btn_w;
        gui_m3_button_t cancel_btn = {
            .x = rx, .y = by, .w = btn_w, .h = btn_h,
            .label = dlg->cancel_label,
            .icon = GFX_ICON_COUNT,
            .variant = GUI_M3_BTN_TEXT,
            .state = GUI_M3_STATE_NORMAL,
        };
        gui_m3_button_draw(s, t, &cancel_btn);
    }
}

/* ── On-Demand Overlay Surface Pool (16 MiB Budget) ─────────────── */

void gui_m3_overlay_pool_init(gui_m3_overlay_pool_t *pool, size_t budget_bytes)
{
    if (!pool) {
        return;
    }
    pool->budget_bytes = (budget_bytes > 0u) ? budget_bytes : GUI_M3_OVERLAY_BUDGET_BYTES;
    pool->used_bytes = 0u;
    pool->live_count = 0u;
}

gui_m3_overlay_surface_t *gui_m3_overlay_acquire(gui_m3_overlay_pool_t *pool,
                                                 int32_t width, int32_t height)
{
    if (!pool || width <= 0 || height <= 0) {
        return NULL;
    }
    size_t w = (size_t)width;
    size_t h = (size_t)height;
    /* Overflow-safe byte calculation: w * h * 4 */
    if (w > SIZE_MAX / 4u || h > (SIZE_MAX / 4u) / w) {
        return NULL;
    }
    size_t bytes = w * h * 4u;
    if (bytes > pool->budget_bytes || pool->used_bytes > pool->budget_bytes - bytes) {
        return NULL;
    }

    gui_m3_overlay_surface_t *ov = (gui_m3_overlay_surface_t *)malloc(sizeof(*ov));
    if (!ov) {
        return NULL;
    }
    uint32_t *pixels = (uint32_t *)malloc(bytes);
    if (!pixels) {
        free(ov);
        return NULL;
    }
    memset(pixels, 0, bytes);

    gfx_surface_init(&ov->surface, pixels, width, height, width);
    ov->bytes = bytes;
    ov->active = 1;
    pool->used_bytes += bytes;
    pool->live_count += 1u;
    return ov;
}

void gui_m3_overlay_release(gui_m3_overlay_pool_t *pool,
                            gui_m3_overlay_surface_t *ov)
{
    if (!ov) {
        return;
    }
    if (ov->active && pool) {
        if (pool->used_bytes >= ov->bytes) {
            pool->used_bytes -= ov->bytes;
        } else {
            pool->used_bytes = 0u;
        }
        if (pool->live_count > 0u) {
            pool->live_count -= 1u;
        }
    }
    ov->active = 0;
    free(ov->surface.pixels);
    ov->surface.pixels = NULL;
    free(ov);
}
