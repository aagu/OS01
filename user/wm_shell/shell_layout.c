#include "shell_layout.h"
#include <ui/theme.h>

#include <string.h>

static int32_t i32_min(int32_t a, int32_t b) { return a < b ? a : b; }
static int32_t i32_max(int32_t a, int32_t b) { return a > b ? a : b; }

static uint32_t clamp_dim(int32_t v, int32_t min_v, int32_t max_v)
{
    if (max_v < 1) {
        return 1u;
    }
    if (min_v > max_v) {
        min_v = max_v;
    }
    if (v < min_v) {
        v = min_v;
    }
    if (v > max_v) {
        v = max_v;
    }
    return (uint32_t)v;
}

shell_form_factor_t shell_layout_derive_form_factor(uint32_t screen_w, uint32_t scale_pct)
{
    uint32_t s = ui_clamp_scale_pct(scale_pct);
    uint64_t logical_w = ((uint64_t)screen_w * 100ull) / (uint64_t)s;
    if (logical_w >= 1024ull) {
        return SHELL_FORM_DESKTOP;
    }
    if (logical_w >= 600ull) {
        return SHELL_FORM_COMPACT;
    }
    return SHELL_FORM_MOBILE;
}

void shell_layout_compute_chrome(uint32_t screen_w, uint32_t screen_h,
                                 uint32_t scale_pct, shell_form_factor_t form_factor,
                                 shell_chrome_layout_t *out)
{
    uint32_t s = ui_clamp_scale_pct(scale_pct);
    int32_t sw = (int32_t)(screen_w > 0u ? screen_w : 1280u);
    int32_t sh = (int32_t)(screen_h > 0u ? screen_h : 720u);

    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->screen_w = (uint32_t)sw;
    out->screen_h = (uint32_t)sh;
    out->scale_pct = s;
    out->form_factor = form_factor;

    if (form_factor == SHELL_FORM_DESKTOP) {
        int32_t pill_h = (int32_t)clamp_dim(ui_dp_to_px(GFX_CHROME_SHELF_H, s), 24, sh / 3);
        int32_t cushion_h = ui_dp_to_px(8, s);
        int32_t dock_h = (int32_t)clamp_dim(pill_h + cushion_h, 28, sh / 2);
        /* Prototype Shell 03 Dock: Launcher(40) + 3 pinned(40) + divider + Overview(40) */
        int32_t dock_w = (int32_t)clamp_dim(ui_dp_to_px(258, s), 160, sw - ui_dp_to_px(32, s));
        int32_t dock_left = i32_max(0, (sw - dock_w) / 2);

        int32_t sp_w = (int32_t)clamp_dim(ui_dp_to_px(148, s), 80, sw / 3);
        int32_t sp_h = (int32_t)clamp_dim(ui_dp_to_px(44, s), 24, sh / 4);
        int32_t sp_mr = i32_min(ui_dp_to_px(14, s), i32_max(0, sw - sp_w));
        int32_t sp_mb = i32_min(ui_dp_to_px(12, s), i32_max(0, sh - sp_h));

        /* 1. No TopBar on Desktop (aligned with Shell 03 prototype; status + clock live in status_pill) */

        /* 2. Floating Dock (margin_bottom=0, height=exclusive_zone=dp(62), input_rect=dp(54)) */
        shell_surface_spec_t *dk = &out->chrome[SHELL_SURFACE_PRIMARY_BAR];
        dk->active = true;
        dk->width = (uint32_t)dock_w;
        dk->height = (uint32_t)dock_h;
        dk->params.layer = WM_LAYER_TOP;
        dk->params.anchor = WM_LAYER_ANCHOR_BOTTOM | WM_LAYER_ANCHOR_LEFT;
        dk->params.margin_left = (uint32_t)dock_left;
        dk->params.margin_bottom = 0u;
        dk->params.zone_edge = WM_LAYER_ANCHOR_BOTTOM;
        dk->params.exclusive_zone = (uint32_t)dock_h;
        dk->params.keyboard_interactivity = WM_KEYBOARD_ON_DEMAND;
        dk->has_input_rect = true;
        dk->input_x = 0u;
        dk->input_y = 0u;
        dk->input_w = (uint32_t)dock_w;
        dk->input_h = (uint32_t)i32_min(pill_h, dock_h);
        dk->title = "wm_shell.dock";

        /* 3. Bottom-right Status Pill (independent, exclusive_zone=0) */
        shell_surface_spec_t *sp = &out->chrome[SHELL_SURFACE_STATUS_PILL];
        sp->active = true;
        sp->width = (uint32_t)sp_w;
        sp->height = (uint32_t)sp_h;
        sp->params.layer = WM_LAYER_TOP;
        sp->params.anchor = WM_LAYER_ANCHOR_BOTTOM | WM_LAYER_ANCHOR_RIGHT;
        sp->params.margin_right = (uint32_t)sp_mr;
        sp->params.margin_bottom = (uint32_t)sp_mb;
        sp->params.zone_edge = 0u;
        sp->params.exclusive_zone = 0u;
        sp->params.keyboard_interactivity = WM_KEYBOARD_NONE;
        sp->title = "wm_shell.status_pill";

        out->safe_area.x = ui_dp_to_px(16, s);
        out->safe_area.y = ui_dp_to_px(8, s);
        out->safe_area.w = i32_max(120, sw - ui_dp_to_px(32, s));
        out->safe_area.h = i32_max(120, sh - dock_h - ui_dp_to_px(16, s));
    } else if (form_factor == SHELL_FORM_COMPACT) {
        int32_t top_h = (int32_t)clamp_dim(ui_dp_to_px(GFX_CHROME_TOPBAR_H, s), 16, sh / 3);
        int32_t rail_w = (int32_t)clamp_dim(ui_dp_to_px(GFX_CHROME_RAIL_W, s), 32, sw / 3);
        int32_t rail_h = i32_max(1, sh - top_h);
        int32_t gap = ui_dp_to_px(GFX_CHROME_POPOVER_GAP, s);

        /* 1. TopBar */
        shell_surface_spec_t *tb = &out->chrome[SHELL_SURFACE_TOPBAR];
        tb->active = true;
        tb->width = (uint32_t)sw;
        tb->height = (uint32_t)top_h;
        tb->params.layer = WM_LAYER_TOP;
        tb->params.anchor = WM_LAYER_ANCHOR_TOP | WM_LAYER_ANCHOR_LEFT | WM_LAYER_ANCHOR_RIGHT;
        tb->params.zone_edge = WM_LAYER_ANCHOR_TOP;
        tb->params.exclusive_zone = (uint32_t)top_h;
        tb->params.keyboard_interactivity = WM_KEYBOARD_NONE;
        tb->title = "wm_shell.topbar";

        /* 2. Left NavigationRail */
        shell_surface_spec_t *rl = &out->chrome[SHELL_SURFACE_PRIMARY_BAR];
        rl->active = true;
        rl->width = (uint32_t)rail_w;
        rl->height = (uint32_t)rail_h;
        rl->params.layer = WM_LAYER_TOP;
        rl->params.anchor = WM_LAYER_ANCHOR_LEFT | WM_LAYER_ANCHOR_TOP;
        rl->params.margin_top = (uint32_t)top_h;
        rl->params.margin_left = 0u;
        rl->params.zone_edge = WM_LAYER_ANCHOR_LEFT;
        rl->params.exclusive_zone = (uint32_t)rail_w;
        rl->params.keyboard_interactivity = WM_KEYBOARD_ON_DEMAND;
        rl->title = "wm_shell.rail";

        /* Strict Compact 7" popover safe area: left>=76dp, top>=40dp, right>=8dp, bottom>=8dp */
        out->safe_area.x = rail_w + gap;
        out->safe_area.y = top_h + gap;
        out->safe_area.w = i32_max(120, sw - (rail_w + gap) - gap);
        out->safe_area.h = i32_max(120, sh - (top_h + gap) - gap);
    } else {
        /* SHELL_FORM_MOBILE */
        int32_t st_h = (int32_t)clamp_dim(ui_dp_to_px(GFX_CHROME_MOBILE_STATUS_H, s), 16, sh / 4);
        int32_t nb_h = (int32_t)clamp_dim(ui_dp_to_px(GFX_CHROME_SHELF_H, s), 24, sh / 4);
        int32_t home_h = i32_max(1, sh - st_h - nb_h);

        /* 1. Mobile StatusBar */
        shell_surface_spec_t *sb = &out->chrome[SHELL_SURFACE_TOPBAR];
        sb->active = true;
        sb->width = (uint32_t)sw;
        sb->height = (uint32_t)st_h;
        sb->params.layer = WM_LAYER_TOP;
        sb->params.anchor = WM_LAYER_ANCHOR_TOP | WM_LAYER_ANCHOR_LEFT | WM_LAYER_ANCHOR_RIGHT;
        sb->params.zone_edge = WM_LAYER_ANCHOR_TOP;
        sb->params.exclusive_zone = (uint32_t)st_h;
        sb->params.keyboard_interactivity = WM_KEYBOARD_NONE;
        sb->title = "wm_shell.status_bar";

        /* 2. Mobile Bottom NavigationBar */
        shell_surface_spec_t *nb = &out->chrome[SHELL_SURFACE_PRIMARY_BAR];
        nb->active = true;
        nb->width = (uint32_t)sw;
        nb->height = (uint32_t)nb_h;
        nb->params.layer = WM_LAYER_TOP;
        nb->params.anchor = WM_LAYER_ANCHOR_BOTTOM | WM_LAYER_ANCHOR_LEFT | WM_LAYER_ANCHOR_RIGHT;
        nb->params.zone_edge = WM_LAYER_ANCHOR_BOTTOM;
        nb->params.exclusive_zone = (uint32_t)nb_h;
        nb->params.keyboard_interactivity = WM_KEYBOARD_ON_DEMAND;
        nb->title = "wm_shell.nav_bar";

        /* 3. Mobile Widget-only Home (mapped on-demand only when visible_normal_count == 0) */
        shell_surface_spec_t *mh = &out->chrome[SHELL_SURFACE_MOBILE_HOME];
        mh->active = true;
        mh->width = (uint32_t)sw;
        mh->height = (uint32_t)home_h;
        mh->params.layer = WM_LAYER_TOP;
        mh->params.anchor = WM_LAYER_ANCHOR_TOP | WM_LAYER_ANCHOR_LEFT;
        mh->params.margin_top = (uint32_t)st_h;
        mh->params.margin_left = 0u;
        mh->params.zone_edge = 0u;
        mh->params.exclusive_zone = 0u;
        mh->params.keyboard_interactivity = WM_KEYBOARD_ON_DEMAND;
        mh->title = "wm_shell.mobile_home";

        out->safe_area.x = ui_dp_to_px(10, s);
        out->safe_area.y = st_h + ui_dp_to_px(6, s);
        out->safe_area.w = i32_max(120, sw - ui_dp_to_px(20, s));
        out->safe_area.h = i32_max(120, sh - st_h - nb_h - ui_dp_to_px(16, s));
    }
}

