#include "shell_render.h"

#include "gfx_cjk_font.h"
#include "gfx_icon.h"
#include "gui/gui_m3_widgets.h"

#include <stdio.h>
#include <string.h>

static void fill_solid(gfx_surface_t *s, uint32_t argb)
{
    gfx_m3_fill_rect(s, 0, 0, s->width, s->height, argb);
}

/* Sets straight-alpha on a rendered rounded surface so exterior corners become
 * fully transparent (0x00000000) and corner edges anti-alias cleanly over the
 * wallpaper when composited with gfx_sprite_blit_argb(). */
static void apply_rounded_alpha_mask(gfx_surface_t *s, int32_t rx, int32_t ry,
                                     int32_t rw, int32_t rh, int32_t rad)
{
    if (!s || !s->pixels || s->width <= 0 || s->height <= 0) {
        return;
    }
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
        if (ly < rad) {
            dy = ly;
        } else if (ly >= rh - rad) {
            dy = rh - 1 - ly;
        }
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
            if (lx < rad) {
                dx = lx;
            } else if (lx >= rw - rad) {
                dx = rw - 1 - lx;
            }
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

static const char *mode_label(uint32_t mode)
{
    switch (mode) {
    case WM_SHELL_MODE_MAXIMIZED:  return "最大化";
    case WM_SHELL_MODE_TILED_LEFT:  return "左分屏";
    case WM_SHELL_MODE_TILED_RIGHT: return "右分屏";
    case WM_SHELL_MODE_FULLSCREEN: return "全屏";
    default:                       return "浮动";
    }
}

static void render_topbar(gfx_surface_t *dst, const shell_state_t *st)
{
    const gui_m3_theme_t *t = &st->theme;
    const gfx_color_scheme_t *c = &t->scheme;
    uint32_t sc = st->scale_pct;
    int32_t h = dst->height;
    int32_t w = dst->width;
    int32_t pad = gui_dp_to_px(12, sc);
    int32_t text_y = (h - gui_dp_to_px(16, sc)) / 2;
    if (text_y < 0) text_y = 0;

    fill_solid(dst, c->surface_container);
    gfx_m3_fill_rect(dst, 0, h - 1, w, 1, c->outline_variant);

    if (st->form_factor == SHELL_FORM_MOBILE) {
        /* Left: clock */
        gfx_cjk_draw_text(dst, st->clock_hhmm, pad, text_y, sc, c->on_surface);

        /* Center: transient snackbar or Craton title */
        const char *mid = (st->snackbar_visible && st->active_overlay == SHELL_OVERLAY_NONE)
                              ? st->snackbar_text
                              : "Craton";
        int32_t mw = gfx_cjk_measure_text(mid, sc);
        gfx_cjk_draw_text(dst, mid, (w - mw) / 2, text_y, sc,
                          st->snackbar_visible ? c->primary : c->on_surface_variant);

        /* Right: Settings icon when a NORMAL app is visible (locked UX rule #4), else Wi-Fi */
        if (st->visible_normal_count > 0u) {
            shell_rect_t sr = shell_geom_mobile_settings_btn(st);
            int32_t isz = gui_dp_to_px(18, sc);
            gfx_draw_icon(dst, GFX_ICON_SETTINGS,
                          sr.x + (sr.w - isz) / 2, (h - isz) / 2,
                          isz, c->primary);
        } else {
            int32_t isz = gui_dp_to_px(16, sc);
            gfx_draw_icon(dst, GFX_ICON_WIFI, w - pad - isz, (h - isz) / 2,
                          isz, st->wifi_enabled ? c->primary : c->on_surface_variant);
        }
        return;
    }

    /* Desktop / Compact TopBar */
    gfx_cjk_draw_text(dst, "Craton OS01", pad, text_y, sc, c->on_surface);

    /* Center: Snackbar pill (when no overlay open) or focused window title */
    if (st->snackbar_visible && st->active_overlay == SHELL_OVERLAY_NONE) {
        int32_t tw = gfx_cjk_measure_text(st->snackbar_text, sc);
        int32_t px_pill = (w - tw) / 2 - gui_dp_to_px(10, sc);
        gfx_m3_fill_rrect(dst, px_pill, gui_dp_to_px(4, sc),
                          tw + gui_dp_to_px(20, sc), h - gui_dp_to_px(8, sc),
                          gui_dp_to_px(12, sc), c->primary_container);
        gfx_cjk_draw_text(dst, st->snackbar_text, px_pill + gui_dp_to_px(10, sc),
                          text_y, sc, c->on_primary_container);
    } else if (st->focused_handle != 0u) {
        for (uint32_t i = 0; i < st->window_count; i++) {
            if (st->windows[i].handle == st->focused_handle) {
                int32_t tw = gfx_cjk_measure_text(st->windows[i].title, sc);
                gfx_cjk_draw_text(dst, st->windows[i].title, (w - tw) / 2,
                                  text_y, sc, c->on_surface_variant);
                break;
            }
        }
    }

    /* Right: clock + scale badge (+ Control Center trigger on Compact) */
    char right_buf[32];
    snprintf(right_buf, sizeof(right_buf), "%u%%  %s", (unsigned)st->scale_pct, st->clock_hhmm);
    int32_t rw = gfx_cjk_measure_text(right_buf, sc);
    gfx_cjk_draw_text(dst, right_buf, w - pad - rw, text_y, sc, c->on_surface);
}

static void render_desktop_dock(gfx_surface_t *dst, const shell_state_t *st)
{
    const gui_m3_theme_t *t = &st->theme;
    const gfx_color_scheme_t *c = &t->scheme;
    uint32_t sc = st->scale_pct;
    int32_t w = dst->width;
    int32_t pill_h = gui_dp_to_px(GFX_CHROME_SHELF_H, sc);
    if (pill_h > dst->height) pill_h = dst->height;

    /* Opaque XRGB8888 backdrop clear to prevent black corners & cushion */
    fill_solid(dst, c->surface);

    /* Floating M3 Shelf capsule in y = 0..pill_h */
    int32_t rad = gui_dp_to_px(GFX_RADIUS_SHEET, sc);
    gfx_m3_draw_shadow(dst, 2, 2, w - 4, pill_h - 4, rad, GFX_ELEVATION_1, st->dark_mode ? 1 : 0);
    gfx_m3_fill_rrect(dst, 0, 0, w, pill_h, rad, c->surface_container_high);
    gfx_m3_stroke_rrect(dst, 0, 0, w, pill_h, rad, 1, c->outline_variant);

    int32_t item_w = gui_dp_to_px(40, sc);
    int32_t gap = gui_dp_to_px(6, sc);
    int32_t pad_x = gui_dp_to_px(10, sc);
    int32_t btn_y = (pill_h - item_w) / 2;
    int32_t btn_r = item_w / 2;
    int32_t icon_sz = gui_dp_to_px(20, sc);

    /* Launcher button (Shell 03: primary_container circle, primary when active) */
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
            gfx_m3_fill_rrect(dst, ix + (item_w - gui_dp_to_px(12, sc)) / 2,
                              pill_h - gui_dp_to_px(6, sc),
                              gui_dp_to_px(12, sc), gui_dp_to_px(3, sc),
                              2, c->primary);
        }
    }

    /* Subtle 1px vertical divider matching Shell 03 .shelf-divider */
    int32_t div_x = w - pad_x - item_w - gap - 1;
    int32_t div_h = gui_dp_to_px(24, sc);
    gfx_m3_fill_rect(dst, div_x, (pill_h - div_h) / 2, 1, div_h, c->outline_variant);

    /* Overview button on right (transparent when idle, secondary_container when active) */
    bool ov_open = (st->active_overlay == SHELL_OVERLAY_OVERVIEW);
    int32_t ox = w - pad_x - item_w;
    if (ov_open) {
        gfx_m3_fill_rrect(dst, ox, btn_y, item_w, item_w, btn_r,
                          c->secondary_container);
    }
    gfx_draw_icon(dst, GFX_ICON_OVERVIEW,
                  ox + (item_w - icon_sz) / 2, btn_y + (item_w - icon_sz) / 2,
                  icon_sz, ov_open ? c->on_secondary_container : c->on_surface_variant);
}

