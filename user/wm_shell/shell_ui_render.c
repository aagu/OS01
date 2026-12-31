/*
 * user/wm_shell/shell_ui_render.c — libui.so surface renderer for /bin/wm_shell (GUI-7D).
 *
 * Pure C11, zero floating-point, zero libgui/libinput dependency.
 * Maintains one ui_ctx_t per shell surface slot and drives every chrome &
 * overlay surface through libui's declarative frame pipeline + UI_CUSTOM_CANVAS
 * with pure libgfx primitives and <ui/theme.h> SSOT tokens.
 */
#include "shell_render.h"

#include "gfx_cjk_font.h"
#include "gfx_icon.h"
#include "gfx_m3.h"

#include <stdio.h>
#include <string.h>
#include <ui/canvas.h>
#include <ui/theme.h>
#include <ui/ui.h>

typedef struct shell_ui_render_ctx {
    const shell_state_t  *st;
    shell_surface_slot_t  slot;
    const ui_color_scheme_t *c;
} shell_ui_render_ctx_t;

static ui_ctx_t *g_slot_ctxs[SHELL_SURFACE_COUNT];

/* ── Straight-alpha rounded corner mask (same contract as shell_render.c) ── */

static void apply_rounded_alpha_mask(gfx_surface_t *s, int32_t rx, int32_t ry,
                                     int32_t rw, int32_t rh, int32_t rad)
{
    if (!s || !s->pixels || s->width <= 0 || s->height <= 0) return;
    if (rw <= 0 || rh <= 0) {
        memset(s->pixels, 0, (size_t)s->height * (size_t)s->stride_px * sizeof(uint32_t));
        return;
    }
    int32_t max_r = (rw < rh ? rw : rh) / 2;
    if (rad < 0) rad = 0;
    if (rad > max_r) rad = max_r;

    for (int32_t y = 0; y < s->height; y++) {
        uint32_t *row = s->pixels + (size_t)y * (size_t)s->stride_px;
        if (y < ry || y >= ry + rh) {
            memset(row, 0, (size_t)s->width * sizeof(uint32_t));
            continue;
        }
        int32_t ly = y - ry;
        int32_t dy = -1;
        if (ly < rad) dy = ly;
        else if (ly >= rh - rad) dy = rh - 1 - ly;

        for (int32_t x = 0; x < s->width; x++) {
            if (x < rx || x >= rx + rw) {
                row[x] = 0u;
                continue;
            }
            if (dy < 0) {
                row[x] = 0xFF000000u | (row[x] & 0x00FFFFFFu);
                continue;
            }
            int32_t lx = x - rx;
            int32_t dx = -1;
            if (lx < rad) dx = lx;
            else if (lx >= rw - rad) dx = rw - 1 - lx;
            if (dx < 0) {
                row[x] = 0xFF000000u | (row[x] & 0x00FFFFFFu);
                continue;
            }
            uint8_t cov = gfx_m3_corner_alpha(rad, dx, dy);
            if (cov == 0u) {
                row[x] = 0u;
            } else {
                row[x] = ((uint32_t)cov << 24) | (row[x] & 0x00FFFFFFu);
            }
        }
    }
}

static void draw_icon_btn(gfx_surface_t *dst, int32_t x, int32_t y, int32_t sz,
                          gfx_icon_id_t icon, bool selected,
                          const ui_color_scheme_t *c, uint32_t sc)
{
    int32_t rad = sz / 2;
    if (selected) {
        gfx_m3_fill_rrect(dst, x, y, sz, sz, rad, c->secondary_container);
    }
    int32_t isz = ui_dp_to_px(20, sc);
    uint32_t fg = selected ? c->on_secondary_container : c->on_surface_variant;
    gfx_draw_icon(dst, icon, x + (sz - isz) / 2, y + (sz - isz) / 2, isz, fg);
}