void shell_layout_compute_overlay(const shell_chrome_layout_t *chrome,
                                  shell_overlay_kind_t kind,
                                  shell_surface_spec_t *out)
{
    uint32_t s;
    int32_t sw, sh;

    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (!chrome || kind == SHELL_OVERLAY_NONE) {
        return;
    }

    s = chrome->scale_pct;
    sw = (int32_t)chrome->screen_w;
    sh = (int32_t)chrome->screen_h;

    out->active = true;
    out->params.layer = WM_LAYER_OVERLAY;
    out->params.flags = WM_SURFACE_FLAG_AUTO_DISMISS;
    out->params.zone_edge = 0u;
    out->params.exclusive_zone = 0u;

    if (chrome->form_factor == SHELL_FORM_DESKTOP) {
        if (kind == SHELL_OVERLAY_LAUNCHER) {
            int32_t mb = i32_min(ui_dp_to_px(70, s), i32_max(0, sh - 120));
            uint32_t w = clamp_dim(ui_dp_to_px(420, s), 120, sw - ui_dp_to_px(32, s));
            uint32_t h = clamp_dim(ui_dp_to_px(400, s), 120, sh - mb - ui_dp_to_px(48, s));
            out->width = w;
            out->height = h;
            /* BOTTOM only (no LEFT/RIGHT) lets wm_scene.c auto-center WM_LAYER_OVERLAY */
            out->params.anchor = WM_LAYER_ANCHOR_BOTTOM;
            out->params.margin_bottom = (uint32_t)mb;
            out->params.keyboard_interactivity = WM_KEYBOARD_EXCLUSIVE;
            out->title = "wm_shell.launcher";
        } else if (kind == SHELL_OVERLAY_CONTROL) {
            int32_t mb = i32_min(ui_dp_to_px(70, s), i32_max(0, sh - 120));
            int32_t mr = i32_min(ui_dp_to_px(14, s), i32_max(0, sw - 120));
            uint32_t w = clamp_dim(ui_dp_to_px(344, s), 120, sw - mr - ui_dp_to_px(14, s));
            uint32_t h = clamp_dim(ui_dp_to_px(468, s), 120, sh - mb - ui_dp_to_px(48, s));
            out->width = w;
            out->height = h;
            out->params.anchor = WM_LAYER_ANCHOR_BOTTOM | WM_LAYER_ANCHOR_RIGHT;
            out->params.margin_bottom = (uint32_t)mb;
            out->params.margin_right = (uint32_t)mr;
            out->params.keyboard_interactivity = WM_KEYBOARD_ON_DEMAND;
            out->title = "wm_shell.control";
        } else {
            /* SHELL_OVERLAY_OVERVIEW */
            int32_t mt = i32_min(ui_dp_to_px(40, s), i32_max(0, sh - 120));
            int32_t ml = i32_min(ui_dp_to_px(24, s), i32_max(0, sw - 120));
            uint32_t w = clamp_dim(sw - ui_dp_to_px(48, s), 120, sw - ml);
            uint32_t h = clamp_dim(sh - ui_dp_to_px(118, s), 120, sh - mt);
            out->width = w;
            out->height = h;
            out->params.anchor = WM_LAYER_ANCHOR_TOP | WM_LAYER_ANCHOR_LEFT;
            out->params.margin_top = (uint32_t)mt;
            out->params.margin_left = (uint32_t)ml;
            out->params.keyboard_interactivity = WM_KEYBOARD_ON_DEMAND;
            out->title = "wm_shell.overview";
        }
    } else if (chrome->form_factor == SHELL_FORM_COMPACT) {
        int32_t safe_x = chrome->safe_area.x;
        int32_t safe_y = chrome->safe_area.y;
        int32_t safe_w = chrome->safe_area.w;
        int32_t safe_h = chrome->safe_area.h;
        int32_t gap = ui_dp_to_px(GFX_CHROME_POPOVER_GAP, s);

        if (kind == SHELL_OVERLAY_LAUNCHER) {
            uint32_t w = clamp_dim(i32_min(ui_dp_to_px(356, s), safe_w), 120, sw - safe_x);
            uint32_t h = clamp_dim(i32_min(ui_dp_to_px(396, s), safe_h), 120, sh - safe_y);
            out->width = w;
            out->height = h;
            out->params.anchor = WM_LAYER_ANCHOR_TOP | WM_LAYER_ANCHOR_LEFT;
            out->params.margin_top = (uint32_t)safe_y;
            out->params.margin_left = (uint32_t)safe_x;
            out->params.keyboard_interactivity = WM_KEYBOARD_EXCLUSIVE;
            out->title = "wm_shell.launcher";
        } else if (kind == SHELL_OVERLAY_CONTROL) {
            int32_t mr = i32_min(gap, i32_max(0, sw - 120));
            uint32_t w = clamp_dim(i32_min(ui_dp_to_px(326, s), safe_w), 120, sw - mr);
            uint32_t h = clamp_dim(i32_min(ui_dp_to_px(424, s), safe_h), 120, sh - safe_y);
            out->width = w;
            out->height = h;
            out->params.anchor = WM_LAYER_ANCHOR_TOP | WM_LAYER_ANCHOR_RIGHT;
            out->params.margin_top = (uint32_t)safe_y;
            out->params.margin_right = (uint32_t)mr;
            out->params.keyboard_interactivity = WM_KEYBOARD_ON_DEMAND;
            out->title = "wm_shell.control";
        } else {
            /* SHELL_OVERLAY_OVERVIEW */
            uint32_t w = clamp_dim(safe_w, 120, sw - safe_x);
            uint32_t h = clamp_dim(safe_h, 120, sh - safe_y);
            out->width = w;
            out->height = h;
            out->params.anchor = WM_LAYER_ANCHOR_TOP | WM_LAYER_ANCHOR_LEFT;
            out->params.margin_top = (uint32_t)safe_y;
            out->params.margin_left = (uint32_t)safe_x;
            out->params.keyboard_interactivity = WM_KEYBOARD_ON_DEMAND;
            out->title = "wm_shell.overview";
        }
    } else {
        /* SHELL_FORM_MOBILE */
        int32_t ml = i32_min(ui_dp_to_px(10, s), i32_max(0, sw - 120));
        uint32_t full_w = clamp_dim(sw - 2 * ml, 120, sw - ml);

        if (kind == SHELL_OVERLAY_LAUNCHER) {
            int32_t mb = i32_min(ui_dp_to_px(62, s), i32_max(0, sh - 120));
            uint32_t h = clamp_dim(ui_dp_to_px(420, s), 120, sh - mb - ui_dp_to_px(52, s));
            out->width = full_w;
            out->height = h;
            out->params.anchor = WM_LAYER_ANCHOR_BOTTOM | WM_LAYER_ANCHOR_LEFT;
            out->params.margin_bottom = (uint32_t)mb;
            out->params.margin_left = (uint32_t)ml;
            out->params.keyboard_interactivity = WM_KEYBOARD_EXCLUSIVE;
            out->title = "wm_shell.launcher";
        } else if (kind == SHELL_OVERLAY_CONTROL) {
            int32_t mt = i32_min(ui_dp_to_px(42, s), i32_max(0, sh - 120));
            uint32_t h = clamp_dim(ui_dp_to_px(480, s), 120, sh - mt - ui_dp_to_px(62, s));
            out->width = full_w;
            out->height = h;
            out->params.anchor = WM_LAYER_ANCHOR_TOP | WM_LAYER_ANCHOR_LEFT;
            out->params.margin_top = (uint32_t)mt;
            out->params.margin_left = (uint32_t)ml;
            out->params.keyboard_interactivity = WM_KEYBOARD_ON_DEMAND;
            out->title = "wm_shell.control";
        } else {
            /* SHELL_OVERLAY_OVERVIEW */
            int32_t mt = i32_min(ui_dp_to_px(44, s), i32_max(0, sh - 120));
            uint32_t h = clamp_dim(sh - ui_dp_to_px(106, s), 120, sh - mt);
            out->width = full_w;
            out->height = h;
            out->params.anchor = WM_LAYER_ANCHOR_TOP | WM_LAYER_ANCHOR_LEFT;
            out->params.margin_top = (uint32_t)mt;
            out->params.margin_left = (uint32_t)ml;
            out->params.keyboard_interactivity = WM_KEYBOARD_ON_DEMAND;
            out->title = "wm_shell.overview";
        }
    }
}