static void render_desktop_status_pill(gfx_surface_t *dst, const shell_state_t *st)
{
    const gui_m3_theme_t *t = &st->theme;
    const gfx_color_scheme_t *c = &t->scheme;
    uint32_t sc = st->scale_pct;
    int32_t w = dst->width;
    int32_t h = dst->height;

    fill_solid(dst, c->surface);
    int32_t rad = gui_dp_to_px(22, sc);
    gfx_m3_fill_rrect(dst, 0, 0, w, h, rad,
                      (st->active_overlay == SHELL_OVERLAY_CONTROL)
                          ? c->primary_container : c->surface_container_high);
    gfx_m3_stroke_rrect(dst, 0, 0, w, h, rad, 1, c->outline_variant);

    /* Exact 16px matches the native 16x16 alpha-mask atlas (zero bilinear blur);
     * icons match Shell 03 prototype status pill: Wi-Fi + SSH shield + clock. */
    int32_t isz = gui_dp_to_px(16, sc);
    int32_t iy = (h - isz) / 2;
    uint32_t fg = (st->active_overlay == SHELL_OVERLAY_CONTROL)
                      ? c->on_primary_container : c->on_surface;
    gfx_draw_icon(dst, GFX_ICON_WIFI, gui_dp_to_px(16, sc), iy, isz, fg);
    gfx_draw_icon(dst, GFX_ICON_SSH, gui_dp_to_px(40, sc), iy, isz, fg);
    gfx_cjk_draw_text(dst, st->clock_hhmm, gui_dp_to_px(68, sc),
                      (h - gui_dp_to_px(16, sc)) / 2, sc, fg);
}