static void draw_topbar(gfx_surface_t *dst, const shell_state_t *st, const ui_color_scheme_t *c)
{
    int32_t w = dst->width, h = dst->height;
    uint32_t sc = st->scale_pct;
    gfx_m3_fill_rect(dst, 0, 0, w, h, c->surface_container);
    gfx_m3_fill_rect(dst, 0, h - 1, w, 1, c->outline_variant);

    int32_t pad = ui_dp_to_px(12, sc);
    int32_t text_y = (h - ui_dp_to_px(16, sc)) / 2;
    gfx_cjk_draw_text(dst, "OS01", pad, text_y, sc, c->on_surface);

    /* Right status icons + clock */
    int32_t isz = ui_dp_to_px(16, sc);
    int32_t iy = (h - isz) / 2;
    int32_t rx = w - pad;
    int32_t cw = gfx_cjk_measure_text(st->clock_hhmm, sc);
    rx -= cw;
    gfx_cjk_draw_text(dst, st->clock_hhmm, rx, text_y, sc, c->on_surface);
    rx -= ui_dp_to_px(12, sc) + isz;
    gfx_draw_icon(dst, GFX_ICON_SSH, rx, iy, isz,
                  st->ssh_enabled ? c->primary : c->on_surface_variant);
    rx -= ui_dp_to_px(8, sc) + isz;
    gfx_draw_icon(dst, GFX_ICON_WIFI, rx, iy, isz,
                  st->wifi_enabled ? c->primary : c->on_surface_variant);

    if (st->snackbar_visible && st->snackbar_text[0] != '\0') {
        int32_t tw = gfx_cjk_measure_text(st->snackbar_text, sc);
        int32_t px_pill = (w - tw) / 2 - ui_dp_to_px(10, sc);
        gfx_m3_fill_rrect(dst, px_pill, ui_dp_to_px(4, sc),
                          tw + ui_dp_to_px(20, sc), h - ui_dp_to_px(8, sc),
                          ui_dp_to_px(12, sc), c->primary_container);
        gfx_cjk_draw_text(dst, st->snackbar_text, px_pill + ui_dp_to_px(10, sc),
                          text_y, sc, c->on_primary_container);
    }
}

static void draw_dock(gfx_surface_t *dst, const shell_state_t *st, const ui_color_scheme_t *c)
{
    int32_t w = dst->width;
    uint32_t sc = st->scale_pct;
    int32_t pill_h = ui_dp_to_px(GFX_CHROME_SHELF_H, sc);
    if (pill_h > dst->height) pill_h = dst->height;
    int32_t rad = ui_dp_to_px(GFX_RADIUS_SHEET, sc);

    /* Pre-fill with capsule color (NOT 0u black) so AA corner edges never pick up dark fringe */
    gfx_m3_fill_rect(dst, 0, 0, dst->width, dst->height, c->surface_container_high);
    gfx_m3_fill_rrect(dst, 0, 0, w, pill_h, rad, c->surface_container_high);
    gfx_m3_stroke_rrect(dst, 0, 0, w, pill_h, rad, 1, c->outline_variant);

    int32_t item_w = ui_dp_to_px(40, sc);
    int32_t gap = ui_dp_to_px(6, sc);
    int32_t pad_x = ui_dp_to_px(10, sc);
    int32_t btn_y = (pill_h - item_w) / 2;
    int32_t btn_r = item_w / 2;
    int32_t icon_sz = ui_dp_to_px(20, sc);

    /* Launcher button */
    bool launcher_open = (st->active_overlay == SHELL_OVERLAY_LAUNCHER);
    uint32_t l_bg = launcher_open ? c->primary : c->primary_container;
    uint32_t l_fg = launcher_open ? c->on_primary : c->on_primary_container;
    gfx_m3_fill_rrect(dst, pad_x, btn_y, item_w, item_w, btn_r, l_bg);
    gfx_draw_icon(dst, GFX_ICON_APPS,
                  pad_x + (item_w - icon_sz) / 2, btn_y + (item_w - icon_sz) / 2,
                  icon_sz, l_fg);

    /* 3 pinned apps (Terminal, Monitor, Files) */
    shell_app_id_t pinned[SHELL_APP_COUNT];
    size_t np = shell_app_pinned(SHELL_PIN_DESKTOP, pinned, SHELL_APP_COUNT);
    int32_t base_x = pad_x + item_w + gap;
    for (size_t i = 0; i < np; i++) {
        const shell_app_desc_t *app = shell_app_get(pinned[i]);
        uint32_t running = shell_state_count_app_windows(st, pinned[i]);
        int32_t ix = base_x + (int32_t)i * (item_w + gap);
        if (running > 0u) {
            gfx_m3_fill_rrect(dst, ix, btn_y, item_w, item_w, btn_r,
                              c->secondary_container);
        }
        gfx_draw_icon(dst, app->icon,
                      ix + (item_w - icon_sz) / 2, btn_y + (item_w - icon_sz) / 2,
                      icon_sz, running > 0u ? c->on_secondary_container : c->on_surface_variant);
        if (running > 0u) {
            gfx_m3_fill_rrect(dst, ix + (item_w - ui_dp_to_px(12, sc)) / 2,
                              pill_h - ui_dp_to_px(6, sc),
                              ui_dp_to_px(12, sc), ui_dp_to_px(3, sc),
                              2, c->primary);
        }
    }

    int32_t div_x = w - pad_x - item_w - gap - 1;
    int32_t div_h = ui_dp_to_px(24, sc);
    gfx_m3_fill_rect(dst, div_x, (pill_h - div_h) / 2, 1, div_h, c->outline_variant);

    bool ov_open = (st->active_overlay == SHELL_OVERLAY_OVERVIEW);
    int32_t ox = w - pad_x - item_w;
    if (ov_open) {
        gfx_m3_fill_rrect(dst, ox, btn_y, item_w, item_w, btn_r,
                          c->secondary_container);
    }
    gfx_draw_icon(dst, GFX_ICON_OVERVIEW,
                  ox + (item_w - icon_sz) / 2, btn_y + (item_w - icon_sz) / 2,
                  icon_sz, ov_open ? c->on_secondary_container : c->on_surface_variant);
    apply_rounded_alpha_mask(dst, 0, 0, w, pill_h, rad);
}