void shell_layout_spec_to_wire_req(const shell_surface_spec_t *spec,
                                   wm_req_create_layer_surface_v2_t *out)
{
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (!spec || !spec->active) {
        return;
    }
    out->surface_id = 1u;
    out->width = spec->width;
    out->height = spec->height;
    out->flags = spec->params.flags;
    out->layer = spec->params.layer;
    out->exclusive_zone = spec->params.exclusive_zone;
    out->anchor = spec->params.anchor;
    out->margin_top = spec->params.margin_top;
    out->margin_left = spec->params.margin_left;
    out->margin_bottom = spec->params.margin_bottom;
    out->margin_right = spec->params.margin_right;
    out->zone_edge = spec->params.zone_edge;
    out->keyboard_interactivity = spec->params.keyboard_interactivity;
    if (spec->title) {
        size_t len = strlen(spec->title);
        if (len >= sizeof(out->title)) {
            len = sizeof(out->title) - 1u;
        }
        memcpy(out->title, spec->title, len);
        out->title[len] = '\0';
    }
}

void shell_budget_init(shell_budget_t *b, uint64_t max_bytes)
{
    if (!b) {
        return;
    }
    b->used_bytes = 0ull;
    b->max_bytes = (max_bytes > 0ull) ? max_bytes : (uint64_t)SHELL_BUDGET_MAX_BYTES;
}