static void render_compact_rail(gfx_surface_t *dst, const shell_state_t *st)
{
    const gui_m3_theme_t *t = &st->theme;
    const gfx_color_scheme_t *c = &t->scheme;
    uint32_t sc = st->scale_pct;
    int32_t w = dst->width;
    int32_t h = dst->height;

    fill_solid(dst, c->surface_container);
    gfx_m3_fill_rect(dst, w - 1, 0, 1, h, c->outline_variant);

    int32_t item = gui_dp_to_px(44, sc);
    int32_t bx = (w - item) / 2;
    int32_t pad_y = gui_dp_to_px(10, sc);

    /* Top Launcher button */
    gui_m3_icon_button_t lbtn = {
        .x = bx, .y = pad_y, .w = item, .h = item,
        .icon = GFX_ICON_APPS,
        .variant = GUI_M3_ICON_BTN_FILLED,
        .state = (st->active_overlay == SHELL_OVERLAY_LAUNCHER) ? GUI_M3_STATE_SELECTED : 0u,
    };
    gui_m3_icon_button_draw(dst, t, &lbtn);

    /* Middle pinned apps */
    shell_app_id_t pinned[SHELL_APP_COUNT];
    size_t np = shell_app_pinned(SHELL_PIN_COMPACT, pinned, SHELL_APP_COUNT);
    int32_t base_y = pad_y + item + gui_dp_to_px(10, sc);
    for (size_t i = 0; i < np; i++) {
        const shell_app_desc_t *app = shell_app_get(pinned[i]);
        uint32_t running = shell_state_count_app_windows(st, pinned[i]);
        int32_t iy = base_y + (int32_t)i * (item + gui_dp_to_px(4, sc));
        if (iy + item > h - pad_y - 2 * item - gui_dp_to_px(12, sc)) {
            break;
        }
        gui_m3_icon_button_t abtn = {
            .x = bx, .y = iy, .w = item, .h = item,
            .icon = app->icon,
            .variant = running > 0u ? GUI_M3_ICON_BTN_TONAL : GUI_M3_ICON_BTN_STANDARD,
            .state = running > 0u ? GUI_M3_STATE_SELECTED : 0u,
        };
        gui_m3_icon_button_draw(dst, t, &abtn);
    }

    /* Bottom Split toggle + Overview button */
    gui_m3_icon_button_t sbtn = {
        .x = bx, .y = h - pad_y - 2 * item - gui_dp_to_px(6, sc), .w = item, .h = item,
        .icon = GFX_ICON_SPLIT,
        .variant = st->compact_split ? GUI_M3_ICON_BTN_FILLED : GUI_M3_ICON_BTN_TONAL,
        .state = st->compact_split ? GUI_M3_STATE_SELECTED : 0u,
    };
    gui_m3_icon_button_draw(dst, t, &sbtn);

    gui_m3_icon_button_t obtn = {
        .x = bx, .y = h - pad_y - item, .w = item, .h = item,
        .icon = GFX_ICON_OVERVIEW,
        .variant = GUI_M3_ICON_BTN_TONAL,
        .state = (st->active_overlay == SHELL_OVERLAY_OVERVIEW) ? GUI_M3_STATE_SELECTED : 0u,
    };
    gui_m3_icon_button_draw(dst, t, &obtn);
}

static void render_mobile_navbar(gfx_surface_t *dst, const shell_state_t *st)
{
    const gui_m3_theme_t *t = &st->theme;
    const gfx_color_scheme_t *c = &t->scheme;
    uint32_t sc = st->scale_pct;
    int32_t w = dst->width;
    int32_t h = dst->height;
    int32_t third = w / 3;
    int32_t isz = gui_dp_to_px(22, sc);

    fill_solid(dst, c->surface_container);
    gfx_m3_fill_rect(dst, 0, 0, w, 1, c->outline_variant);

    /* Left: Back */
    gfx_cjk_draw_text(dst, "<", third / 2 - gui_dp_to_px(4, sc), (h - gui_dp_to_px(16, sc)) / 2, sc, c->on_surface);

    /* Center: Home pill */
    int32_t pill_w = gui_dp_to_px(56, sc);
    int32_t pill_h = gui_dp_to_px(18, sc);
    gfx_m3_fill_rrect(dst, w / 2 - pill_w / 2, (h - pill_h) / 2, pill_w, pill_h,
                      pill_h / 2, c->primary_container);

    /* Right: Overview (layers) */
    gfx_draw_icon(dst, GFX_ICON_OVERVIEW, 2 * third + third / 2 - isz / 2, (h - isz) / 2,
                  isz, (st->active_overlay == SHELL_OVERLAY_OVERVIEW) ? c->primary : c->on_surface);
}