static void draw_status_pill(gfx_surface_t *dst, const shell_state_t *st, const ui_color_scheme_t *c)
{
    int32_t w = dst->width, h = dst->height;
    uint32_t sc = st->scale_pct;
    int32_t rad = ui_dp_to_px(22, sc);
    bool ctrl_open = (st->active_overlay == SHELL_OVERLAY_CONTROL);
    uint32_t bg = ctrl_open ? c->primary_container : c->surface_container_high;
    uint32_t fg = ctrl_open ? c->on_primary_container : c->on_surface;

    /* Pre-fill with capsule color (NOT 0u black) so AA corner edges never pick up dark fringe */
    gfx_m3_fill_rect(dst, 0, 0, w, h, bg);
    gfx_m3_fill_rrect(dst, 0, 0, w, h, rad, bg);
    gfx_m3_stroke_rrect(dst, 0, 0, w, h, rad, 1, c->outline_variant);

    int32_t isz = ui_dp_to_px(16, sc);
    int32_t iy = (h - isz) / 2;
    gfx_draw_icon(dst, GFX_ICON_WIFI, ui_dp_to_px(16, sc), iy, isz,
                  st->wifi_enabled ? c->primary : fg);
    gfx_draw_icon(dst, GFX_ICON_SSH, ui_dp_to_px(40, sc), iy, isz,
                  st->ssh_enabled ? c->primary : fg);
    gfx_cjk_draw_text(dst, st->clock_hhmm, ui_dp_to_px(68, sc),
                      (h - ui_dp_to_px(16, sc)) / 2, sc, fg);
    apply_rounded_alpha_mask(dst, 0, 0, w, h, rad);
}

static void draw_rail(gfx_surface_t *dst, const shell_state_t *st, const ui_color_scheme_t *c)
{
    int32_t w = dst->width, h = dst->height;
    uint32_t sc = st->scale_pct;
    gfx_m3_fill_rect(dst, 0, 0, w, h, c->surface_container_low);
    gfx_m3_fill_rect(dst, w - 1, 0, 1, h, c->outline_variant);

    int32_t item = ui_dp_to_px(44, sc);
    int32_t pad_x = (w - item) / 2;
    int32_t pad_y = ui_dp_to_px(10, sc);

    draw_icon_btn(dst, pad_x, pad_y, item, GFX_ICON_APPS,
                  st->active_overlay == SHELL_OVERLAY_LAUNCHER, c, sc);

    int32_t base_y = pad_y + item + ui_dp_to_px(10, sc);
    for (uint32_t i = 0; i < st->window_count && i < 6u; i++) {
        int32_t iy = base_y + (int32_t)i * (item + ui_dp_to_px(4, sc));
        if (iy + item > h - pad_y - 2 * item - ui_dp_to_px(12, sc)) break;
        bool active = (st->windows[i].handle == st->focused_handle);
        draw_icon_btn(dst, pad_x, iy, item, GFX_ICON_TERMINAL, active, c, sc);
    }

    draw_icon_btn(dst, pad_x, h - pad_y - 2 * item - ui_dp_to_px(4, sc), item,
                  GFX_ICON_OVERVIEW, st->active_overlay == SHELL_OVERLAY_OVERVIEW, c, sc);
    draw_icon_btn(dst, pad_x, h - pad_y - item, item,
                  GFX_ICON_SETTINGS, st->active_overlay == SHELL_OVERLAY_CONTROL, c, sc);
}