uint64_t shell_budget_surface_bytes(uint32_t w, uint32_t h)
{
    return 2ull * (uint64_t)w * (uint64_t)h * 4ull;
}

bool shell_budget_try_reserve(shell_budget_t *b, uint32_t w, uint32_t h)
{
    uint64_t need;
    if (!b || w == 0u || h == 0u) {
        return false;
    }
    need = shell_budget_surface_bytes(w, h);
    if (need > b->max_bytes || b->used_bytes > b->max_bytes - need) {
        return false;
    }
    b->used_bytes += need;
    return true;
}

void shell_budget_release(shell_budget_t *b, uint32_t w, uint32_t h)
{
    uint64_t bytes;
    if (!b) {
        return;
    }
    bytes = shell_budget_surface_bytes(w, h);
    if (bytes >= b->used_bytes) {
        b->used_bytes = 0ull;
    } else {
        b->used_bytes -= bytes;
    }
}

void shell_layout_launcher_grid(uint32_t overlay_w, uint32_t overlay_h,
                                uint32_t scale_pct, shell_form_factor_t form,
                                size_t item_count, shell_launcher_grid_t *out)
{
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));
    uint32_t s = ui_clamp_scale_pct(scale_pct);
    int32_t ow = (overlay_w > 0u) ? (int32_t)overlay_w : 1;
    int32_t oh = (overlay_h > 0u) ? (int32_t)overlay_h : 1;
    int32_t pad = ui_dp_to_px(16, s);
    int32_t avail_w = ow - 2 * pad;
    if (avail_w < 1) avail_w = 1;
    int32_t min_cell_w = ui_dp_to_px(96, s);
    if (min_cell_w < 1) min_cell_w = 1;
    int32_t cols = avail_w / min_cell_w;
    if (cols < 1) cols = 1;
    if (item_count > 0u && cols > (int32_t)item_count) {
        cols = (int32_t)item_count;
    }
    int32_t cell_h = ui_dp_to_px(84, s);
    if (cell_h < 1) cell_h = 1;
    int32_t grid_top = ui_dp_to_px(84, s);
    int32_t footer_y = oh - ui_dp_to_px(48, s);
    int32_t grid_bottom = footer_y - ui_dp_to_px(8, s);
    int32_t avail_h = grid_bottom - grid_top;
    int32_t visible_rows = (avail_h >= cell_h) ? (avail_h / cell_h) : 0;
    if (visible_rows < 0) visible_rows = 0;
    int32_t per_page = cols * visible_rows;
    if (per_page < 0) per_page = 0;
    int32_t total_rows = (item_count > 0u)
                             ? (int32_t)((item_count + (size_t)cols - 1u) / (size_t)cols)
                             : 0;
    int32_t page_count = 0;
    if (per_page > 0 && item_count > 0u) {
        page_count = (int32_t)((item_count + (size_t)per_page - 1u) / (size_t)per_page);
    }

    out->x = pad;
    out->y = grid_top;
    out->cols = cols;
    out->rows = total_rows;
    out->cell_w = avail_w / cols;
    out->cell_h = cell_h;
    out->visible_rows = visible_rows;
    out->per_page = per_page;
    out->page_count = page_count;
    out->grid_area = (shell_rect_t){ pad, grid_top, avail_w, visible_rows * cell_h };

    int32_t btn_h = ui_dp_to_px(32, s);
    if (btn_h > oh) btn_h = oh;
    if (btn_h < 0) btn_h = 0;
    int32_t fy = footer_y;
    if (fy < 0) fy = 0;
    if (fy + btn_h > oh) {
        btn_h = (oh > fy) ? (oh - fy) : 0;
    }
    int32_t gap_btn = ui_dp_to_px(8, s);
    int32_t pwr_w = ui_dp_to_px(36, s);
    int32_t px = ow - pad - pwr_w;
    if (px < pad) {
        px = pad;
        pwr_w = ow - 2 * pad;
        if (pwr_w < 0) pwr_w = 0;
    }
    out->power_btn = (shell_rect_t){ px, fy, pwr_w, btn_h };

    int32_t page_w = ui_dp_to_px(32, s);
    int32_t label_w = ui_dp_to_px(40, s);
    if (page_w < 1) page_w = 1;
    int32_t cursor = out->power_btn.x - gap_btn;
    int32_t next_x = cursor - page_w;
    int32_t label_x = next_x - label_w;
    int32_t prev_x = label_x - page_w;
    if (prev_x >= pad && btn_h > 0) {
        out->prev_btn = (shell_rect_t){ prev_x, fy, page_w, btn_h };
        out->page_label = (shell_rect_t){ label_x, fy, label_w, btn_h };
        out->next_btn = (shell_rect_t){ next_x, fy, page_w, btn_h };
        cursor = prev_x;
    } else if (next_x >= pad && btn_h > 0) {
        out->next_btn = (shell_rect_t){ next_x, fy, page_w, btn_h };
        cursor = next_x;
    } else {
        cursor = out->power_btn.x;
    }

    cursor -= ui_dp_to_px(8, s);
    if (form == SHELL_FORM_COMPACT) {
        int32_t sw = ui_dp_to_px(84, s);
        int32_t sx = cursor - sw;
        if (sx >= pad && btn_h > 0) {
            out->split_btn = (shell_rect_t){ sx, fy, sw, btn_h };
            cursor = sx - ui_dp_to_px(8, s);
        }
    }
    int32_t tw = ui_dp_to_px(84, s);
    int32_t tx = cursor - tw;
    if (tx >= pad && btn_h > 0) {
        out->terminal_btn = (shell_rect_t){ tx, fy, tw, btn_h };
    }
}