static void render_mobile_home(gfx_surface_t *dst, const shell_state_t *st)
{
    const gui_m3_theme_t *t = &st->theme;
    const gfx_color_scheme_t *c = &t->scheme;
    uint32_t sc = st->scale_pct;
    int32_t w = dst->width;
    int32_t h = dst->height;
    int32_t pad = gui_dp_to_px(16, sc);

    /* Widget-only Home (locked UX rule #3: NO flat app grid) */
    fill_solid(dst, c->surface);

    /* 1. Clock card */
    gui_m3_card_t clk = {
        .x = pad, .y = gui_dp_to_px(16, sc), .w = w - 2 * pad, .h = gui_dp_to_px(110, sc),
        .variant = GUI_M3_CARD_FILLED,
        .title = st->clock_hhmm,
        .subtitle = "Craton OS01",
        .state = 0u,
    };
    gui_m3_card_draw(dst, t, &clk);

    char scale_tag[32];
    snprintf(scale_tag, sizeof(scale_tag), "OS01_SCALE %u%%", (unsigned)st->scale_pct);
    gfx_cjk_draw_text(dst, scale_tag, pad + gui_dp_to_px(16, sc),
                      gui_dp_to_px(92, sc), sc, c->primary);

    /* 2. Live Monitor Widget card */
    gui_m3_card_t mon = {
        .x = pad, .y = gui_dp_to_px(140, sc), .w = w - 2 * pad, .h = gui_dp_to_px(110, sc),
        .variant = GUI_M3_CARD_ELEVATED,
        .title = "系统监控",
        .subtitle = "CPU / 内存实时占用",
        .state = 0u,
    };
    gui_m3_card_draw(dst, t, &mon);
    gui_m3_progress_t cpu_p = {
        .x = pad + gui_dp_to_px(16, sc), .y = gui_dp_to_px(208, sc),
        .w = w - 2 * pad - gui_dp_to_px(32, sc), .h = gui_dp_to_px(6, sc),
        .style = GUI_M3_PROGRESS_LINEAR, .permille = st->cpu_permille,
    };
    gui_m3_progress_draw(dst, t, &cpu_p);
    gui_m3_progress_t mem_p = {
        .x = pad + gui_dp_to_px(16, sc), .y = gui_dp_to_px(228, sc),
        .w = w - 2 * pad - gui_dp_to_px(32, sc), .h = gui_dp_to_px(6, sc),
        .style = GUI_M3_PROGRESS_LINEAR, .permille = st->mem_permille,
    };
    gui_m3_progress_draw(dst, t, &mem_p);

    /* 3. Storage & SSH Widget card */
    gui_m3_card_t sto = {
        .x = pad, .y = gui_dp_to_px(264, sc), .w = w - 2 * pad, .h = gui_dp_to_px(96, sc),
        .variant = GUI_M3_CARD_OUTLINED,
        .title = "存储与服务",
        .subtitle = st->usb_mounted ? "USB MSC: 已挂载  |  SSH: 运行中"
                                    : "USB MSC: 未挂载  |  SSH: 就绪",
        .state = 0u,
    };
    gui_m3_card_draw(dst, t, &sto);

    /* 4. Bottom Mobile Dock (unified 16dp squircle icons: All Apps + 3 pinned apps) */
    int32_t dock_h = gui_dp_to_px(72, sc);
    int32_t dock_y = h - dock_h - gui_dp_to_px(12, sc);
    int32_t dock_rad = gui_dp_to_px(GFX_RADIUS_SHEET, sc);
    gfx_m3_fill_rrect(dst, pad, dock_y, w - 2 * pad, dock_h, dock_rad, c->surface_container_high);

    static const gfx_icon_id_t dock_icons[4] = {
        GFX_ICON_APPS, GFX_ICON_TERMINAL, GFX_ICON_MONITOR, GFX_ICON_FILES
    };
    int32_t col_w = (w - 2 * pad) / 4;
    int32_t sq = gui_dp_to_px(52, sc);
    int32_t sq_rad = gui_dp_to_px(GFX_RADIUS_MOBILE_ICON, sc);
    int32_t isz = gui_dp_to_px(24, sc);
    for (int i = 0; i < 4; i++) {
        int32_t ix = pad + i * col_w + (col_w - sq) / 2;
        int32_t iy = dock_y + (dock_h - sq) / 2;
        gfx_m3_fill_rrect(dst, ix, iy, sq, sq, sq_rad,
                          (i == 0) ? c->primary : c->primary_container);
        gfx_draw_icon(dst, dock_icons[i], ix + (sq - isz) / 2, iy + (sq - isz) / 2,
                      isz, (i == 0) ? c->on_primary : c->on_primary_container);
    }
}