static void draw_mobile_status(gfx_surface_t *dst, const shell_state_t *st, const ui_color_scheme_t *c)
{
    int32_t w = dst->width, h = dst->height;
    uint32_t sc = st->scale_pct;
    gfx_m3_fill_rect(dst, 0, 0, w, h, c->surface_container);
    int32_t pad = ui_dp_to_px(12, sc);
    int32_t ty = (h - ui_dp_to_px(16, sc)) / 2;
    gfx_cjk_draw_text(dst, st->clock_hhmm, pad, ty, sc, c->on_surface);
    int32_t isz = ui_dp_to_px(16, sc);
    gfx_draw_icon(dst, GFX_ICON_WIFI, w - pad - isz * 2 - ui_dp_to_px(8, sc),
                  (h - isz) / 2, isz, st->wifi_enabled ? c->primary : c->on_surface_variant);
    gfx_draw_icon(dst, GFX_ICON_SSH, w - pad - isz,
                  (h - isz) / 2, isz, st->ssh_enabled ? c->primary : c->on_surface_variant);
}

static void draw_mobile_nav(gfx_surface_t *dst, const shell_state_t *st, const ui_color_scheme_t *c)
{
    int32_t w = dst->width, h = dst->height;
    uint32_t sc = st->scale_pct;
    gfx_m3_fill_rect(dst, 0, 0, w, h, c->surface_container);
    gfx_m3_fill_rect(dst, 0, 0, w, 1, c->outline_variant);
    int32_t isz = ui_dp_to_px(22, sc);
    int32_t iy = (h - isz) / 2;
    gfx_draw_icon(dst, GFX_ICON_OVERVIEW, w / 6 - isz / 2, iy, isz, c->on_surface_variant);
    gfx_draw_icon(dst, GFX_ICON_APPS, w / 2 - isz / 2, iy, isz, c->on_surface);
    gfx_draw_icon(dst, GFX_ICON_SETTINGS, (w * 5) / 6 - isz / 2, iy, isz, c->on_surface_variant);
}

static void draw_mobile_home(gfx_surface_t *dst, const shell_state_t *st, const ui_color_scheme_t *c)
{
    int32_t w = dst->width, h = dst->height;
    uint32_t sc = st->scale_pct;
    int32_t pad = ui_dp_to_px(16, sc);
    gfx_m3_fill_rect(dst, 0, 0, w, h, c->surface);
    gfx_cjk_draw_text(dst, st->clock_hhmm, pad, ui_dp_to_px(40, sc), sc, c->on_surface);
    gfx_cjk_draw_text(dst, "OS01 Mobile", pad, ui_dp_to_px(76, sc), sc, c->on_surface_variant);

    gfx_m3_fill_rrect(dst, pad, ui_dp_to_px(140, sc), w - 2 * pad, ui_dp_to_px(110, sc),
                      ui_dp_to_px(16, sc), c->surface_container);
    gfx_cjk_draw_text(dst, "System Status", pad + ui_dp_to_px(14, sc),
                      ui_dp_to_px(156, sc), sc, c->on_surface);
    char mem[48];
    snprintf(mem, sizeof(mem), "RAM: %d%% used", (int)(st->mem_permille / 10));
    gfx_cjk_draw_text(dst, mem, pad + ui_dp_to_px(14, sc),
                      ui_dp_to_px(188, sc), sc, c->on_surface_variant);
}