shell_rect_t shell_layout_launcher_cell(const shell_launcher_grid_t *g, size_t local_idx)
{
    shell_rect_t r = { 0, 0, 0, 0 };
    if (!g || g->cols <= 0 || g->visible_rows <= 0 || g->per_page <= 0) {
        return r;
    }
    if (local_idx >= (size_t)g->per_page) {
        return r;
    }
    int32_t col = (int32_t)(local_idx % (size_t)g->cols);
    int32_t row = (int32_t)(local_idx / (size_t)g->cols);
    if (row >= g->visible_rows) {
        return r;
    }
    r.x = g->x + col * g->cell_w;
    r.y = g->y + row * g->cell_h;
    r.w = g->cell_w;
    r.h = g->cell_h;
    return r;
}

void shell_layout_bar_slots(uint32_t width, uint32_t height, uint32_t scale_pct,
                            shell_form_factor_t form, size_t pinned_count,
                            shell_bar_slots_t *out)
{
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));
    uint32_t s = ui_clamp_scale_pct(scale_pct);
    int32_t w = (width > 0u) ? (int32_t)width : 1;
    int32_t h = (height > 0u) ? (int32_t)height : 1;
    if (form == SHELL_FORM_DESKTOP) {
        int32_t pill_h = ui_dp_to_px(GFX_CHROME_SHELF_H, s);
        if (pill_h > h) pill_h = h;
        if (pill_h < 1) pill_h = 1;
        int32_t item_w = ui_dp_to_px(40, s);
        if (item_w > pill_h) item_w = pill_h;
        int32_t gap = ui_dp_to_px(6, s);
        int32_t pad_x = ui_dp_to_px(10, s);
        int32_t btn_y = (pill_h - item_w) / 2;
        if (btn_y < 0) btn_y = 0;
        out->launcher = (shell_rect_t){ pad_x, btn_y, item_w, item_w };
        int32_t ox = w - pad_x - item_w;
        if (ox < pad_x + item_w) ox = pad_x + item_w;
        if (ox + item_w > w) ox = (w > item_w) ? (w - item_w) : 0;
        out->overview = (shell_rect_t){ ox, btn_y, item_w, item_w };
        int32_t mid_left = pad_x + item_w + gap;
        int32_t mid_right = ox - gap;
        int32_t avail = mid_right - mid_left;
        size_t cap = 0u;
        if (avail >= item_w && item_w + gap > 0) {
            cap = (size_t)((avail + gap) / (item_w + gap));
        }
        if (cap > 8u) cap = 8u;
        if (cap > pinned_count) cap = pinned_count;
        out->app_slots = cap;
        for (size_t i = 0; i < cap; i++) {
            out->apps[i] = (shell_rect_t){
                mid_left + (int32_t)i * (item_w + gap), btn_y, item_w, item_w,
            };
        }
    } else if (form == SHELL_FORM_COMPACT) {
        int32_t item = ui_dp_to_px(44, s);
        int32_t gap = ui_dp_to_px(4, s);
        int32_t pad_y = ui_dp_to_px(10, s);
        int32_t pad_x = (w - item) / 2;
        if (pad_x < 0) pad_x = 0;
        out->launcher = (shell_rect_t){ pad_x, pad_y, item, item };
        int32_t ov_y = h - pad_y - item;
        if (ov_y < 0) ov_y = 0;
        out->overview = (shell_rect_t){ pad_x, ov_y, item, item };
        int32_t split_y = h - pad_y - 2 * item - gap;
        if (split_y < 0) split_y = 0;
        out->split = (shell_rect_t){ pad_x, split_y, item, item };
        int32_t base_y = pad_y + item + ui_dp_to_px(10, s);
        int32_t limit = split_y - gap;
        int32_t span = limit - base_y;
        size_t cap = 0u;
        if (span >= item && item + gap > 0) {
            cap = (size_t)((span + gap) / (item + gap));
        }
        if (cap > 8u) cap = 8u;
        if (cap > pinned_count) cap = pinned_count;
        out->app_slots = cap;
        for (size_t i = 0; i < cap; i++) {
            out->apps[i] = (shell_rect_t){
                pad_x, base_y + (int32_t)i * (item + gap), item, item,
            };
        }
    } else {
        /* Mobile dock lives on the bottom of the mobile_home surface. */
        int32_t pad = ui_dp_to_px(16, s);
        int32_t dock_h = ui_dp_to_px(72, s);
        int32_t dock_y = h - dock_h - ui_dp_to_px(12, s);
        if (dock_y < 0) dock_y = 0;
        int32_t avail = w - 2 * pad;
        if (avail < 1) avail = 1;
        int32_t min_slot = ui_dp_to_px(56, s);
        if (min_slot < 1) min_slot = 1;
        int32_t max_total = avail / min_slot;
        if (max_total < 1) max_total = 1;
        size_t max_pinned = (max_total > 1) ? (size_t)(max_total - 1) : 0u;
        size_t np = pinned_count;
        if (np > max_pinned) np = max_pinned;
        if (np > 8u) np = 8u;
        int32_t total = (int32_t)(1u + np);
        int32_t slot_w = avail / total;
        if (slot_w < 1) slot_w = 1;
        out->launcher = (shell_rect_t){ pad, dock_y, slot_w, dock_h };
        out->app_slots = np;
        for (size_t i = 0; i < np; i++) {
            out->apps[i] = (shell_rect_t){
                pad + (int32_t)(1u + i) * slot_w, dock_y, slot_w, dock_h,
            };
        }
    }
}