static void render_overlay_launcher(gfx_surface_t *dst, const shell_state_t *st)
{
    const gui_m3_theme_t *t = &st->theme;
    const gfx_color_scheme_t *c = &t->scheme;
    uint32_t sc = st->scale_pct;
    int32_t w = dst->width;
    int32_t h = dst->height;
    int32_t pad = gui_dp_to_px(16, sc);
    int32_t rad = gui_dp_to_px(GFX_RADIUS_SHEET, sc);

    fill_solid(dst, c->surface);
    gfx_m3_draw_shadow(dst, 2, 2, w - 4, h - 4, rad, GFX_ELEVATION_2, st->dark_mode ? 1 : 0);
    gfx_m3_fill_rrect(dst, 0, 0, w, h, rad, c->surface_container_high);
    gfx_m3_stroke_rrect(dst, 0, 0, w, h, rad, 1, c->outline_variant);

    /* 1. SearchBar */
    gui_m3_search_bar_t sb = {
        .x = pad, .y = pad, .w = w - 2 * pad, .h = gui_dp_to_px(40, sc),
        .placeholder = "搜索应用 · Enter 打开",
        .query = st->search_query,
        .state = GUI_M3_STATE_FOCUSED,
    };
    gui_m3_search_bar_draw(dst, t, &sb);

    /* 2. Section label + 3-column app grid */
    gfx_cjk_draw_text(dst, "所有应用", pad, gui_dp_to_px(64, sc), sc, c->on_surface_variant);

    shell_app_id_t ids[SHELL_APP_COUNT];
    size_t n = shell_app_filter(st->search_query, ids, SHELL_APP_COUNT);
    int32_t grid_top = gui_dp_to_px(84, sc);
    int32_t cell_w = (w - 2 * pad) / 3;
    int32_t cell_h = gui_dp_to_px(84, sc);
    int32_t icon_box = gui_dp_to_px(48, sc);
    int32_t icon_rad = gui_dp_to_px(GFX_RADIUS_MOBILE_ICON, sc);
    int32_t isz = gui_dp_to_px(24, sc);

    if (n == 0u) {
        int32_t mw = gfx_cjk_measure_text("未找到应用", sc);
        gfx_cjk_draw_text(dst, "未找到应用", (w - mw) / 2, h / 2, sc, c->on_surface_variant);
    } else {
        for (size_t i = 0; i < n; i++) {
            const shell_app_desc_t *app = shell_app_get(ids[i]);
            int32_t col = (int32_t)(i % 3u);
            int32_t row = (int32_t)(i / 3u);
            int32_t cx = pad + col * cell_w;
            int32_t cy = grid_top + row * cell_h;
            bool focused = ((int32_t)i == st->launcher_focus_idx);
            if (focused) {
                gfx_m3_fill_rrect(dst, cx + 4, cy + 2, cell_w - 8, cell_h - 4,
                                  gui_dp_to_px(12, sc), c->secondary_container);
            }
            int32_t bx = cx + (cell_w - icon_box) / 2;
            int32_t by = cy + gui_dp_to_px(6, sc);
            gfx_m3_fill_rrect(dst, bx, by, icon_box, icon_box, icon_rad, c->primary_container);
            gfx_draw_icon(dst, app->icon, bx + (icon_box - isz) / 2, by + (icon_box - isz) / 2,
                          isz, c->on_primary_container);
            int32_t lw = gfx_cjk_measure_text(app->label, sc);
            gfx_cjk_draw_text(dst, app->label, cx + (cell_w - lw) / 2,
                              by + icon_box + gui_dp_to_px(6, sc), sc, c->on_surface);
        }
    }

    /* 3. Footer action bar */
    int32_t foot_y = h - gui_dp_to_px(48, sc);
    gfx_m3_fill_rect(dst, pad, foot_y - gui_dp_to_px(8, sc), w - 2 * pad, 1, c->outline_variant);
    if (st->form_factor == SHELL_FORM_DESKTOP) {
        gfx_m3_fill_circle(dst, pad + gui_dp_to_px(14, sc), foot_y + gui_dp_to_px(16, sc),
                           gui_dp_to_px(14, sc), c->primary);
        gfx_cjk_draw_text(dst, "Craton OS01", pad + gui_dp_to_px(36, sc),
                          foot_y + gui_dp_to_px(8, sc), sc, c->on_surface);
    }
    int32_t btn_h = gui_dp_to_px(32, sc);
    int32_t pwr_w = gui_dp_to_px(36, sc);
    gui_m3_icon_button_t pwr = {
        .x = w - pad - pwr_w, .y = foot_y, .w = pwr_w, .h = btn_h,
        .icon = GFX_ICON_POWER,
        .variant = st->power_confirm_pending ? GUI_M3_ICON_BTN_FILLED : GUI_M3_ICON_BTN_OUTLINED,
        .state = 0u,
    };
    gui_m3_icon_button_draw(dst, t, &pwr);

    int32_t cursor_x = pwr.x - gui_dp_to_px(8, sc);
    if (st->form_factor == SHELL_FORM_COMPACT) {
        int32_t split_w = gui_dp_to_px(84, sc);
        gui_m3_button_t spb = {
            .x = cursor_x - split_w, .y = foot_y, .w = split_w, .h = btn_h,
            .label = "并排平铺", .icon = GFX_ICON_COUNT,
            .variant = GUI_M3_BTN_TONAL, .state = 0u,
        };
        gui_m3_button_draw(dst, t, &spb);
        cursor_x = spb.x - gui_dp_to_px(8, sc);
    }
    int32_t term_w = gui_dp_to_px(84, sc);
    gui_m3_button_t tb = {
        .x = cursor_x - term_w, .y = foot_y, .w = term_w, .h = btn_h,
        .label = "+ 终端", .icon = GFX_ICON_COUNT,
        .variant = GUI_M3_BTN_TONAL, .state = 0u,
    };
    gui_m3_button_draw(dst, t, &tb);
}