static void draw_overlay_launcher(gfx_surface_t *dst, const shell_state_t *st, const ui_color_scheme_t *c)
{
    int32_t w = dst->width, h = dst->height;
    uint32_t sc = st->scale_pct;
    int32_t pad = ui_dp_to_px(16, sc);
    int32_t rad = ui_dp_to_px(GFX_RADIUS_SHEET, sc);

    gfx_m3_fill_rect(dst, 0, 0, w, h, c->surface_container_high);
    gfx_m3_fill_rrect(dst, 0, 0, w, h, rad, c->surface_container_high);
    gfx_m3_stroke_rrect(dst, 0, 0, w, h, rad, 1, c->outline_variant);

    /* Search pill */
    gfx_m3_fill_rrect(dst, pad, pad, w - 2 * pad, ui_dp_to_px(40, sc),
                      ui_dp_to_px(20, sc), c->surface_container_highest);
    const char *q = st->search_query[0] ? st->search_query : "Search apps...";
    gfx_cjk_draw_text(dst, q, pad + ui_dp_to_px(16, sc), pad + ui_dp_to_px(12, sc),
                      sc, st->search_query[0] ? c->on_surface : c->on_surface_variant);

    /* Dynamic app grid (shared SSOT with shell_state.c hit-test) */
    shell_app_id_t ids[SHELL_APP_COUNT];
    size_t app_cnt = shell_app_filter(st->search_query, ids, SHELL_APP_COUNT);
    shell_launcher_grid_t grid = shell_geom_launcher_grid(st, app_cnt);
    for (size_t i = 0; i < app_cnt; i++) {
        const shell_app_desc_t *a = shell_app_get(ids[i]);
        if (!a) continue;
        shell_rect_t cr = shell_geom_launcher_cell(&grid, i);
        if (cr.y + cr.h > h - ui_dp_to_px(56, sc)) break;
        if ((int32_t)i == st->launcher_focus_idx) {
            gfx_m3_fill_rrect(dst, cr.x + 2, cr.y + 2, cr.w - 4, cr.h - 4,
                              ui_dp_to_px(12, sc), c->secondary_container);
        }
        int32_t isz = ui_dp_to_px(28, sc);
        gfx_draw_icon(dst, a->icon, cr.x + (cr.w - isz) / 2, cr.y + ui_dp_to_px(12, sc),
                      isz, c->on_surface);
        int32_t lw = gfx_cjk_measure_text(a->label, sc);
        gfx_cjk_draw_text(dst, a->label, cr.x + (cr.w - lw) / 2,
                          cr.y + ui_dp_to_px(48, sc), sc, c->on_surface);
    }

    /* Footer power button */
    int32_t fy = h - ui_dp_to_px(48, sc);
    gfx_m3_fill_rect(dst, pad, fy - 4, w - 2 * pad, 1, c->outline_variant);
    gfx_draw_icon(dst, GFX_ICON_POWER, w - pad - ui_dp_to_px(28, sc),
                  fy + ui_dp_to_px(6, sc), ui_dp_to_px(20, sc),
                  st->power_confirm_pending ? c->error : c->on_surface);
    apply_rounded_alpha_mask(dst, 0, 0, w, h, rad);
}

static void draw_overlay_overview(gfx_surface_t *dst, const shell_state_t *st, const ui_color_scheme_t *c)
{
    int32_t w = dst->width, h = dst->height;
    uint32_t sc = st->scale_pct;
    int32_t pad = ui_dp_to_px(16, sc);
    int32_t rad = ui_dp_to_px(GFX_RADIUS_SHEET, sc);

    gfx_m3_fill_rect(dst, 0, 0, w, h, c->surface_container_high);
    gfx_m3_fill_rrect(dst, 0, 0, w, h, rad, c->surface_container_high);
    gfx_m3_stroke_rrect(dst, 0, 0, w, h, rad, 1, c->outline_variant);

    gfx_cjk_draw_text(dst, "Overview", pad, ui_dp_to_px(18, sc), sc, c->on_surface);
    if (st->window_count == 0u) {
        const char *msg = "No open windows";
        int32_t mw = gfx_cjk_measure_text(msg, sc);
        gfx_cjk_draw_text(dst, msg, (w - mw) / 2, h / 2 - ui_dp_to_px(8, sc),
                          sc, c->on_surface_variant);
    } else {
        int32_t gap = ui_dp_to_px(12, sc);
        int32_t card_w = (w - 2 * pad - gap) / 2;
        int32_t card_h = ui_dp_to_px(120, sc);
        int32_t top = ui_dp_to_px(56, sc);
        for (uint32_t i = 0; i < st->window_count && i < 6u; i++) {
            int32_t cx = pad + ((int32_t)i % 2) * (card_w + gap);
            int32_t cy = top + ((int32_t)i / 2) * (card_h + gap);
            if (cy + card_h > h - pad) break;
            bool foc = (st->windows[i].handle == st->focused_handle);
            gfx_m3_fill_rrect(dst, cx, cy, card_w, card_h,
                              ui_dp_to_px(12, sc),
                              foc ? c->primary_container : c->surface_container);
            gfx_m3_stroke_rrect(dst, cx, cy, card_w, card_h,
                                ui_dp_to_px(12, sc), foc ? 2 : 1,
                                foc ? c->primary : c->outline_variant);
            gfx_cjk_draw_text(dst, st->windows[i].title, cx + ui_dp_to_px(10, sc),
                              cy + ui_dp_to_px(10, sc), sc, c->on_surface);
        }
    }
    apply_rounded_alpha_mask(dst, 0, 0, w, h, rad);
}