void shell_layout_overview_grid(uint32_t overlay_w, uint32_t overlay_h,
                                uint32_t scale_pct, shell_form_factor_t form,
                                shell_overview_grid_t *out)
{
    (void)overlay_h;
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));
    uint32_t s = ui_clamp_scale_pct(scale_pct);
    int32_t w = (overlay_w > 0u) ? (int32_t)overlay_w : 1;
    int32_t pad = ui_dp_to_px(16, s);
    int32_t cols = (form == SHELL_FORM_DESKTOP) ? 3
                   : (form == SHELL_FORM_COMPACT ? 2 : 1);
    int32_t gap = ui_dp_to_px(12, s);
    int32_t avail = w - 2 * pad - (cols - 1) * gap;
    int32_t card_w = (avail > 0) ? (avail / cols) : 1;
    if (card_w < 1) card_w = 1;
    out->x = pad;
    out->y = ui_dp_to_px(56, s);
    out->cols = cols;
    out->gap = gap;
    out->card_w = card_w;
    out->card_h = ui_dp_to_px(120, s);
}

shell_rect_t shell_layout_overview_card(const shell_overview_grid_t *g, size_t idx)
{
    shell_rect_t r = { 0, 0, 0, 0 };
    if (!g || g->cols <= 0) {
        return r;
    }
    int32_t col = (int32_t)(idx % (size_t)g->cols);
    int32_t row = (int32_t)(idx / (size_t)g->cols);
    r.x = g->x + col * (g->card_w + g->gap);
    r.y = g->y + row * (g->card_h + g->gap);
    r.w = g->card_w;
    r.h = g->card_h;
    return r;
}