static void render_overlay_overview(gfx_surface_t *dst, const shell_state_t *st)
{
    const gui_m3_theme_t *t = &st->theme;
    const gfx_color_scheme_t *c = &t->scheme;
    uint32_t sc = st->scale_pct;
    int32_t w = dst->width;
    int32_t h = dst->height;
    int32_t pad = gui_dp_to_px(16, sc);
    int32_t rad = gui_dp_to_px(GFX_RADIUS_SHEET, sc);

    fill_solid(dst, c->surface);
    gfx_m3_fill_rrect(dst, 0, 0, w, h, rad, c->surface_container);
    gfx_m3_stroke_rrect(dst, 0, 0, w, h, rad, 1, c->outline_variant);

    /* Header */
    int32_t hdr_y = gui_dp_to_px(12, sc);
    char hdr_buf[64];
    snprintf(hdr_buf, sizeof(hdr_buf), "正在运行的应用 (%u)", (unsigned)st->window_count);
    gfx_draw_icon(dst, GFX_ICON_OVERVIEW, pad, hdr_y + gui_dp_to_px(6, sc),
                  gui_dp_to_px(20, sc), c->primary);
    gfx_cjk_draw_text(dst, hdr_buf, pad + gui_dp_to_px(28, sc),
                      hdr_y + gui_dp_to_px(8, sc), sc, c->on_surface);

    int32_t btn_h = gui_dp_to_px(32, sc);
    int32_t btn_w = gui_dp_to_px(88, sc);
    gui_m3_button_t close_all = {
        .x = w - pad - btn_w, .y = hdr_y, .w = btn_w, .h = btn_h,
        .label = "全部关闭", .icon = GFX_ICON_COUNT,
        .variant = GUI_M3_BTN_OUTLINED, .state = 0u,
    };
    gui_m3_button_draw(dst, t, &close_all);

    gui_m3_button_t show_desk = {
        .x = close_all.x - gui_dp_to_px(8, sc) - btn_w, .y = hdr_y, .w = btn_w, .h = btn_h,
        .label = "显示桌面", .icon = GFX_ICON_COUNT,
        .variant = GUI_M3_BTN_TONAL, .state = 0u,
    };
    gui_m3_button_draw(dst, t, &show_desk);

    if (st->window_count == 0u) {
        int32_t mw = gfx_cjk_measure_text("暂无运行中的应用", sc);
        gfx_cjk_draw_text(dst, "暂无运行中的应用", (w - mw) / 2,
                          h / 2 - gui_dp_to_px(18, sc), sc, c->on_surface_variant);
        int32_t eb_w = gui_dp_to_px(120, sc);
        int32_t eb_h = gui_dp_to_px(36, sc);
        gui_m3_button_t eb = {
            .x = (w - eb_w) / 2, .y = h / 2 + gui_dp_to_px(12, sc), .w = eb_w, .h = eb_h,
            .label = "打开终端", .icon = GFX_ICON_COUNT,
            .variant = GUI_M3_BTN_FILLED, .state = 0u,
        };
        gui_m3_button_draw(dst, t, &eb);
        return;
    }

    int32_t cols = (st->form_factor == SHELL_FORM_DESKTOP) ? 3
                   : (st->form_factor == SHELL_FORM_COMPACT ? 2 : 1);
    int32_t gap = gui_dp_to_px(12, sc);
    int32_t card_w = (w - 2 * pad - (cols - 1) * gap) / cols;
    int32_t card_h = gui_dp_to_px(120, sc);
    int32_t grid_top = gui_dp_to_px(56, sc);
    int32_t win_rad = gui_dp_to_px(GFX_RADIUS_WINDOW, sc); /* Fluent 8dp window corner radius */
    int32_t close_sz = gui_dp_to_px(28, sc);

    for (uint32_t i = 0; i < st->window_count; i++) {
        const wm_shell_window_info_t *wi = &st->windows[i];
        int32_t col = (int32_t)(i % (uint32_t)cols);
        int32_t row = (int32_t)(i / (uint32_t)cols);
        int32_t cx = pad + col * (card_w + gap);
        int32_t cy = grid_top + row * (card_h + gap);
        if (cy + card_h > h) {
            break;
        }
        bool focused = (wi->handle == st->focused_handle);
        /* Elevated surface_container_high for focused card — NO dark focus border */
        gfx_m3_fill_rrect(dst, cx, cy, card_w, card_h, win_rad,
                          focused ? c->surface_container_high : c->surface_container_low);
        gfx_m3_stroke_rrect(dst, cx, cy, card_w, card_h, win_rad, 1, c->outline_variant);

        shell_app_id_t aid = shell_app_match_title(wi->title);
        gfx_icon_id_t ic = (aid < SHELL_APP_COUNT) ? g_shell_apps[aid].icon : GFX_ICON_APPS;
        gfx_draw_icon(dst, ic, cx + gui_dp_to_px(10, sc), cy + gui_dp_to_px(10, sc),
                      gui_dp_to_px(20, sc), c->primary);
        gfx_cjk_draw_text(dst, wi->title, cx + gui_dp_to_px(36, sc),
                          cy + gui_dp_to_px(12, sc), sc, c->on_surface);

        gui_m3_icon_button_t cb = {
            .x = cx + card_w - close_sz - gui_dp_to_px(6, sc),
            .y = cy + gui_dp_to_px(6, sc),
            .w = close_sz, .h = close_sz,
            .icon = GFX_ICON_CLOSE,
            .variant = GUI_M3_ICON_BTN_STANDARD, .state = 0u,
        };
        gui_m3_icon_button_draw(dst, t, &cb);

        /* Preview area */
        int32_t pv_y = cy + gui_dp_to_px(40, sc);
        gfx_m3_fill_rrect(dst, cx + gui_dp_to_px(10, sc), pv_y,
                          card_w - gui_dp_to_px(20, sc), card_h - gui_dp_to_px(50, sc),
                          gui_dp_to_px(6, sc), c->surface);
        char meta[64];
        snprintf(meta, sizeof(meta), "%s · %ux%u",
                 mode_label(wi->mode), (unsigned)wi->frame_w, (unsigned)wi->frame_h);
        gfx_cjk_draw_text(dst, meta, cx + gui_dp_to_px(18, sc),
                          pv_y + gui_dp_to_px(14, sc), sc, c->on_surface_variant);
    }
}