static void draw_control_pill_slider(gfx_surface_t *dst,
                                     const ui_color_scheme_t *c,
                                     uint32_t sc,
                                     shell_rect_t r,
                                     gfx_icon_id_t icon,
                                     const char *label,
                                     int32_t min_val,
                                     int32_t max_val,
                                     int32_t val)
{
    int32_t bar_h = ui_dp_to_px(32, sc);
    int32_t bar_y = r.y + (r.h - bar_h) / 2;
    int32_t rad = bar_h / 2;

    gfx_m3_fill_rrect(dst, r.x, bar_y, r.w, bar_h, rad, c->surface_container_highest);

    int32_t span = max_val - min_val;
    int32_t clamped = val < min_val ? min_val : (val > max_val ? max_val : val);
    int32_t fill_w = (span > 0) ? (int32_t)(((int64_t)(clamped - min_val) * r.w) / span) : 0;
    if (fill_w < bar_h) fill_w = bar_h;
    if (fill_w > r.w) fill_w = r.w;
    gfx_m3_fill_rrect(dst, r.x, bar_y, fill_w, bar_h, rad, c->primary);

    int32_t isz = ui_dp_to_px(16, sc);
    int32_t text_y = bar_y + (bar_h - ui_dp_to_px(16, sc)) / 2;
    gfx_draw_icon(dst, icon, r.x + ui_dp_to_px(12, sc),
                  bar_y + (bar_h - isz) / 2, isz, c->on_primary);
    gfx_cjk_draw_text(dst, label, r.x + ui_dp_to_px(34, sc), text_y, sc, c->on_primary);

    char pct_buf[16];
    snprintf(pct_buf, sizeof(pct_buf), "%d%%", (int)clamped);
    int32_t pw = gfx_cjk_measure_text(pct_buf, sc);
    int32_t px = r.x + r.w - ui_dp_to_px(12, sc) - pw;
    uint32_t pfg = (px >= r.x + fill_w - ui_dp_to_px(4, sc)) ? c->on_surface : c->on_primary;
    gfx_cjk_draw_text(dst, pct_buf, px, text_y, sc, pfg);
}

static void draw_overlay_control(gfx_surface_t *dst, const shell_state_t *st, const ui_color_scheme_t *c)
{
    int32_t w = dst->width, h = dst->height;
    uint32_t sc = st->scale_pct;
    int32_t pad = ui_dp_to_px(16, sc);
    int32_t rad = ui_dp_to_px(GFX_RADIUS_SHEET, sc);

    gfx_m3_fill_rect(dst, 0, 0, w, h, c->surface_container_high);
    gfx_m3_fill_rrect(dst, 0, 0, w, h, rad, c->surface_container_high);
    gfx_m3_stroke_rrect(dst, 0, 0, w, h, rad, 1, c->outline_variant);

    /* 1. 2x2 Quick toggle tiles (icon + 2-line title + status subtitle) */
    int32_t gap = ui_dp_to_px(8, sc);
    int32_t tile_w = (w - 2 * pad - gap) / 2;
    int32_t tile_h = ui_dp_to_px(56, sc);
    int32_t tile_top = ui_dp_to_px(16, sc);
    int32_t tile_rad = ui_dp_to_px(20, sc);

    const char *t_labels[4] = {
        "Wi-Fi", "SSH", st->dark_mode ? "深色主题" : "浅色主题", "USB MSC"
    };
    const char *t_subs[4] = {
        st->wifi_enabled ? "已连接" : "已断开",
        st->ssh_enabled ? "端口 :22" : "未启动",
        "Material You",
        st->usb_mounted ? "已挂载" : "未挂载",
    };
    gfx_icon_id_t t_icons[4] = {
        GFX_ICON_WIFI, GFX_ICON_SSH, st->dark_mode ? GFX_ICON_MOON : GFX_ICON_SUN, GFX_ICON_USB
    };
    bool t_on[4] = { st->wifi_enabled, st->ssh_enabled, st->dark_mode, st->usb_mounted };

    for (int i = 0; i < 4; i++) {
        int32_t tx = pad + (i % 2) * (tile_w + gap);
        int32_t ty = tile_top + (i / 2) * (tile_h + gap);
        gfx_m3_fill_rrect(dst, tx, ty, tile_w, tile_h, tile_rad,
                          t_on[i] ? c->primary_container : c->surface_container);
        uint32_t fg = t_on[i] ? c->on_primary_container : c->on_surface;
        uint32_t sub_fg = t_on[i] ? c->on_primary_container : c->on_surface_variant;
        gfx_draw_icon(dst, t_icons[i], tx + ui_dp_to_px(14, sc),
                      ty + (tile_h - ui_dp_to_px(16, sc)) / 2,
                      ui_dp_to_px(16, sc), fg);
        gfx_cjk_draw_text(dst, t_labels[i], tx + ui_dp_to_px(38, sc),
                          ty + ui_dp_to_px(11, sc), sc, fg);
        gfx_cjk_draw_text(dst, t_subs[i], tx + ui_dp_to_px(38, sc),
                          ty + ui_dp_to_px(29, sc), sc, sub_fg);
    }

    /* 2. Seed swatches row with "切换主题" label on the left */
    int32_t seed_y = ui_dp_to_px(148, sc);
    int32_t dot_sz = ui_dp_to_px(28, sc);
    int32_t dot_gap = ui_dp_to_px(12, sc);
    int32_t seed_x0 = pad + ui_dp_to_px(76, sc);
    gfx_cjk_draw_text(dst, "切换主题", pad,
                      seed_y + (dot_sz - ui_dp_to_px(16, sc)) / 2,
                      sc, c->on_surface_variant);
    for (int i = 0; i < (int)UI_SEED_COUNT; i++) {
        const ui_color_scheme_t *ps = ui_theme_palette_get((ui_seed_t)i, st->dark_mode ? 1 : 0);
        int32_t dx = seed_x0 + i * (dot_sz + dot_gap);
        int32_t cx = dx + dot_sz / 2;
        int32_t cy = seed_y + dot_sz / 2;
        gfx_m3_fill_circle(dst, cx, cy, dot_sz / 2, ps->primary);
        if ((int)st->seed == i) {
            gfx_m3_stroke_rrect(dst, dx - 2, seed_y - 2,
                                dot_sz + 4, dot_sz + 4, (dot_sz + 4) / 2, 2, c->on_surface);
        }
    }

    /* 3. Thick pill-bar sliders (Brightness & Volume) with icon, label, and % */
    shell_rect_t br_r = shell_geom_control_slider_brightness(st);
    draw_control_pill_slider(dst, c, sc, br_r, GFX_ICON_BRIGHTNESS, "亮度",
                             20, 100, st->brightness_pct);

    shell_rect_t vol_r = shell_geom_control_slider_volume(st);
    draw_control_pill_slider(dst, c, sc, vol_r, GFX_ICON_VOLUME, "音量",
                             0, 100, st->volume_pct);

    /* 4. HiDPI scale segmented bar */
    shell_rect_t seg_r = shell_geom_control_scale_segmented(st);
    static const uint32_t scales[4] = { 100u, 125u, 150u, 200u };
    static const char *const scale_labels[4] = { "100%", "125%", "150%", "200%" };
    gfx_m3_fill_rrect(dst, seg_r.x, seg_r.y, seg_r.w, seg_r.h, seg_r.h / 2,
                      c->surface_container);
    int32_t sw = seg_r.w / 4;
    for (int i = 0; i < 4; i++) {
        int32_t sx = seg_r.x + i * sw;
        bool sel = (st->scale_pct == scales[i]);
        if (sel) {
            int32_t inset = ui_dp_to_px(3, sc);
            gfx_m3_fill_rrect(dst, sx + inset, seg_r.y + inset,
                              sw - 2 * inset, seg_r.h - 2 * inset,
                              (seg_r.h - 2 * inset) / 2, c->primary_container);
        }
        int32_t lw = gfx_cjk_measure_text(scale_labels[i], sc);
        gfx_cjk_draw_text(dst, scale_labels[i], sx + (sw - lw) / 2,
                          seg_r.y + (seg_r.h - ui_dp_to_px(16, sc)) / 2, sc,
                          sel ? c->on_primary_container : c->on_surface_variant);
    }

    /* 5. Notifications header + cards */
    int32_t ny = ui_dp_to_px(344, sc);
    gfx_cjk_draw_text(dst, "通知", pad, ny, sc, c->on_surface_variant);
    gfx_cjk_draw_text(dst, "全部清除", w - pad - ui_dp_to_px(64, sc), ny, sc, c->primary);
    for (uint32_t i = 0; i < st->notif_count && i < SHELL_MAX_NOTIFICATIONS; i++) {
        int32_t card_y = ny + ui_dp_to_px(24, sc) + (int32_t)i * ui_dp_to_px(48, sc);
        int32_t card_h = ui_dp_to_px(42, sc);
        if (card_y + card_h > h - ui_dp_to_px(8, sc)) break;
        gfx_m3_fill_rrect(dst, pad, card_y, w - 2 * pad, card_h,
                          ui_dp_to_px(14, sc), c->surface_container);
        gfx_cjk_draw_text(dst, st->notifs[i].body, pad + ui_dp_to_px(12, sc),
                          card_y + (card_h - ui_dp_to_px(16, sc)) / 2, sc, c->on_surface);
    }
    apply_rounded_alpha_mask(dst, 0, 0, w, h, rad);
}