static void draw_control_pill_slider(gfx_surface_t *dst,
                                     const gfx_color_scheme_t *c,
                                     uint32_t sc,
                                     shell_rect_t r,
                                     gfx_icon_id_t icon,
                                     const char *label,
                                     int32_t min_val,
                                     int32_t max_val,
                                     int32_t val)
{
    int32_t bar_h = gui_dp_to_px(32, sc);
    int32_t bar_y = r.y + (r.h - bar_h) / 2;
    int32_t rad = bar_h / 2;

    gfx_m3_fill_rrect(dst, r.x, bar_y, r.w, bar_h, rad, c->surface_container_highest);

    int32_t span = max_val - min_val;
    int32_t clamped = val < min_val ? min_val : (val > max_val ? max_val : val);
    int32_t fill_w = (span > 0) ? (int32_t)(((int64_t)(clamped - min_val) * r.w) / span) : 0;
    if (fill_w < bar_h) fill_w = bar_h;
    if (fill_w > r.w) fill_w = r.w;
    gfx_m3_fill_rrect(dst, r.x, bar_y, fill_w, bar_h, rad, c->primary);

    int32_t isz = gui_dp_to_px(16, sc);
    int32_t text_y = bar_y + (bar_h - gui_dp_to_px(16, sc)) / 2;
    gfx_draw_icon(dst, icon, r.x + gui_dp_to_px(12, sc),
                  bar_y + (bar_h - isz) / 2, isz, c->on_primary);
    gfx_cjk_draw_text(dst, label, r.x + gui_dp_to_px(34, sc), text_y, sc, c->on_primary);

    char pct_buf[16];
    snprintf(pct_buf, sizeof(pct_buf), "%d%%", (int)clamped);
    int32_t pw = gfx_cjk_measure_text(pct_buf, sc);
    int32_t px = r.x + r.w - gui_dp_to_px(12, sc) - pw;
    uint32_t pfg = (px >= r.x + fill_w - gui_dp_to_px(4, sc)) ? c->on_surface : c->on_primary;
    gfx_cjk_draw_text(dst, pct_buf, px, text_y, sc, pfg);
}

static void render_overlay_control(gfx_surface_t *dst, const shell_state_t *st)
{
    const gui_m3_theme_t *t = &st->theme;
    const gfx_color_scheme_t *c = &t->scheme;
    uint32_t sc = st->scale_pct;
    int32_t w = dst->width;
    int32_t h = dst->height;
    int32_t pad = gui_dp_to_px(16, sc);
    int32_t rad = gui_dp_to_px(GFX_RADIUS_SHEET, sc);

    fill_solid(dst, c->surface);
    gfx_m3_draw_shadow(dst, 2, 2, w - 4, h - 4, rad, GFX_ELEVATION_2, st->dark_mode ? 1 : 0);
    gfx_m3_fill_rrect(dst, 0, 0, w, h, rad, c->surface_container_high);
    gfx_m3_stroke_rrect(dst, 0, 0, w, h, rad, 1, c->outline_variant);

    /* 1. 2x2 Quick tiles (Shell 03: 2-line title + subtle status subtitle) */
    int32_t gap = gui_dp_to_px(8, sc);
    int32_t tile_w = (w - 2 * pad - gap) / 2;
    int32_t tile_h = gui_dp_to_px(56, sc);
    int32_t tile_top = gui_dp_to_px(16, sc);
    int32_t tile_rad = gui_dp_to_px(20, sc);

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
        int col = i % 2;
        int row = i / 2;
        int32_t tx = pad + col * (tile_w + gap);
        int32_t ty = tile_top + row * (tile_h + gap);
        gfx_m3_fill_rrect(dst, tx, ty, tile_w, tile_h, tile_rad,
                          t_on[i] ? c->primary_container : c->surface_container);
        uint32_t fg = t_on[i] ? c->on_primary_container : c->on_surface;
        uint32_t sub_fg = t_on[i] ? c->on_primary_container : c->on_surface_variant;
        gfx_draw_icon(dst, t_icons[i], tx + gui_dp_to_px(14, sc),
                      ty + (tile_h - gui_dp_to_px(16, sc)) / 2,
                      gui_dp_to_px(16, sc), fg);
        gfx_cjk_draw_text(dst, t_labels[i], tx + gui_dp_to_px(38, sc),
                          ty + gui_dp_to_px(11, sc), sc, fg);
        gfx_cjk_draw_text(dst, t_subs[i], tx + gui_dp_to_px(38, sc),
                          ty + gui_dp_to_px(29, sc), sc, sub_fg);
    }

    /* 2. 4 Seed color dots */
    int32_t seed_y = gui_dp_to_px(148, sc);
    int32_t dot_sz = gui_dp_to_px(28, sc);
    int32_t dot_gap = gui_dp_to_px(12, sc);
    for (int i = 0; i < (int)GFX_SEED_COUNT; i++) {
        const gfx_color_scheme_t *ps = gfx_palette_get((gfx_seed_t)i, st->dark_mode ? 1 : 0);
        int32_t cx = pad + i * (dot_sz + dot_gap) + dot_sz / 2;
        int32_t cy = seed_y + dot_sz / 2;
        gfx_m3_fill_circle(dst, cx, cy, dot_sz / 2, ps->primary);
        if ((int)st->seed == i) {
            gfx_m3_stroke_rrect(dst, pad + i * (dot_sz + dot_gap) - 2, seed_y - 2,
                                dot_sz + 4, dot_sz + 4, (dot_sz + 4) / 2, 2, c->on_surface);
        }
    }

    /* 3. Shell 03 thick pill-bar sliders (Brightness & Volume) */
    shell_rect_t br_r = shell_geom_control_slider_brightness(st);
    draw_control_pill_slider(dst, c, sc, br_r, GFX_ICON_BRIGHTNESS, "亮度",
                             20, 100, st->brightness_pct);

    shell_rect_t vol_r = shell_geom_control_slider_volume(st);
    draw_control_pill_slider(dst, c, sc, vol_r, GFX_ICON_VOLUME, "音量",
                             0, 100, st->volume_pct);

    /* 4. HiDPI scale pills (soft surface_container backdrop, no harsh black border) */
    shell_rect_t seg_r = shell_geom_control_scale_segmented(st);
    int32_t sel_scale = 0;
    if (st->scale_pct >= 188u) sel_scale = 3;
    else if (st->scale_pct >= 138u) sel_scale = 2;
    else if (st->scale_pct >= 112u) sel_scale = 1;
    gfx_m3_fill_rrect(dst, seg_r.x, seg_r.y, seg_r.w, seg_r.h, seg_r.h / 2,
                      c->surface_container);
    static const char *scale_labels[4] = { "100%", "125%", "150%", "200%" };
    int32_t seg_w = seg_r.w / 4;
    for (int i = 0; i < 4; i++) {
        int32_t sx = seg_r.x + i * seg_w;
        int32_t sw = (i == 3) ? (seg_r.x + seg_r.w - sx) : seg_w;
        bool active = (i == sel_scale);
        if (active) {
            int32_t inset = gui_dp_to_px(3, sc);
            gfx_m3_fill_rrect(dst, sx + inset, seg_r.y + inset,
                              sw - 2 * inset, seg_r.h - 2 * inset,
                              (seg_r.h - 2 * inset) / 2, c->primary_container);
        }
        int32_t lw = gfx_cjk_measure_text(scale_labels[i], sc);
        gfx_cjk_draw_text(dst, scale_labels[i], sx + (sw - lw) / 2,
                          seg_r.y + (seg_r.h - gui_dp_to_px(16, sc)) / 2, sc,
                          active ? c->on_primary_container : c->on_surface_variant);
    }

    /* 5. Notifications header + rounded card items */
    int32_t ny = gui_dp_to_px(344, sc);
    gfx_cjk_draw_text(dst, "通知", pad, ny, sc, c->on_surface_variant);
    gfx_cjk_draw_text(dst, "全部清除", w - pad - gui_dp_to_px(64, sc), ny, sc, c->primary);
    for (uint32_t i = 0; i < st->notif_count && i < 2u; i++) {
        int32_t card_y = ny + gui_dp_to_px(24, sc) + (int32_t)i * gui_dp_to_px(48, sc);
        int32_t card_h = gui_dp_to_px(42, sc);
        if (card_y + card_h > h - gui_dp_to_px(8, sc)) break;
        gfx_m3_fill_rrect(dst, pad, card_y, w - 2 * pad, card_h,
                          gui_dp_to_px(14, sc), c->surface_container);
        gfx_cjk_draw_text(dst, st->notifs[i].body,
                          pad + gui_dp_to_px(12, sc),
                          card_y + (card_h - gui_dp_to_px(16, sc)) / 2,
                          sc, c->on_surface);
    }
}