static void draw_shell_slot_canvas(gfx_surface_t *dst,
                                   ui_rect_t bounds,
                                   const ui_interact_t *interact,
                                   void *user_data)
{
    (void)bounds;
    (void)interact;
    const shell_ui_render_ctx_t *rc = (const shell_ui_render_ctx_t *)user_data;
    if (!dst || !rc || !rc->st || !rc->c) return;

    switch (rc->slot) {
    case SHELL_SURFACE_TOPBAR:
        if (rc->st->form_factor == SHELL_FORM_MOBILE) {
            draw_mobile_status(dst, rc->st, rc->c);
        } else {
            draw_topbar(dst, rc->st, rc->c);
        }
        break;
    case SHELL_SURFACE_PRIMARY_BAR:
        if (rc->st->form_factor == SHELL_FORM_DESKTOP) {
            draw_dock(dst, rc->st, rc->c);
        } else if (rc->st->form_factor == SHELL_FORM_COMPACT) {
            draw_rail(dst, rc->st, rc->c);
        } else {
            draw_mobile_nav(dst, rc->st, rc->c);
        }
        break;
    case SHELL_SURFACE_STATUS_PILL:
        draw_status_pill(dst, rc->st, rc->c);
        break;
    case SHELL_SURFACE_MOBILE_HOME:
        draw_mobile_home(dst, rc->st, rc->c);
        break;
    case SHELL_SURFACE_OVERLAY:
        if (rc->st->active_overlay == SHELL_OVERLAY_LAUNCHER) {
            draw_overlay_launcher(dst, rc->st, rc->c);
        } else if (rc->st->active_overlay == SHELL_OVERLAY_OVERVIEW) {
            draw_overlay_overview(dst, rc->st, rc->c);
        } else if (rc->st->active_overlay == SHELL_OVERLAY_CONTROL) {
            draw_overlay_control(dst, rc->st, rc->c);
        }
        break;
    default:
        break;
    }
}

void shell_render_surface(gfx_surface_t *dst, const shell_state_t *st,
                          shell_surface_slot_t slot)
{
    if (!dst || !dst->pixels || !st || (uint32_t)slot >= (uint32_t)SHELL_SURFACE_COUNT) {
        return;
    }

    ui_ctx_t *ctx = g_slot_ctxs[slot];
    if (!ctx) {
        ui_config_t cfg;
        memset(&cfg, 0, sizeof(cfg));
        cfg.viewport_w = dst->width;
        cfg.viewport_h = dst->height;
        cfg.scale_pct = st->scale_pct;
        cfg.arena_bytes = 32u * 1024u;
        cfg.state_cap = 64u;
        cfg.theme_seed = (ui_seed_t)st->seed;
        cfg.theme_dark = st->dark_mode;
        ctx = ui_ctx_create(&cfg);
        if (!ctx) return;
        g_slot_ctxs[slot] = ctx;
    } else {
        ui_set_viewport(ctx, dst->width, dst->height);
        ui_set_scale_pct(ctx, st->scale_pct);
        ui_set_theme(ctx, (ui_seed_t)st->seed, st->dark_mode);
    }

    shell_ui_render_ctx_t rctx;
    rctx.st = st;
    rctx.slot = slot;
    rctx.c = ui_get_theme(ctx);

    ui_style_t root_st;
    memset(&root_st, 0, sizeof(root_st));
    root_st.w = UI_SIZE_GROW(1);
    root_st.h = UI_SIZE_GROW(1);

    ui_begin_frame(ctx);
    UI_CUSTOM_CANVAS(ctx, "shell_surface", root_st, draw_shell_slot_canvas, &rctx, 0ull);
    (void)ui_end_frame(ctx);
    ui_render(ctx, dst);
}