void shell_render_surface(gfx_surface_t *dst, const shell_state_t *st,
                          shell_surface_slot_t slot)
{
    if (!dst || !dst->pixels || dst->width <= 0 || dst->height <= 0 || !st) {
        return;
    }
    gfx_clear_clip(dst);

    switch (slot) {
    case SHELL_SURFACE_TOPBAR:
        render_topbar(dst, st);
        break;
    case SHELL_SURFACE_PRIMARY_BAR:
        if (st->form_factor == SHELL_FORM_DESKTOP) {
            int32_t pill_h = gui_dp_to_px(GFX_CHROME_SHELF_H, st->scale_pct);
            if (pill_h > dst->height) pill_h = dst->height;
            render_desktop_dock(dst, st);
            apply_rounded_alpha_mask(dst, 0, 0, dst->width, pill_h,
                                     gui_dp_to_px(GFX_RADIUS_SHEET, st->scale_pct));
        } else if (st->form_factor == SHELL_FORM_COMPACT) {
            render_compact_rail(dst, st);
        } else {
            render_mobile_navbar(dst, st);
        }
        break;
    case SHELL_SURFACE_STATUS_PILL:
        render_desktop_status_pill(dst, st);
        apply_rounded_alpha_mask(dst, 0, 0, dst->width, dst->height,
                                 gui_dp_to_px(22, st->scale_pct));
        break;
    case SHELL_SURFACE_MOBILE_HOME:
        render_mobile_home(dst, st);
        break;
    case SHELL_SURFACE_OVERLAY:
        if (st->active_overlay == SHELL_OVERLAY_LAUNCHER) {
            render_overlay_launcher(dst, st);
        } else if (st->active_overlay == SHELL_OVERLAY_OVERVIEW) {
            render_overlay_overview(dst, st);
        } else if (st->active_overlay == SHELL_OVERLAY_CONTROL) {
            render_overlay_control(dst, st);
        }
        if (st->snackbar_visible && st->active_overlay != SHELL_OVERLAY_NONE) {
            uint32_t sc = st->scale_pct;
            int32_t sh = gui_dp_to_px(36, sc);
            int32_t pad = gui_dp_to_px(12, sc);
            gui_m3_snackbar_t sn = {
                .x = pad, .y = dst->height - sh - pad,
                .w = dst->width - 2 * pad, .h = sh,
                .message = st->snackbar_text, .action_label = NULL,
                .visible = 1,
            };
            gui_m3_snackbar_draw(dst, &st->theme, &sn);
        }
        if (st->active_overlay != SHELL_OVERLAY_NONE) {
            apply_rounded_alpha_mask(dst, 0, 0, dst->width, dst->height,
                                     gui_dp_to_px(GFX_RADIUS_SHEET, st->scale_pct));
        }
        break;
    default:
        break;
    }
}
