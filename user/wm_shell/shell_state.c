#include "shell_state.h"
#include <ui/theme.h>

#include <stdio.h>
#include <string.h>

static void copy_str(char *dst, size_t dst_sz, const char *src)
{
    size_t len;
    if (!dst || dst_sz == 0) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }
    len = strlen(src);
    if (len >= dst_sz) {
        len = dst_sz - 1u;
    }
    memcpy(dst, src, len);
    dst[len] = '\0';
}

static void push_intent(shell_state_t *st, const shell_intent_t *it)
{
    if (!st || !it || st->intents.count >= SHELL_MAX_INTENTS) {
        return;
    }
    /* Coalesce duplicate chrome rebuild or mobile home sync intents. */
    if (it->kind == SHELL_INTENT_REBUILD_CHROME ||
        it->kind == SHELL_INTENT_SYNC_MOBILE_HOME) {
        for (uint32_t i = 0; i < st->intents.count; i++) {
            if (st->intents.items[i].kind == it->kind) {
                return;
            }
        }
    }
    st->intents.items[st->intents.count++] = *it;
}

static void push_notification(shell_state_t *st, const char *title, const char *body)
{
    if (!st || !body || body[0] == '\0') {
        return;
    }
    if (st->notif_count < SHELL_MAX_NOTIFICATIONS) {
        for (uint32_t i = st->notif_count; i > 0; i--) {
            st->notifs[i] = st->notifs[i - 1u];
        }
        st->notif_count++;
    } else {
        for (uint32_t i = SHELL_MAX_NOTIFICATIONS - 1u; i > 0; i--) {
            st->notifs[i] = st->notifs[i - 1u];
        }
    }
    copy_str(st->notifs[0].title, sizeof(st->notifs[0].title), title ? title : "系统通知");
    copy_str(st->notifs[0].body, sizeof(st->notifs[0].body), body);
}

static void sync_theme(shell_state_t *st)
{
    (void)st;
}

static void request_overlay(shell_state_t *st, shell_overlay_kind_t kind)
{
    shell_intent_t it;
    if (!st) {
        return;
    }
    if (st->active_overlay == kind) {
        return;
    }
    st->active_overlay = kind;
    st->power_confirm_pending = false;
    if (kind == SHELL_OVERLAY_LAUNCHER) {
        st->search_query[0] = '\0';
        st->launcher_focus_idx = 0;
    }
    shell_layout_compute_overlay(&st->chrome_layout, kind, &st->overlay_spec);
    memset(&it, 0, sizeof(it));
    it.kind = SHELL_INTENT_SWITCH_OVERLAY;
    it.overlay_kind = kind;
    push_intent(st, &it);
    shell_state_mark_dirty(st, SHELL_SURFACE_OVERLAY);
    shell_state_mark_dirty(st, SHELL_SURFACE_TOPBAR);
    shell_state_mark_dirty(st, SHELL_SURFACE_PRIMARY_BAR);
    shell_state_mark_dirty(st, SHELL_SURFACE_STATUS_PILL);
}

static void toggle_overlay(shell_state_t *st, shell_overlay_kind_t kind)
{
    if (!st) {
        return;
    }
    if (st->active_overlay == kind) {
        request_overlay(st, SHELL_OVERLAY_NONE);
    } else {
        request_overlay(st, kind);
    }
}

static void emit_wm_action(shell_state_t *st, uint32_t handle,
                           wm_shell_action_t action, uint64_t now_ms)
{
    shell_intent_t it;
    if (!st) {
        return;
    }
    if (!st->privileged) {
        shell_state_show_snackbar(st, "未连接特权 Shell 通道", now_ms);
        return;
    }
    memset(&it, 0, sizeof(it));
    it.kind = SHELL_INTENT_WM_WINDOW_ACTION;
    it.target_handle = handle;
    it.wm_action = action;
    push_intent(st, &it);
}

static void emit_wm_config(shell_state_t *st, const wm_req_shell_set_config_t *cfg,
                           uint64_t now_ms)
{
    shell_intent_t it;
    if (!st || !cfg) {
        return;
    }
    if (!st->privileged) {
        shell_state_show_snackbar(st, "未连接特权 Shell 通道", now_ms);
        return;
    }
    memset(&it, 0, sizeof(it));
    it.kind = SHELL_INTENT_WM_SET_CONFIG;
    it.wm_cfg = *cfg;
    push_intent(st, &it);
}

static void emit_launch_app(shell_state_t *st, shell_app_id_t app_id)
{
    shell_intent_t it;
    if (!st || (uint32_t)app_id >= (uint32_t)SHELL_APP_COUNT) {
        return;
    }
    memset(&it, 0, sizeof(it));
    it.kind = SHELL_INTENT_LAUNCH_APP;
    it.app_id = app_id;
    push_intent(st, &it);
}

void shell_state_init(shell_state_t *st, uint32_t screen_w, uint32_t screen_h,
                      uint32_t scale_pct, gfx_seed_t seed, bool dark_mode,
                      bool high_contrast, bool privileged)
{
    if (!st) {
        return;
    }
    memset(st, 0, sizeof(*st));
    st->connected = true;
    st->privileged = privileged;
    st->screen_w = screen_w > 0u ? screen_w : 1280u;
    st->screen_h = screen_h > 0u ? screen_h : 720u;
    st->scale_pct = ui_clamp_scale_pct(scale_pct);
    st->form_factor = shell_layout_derive_form_factor(st->screen_w, st->scale_pct);
    st->seed = seed;
    st->dark_mode = dark_mode;
    st->high_contrast = high_contrast;
    st->wifi_enabled = true;
    st->ssh_enabled = true;
    st->usb_mounted = false;
    st->brightness_pct = 88;
    st->volume_pct = 65;
    copy_str(st->clock_hhmm, sizeof(st->clock_hhmm), "09:41");

    sync_theme(st);
    shell_layout_compute_chrome(st->screen_w, st->screen_h, st->scale_pct,
                                st->form_factor, &st->chrome_layout);
    shell_state_mark_all_dirty(st);
}

void shell_state_mark_dirty(shell_state_t *st, shell_surface_slot_t slot)
{
    if (!st || (uint32_t)slot >= (uint32_t)SHELL_SURFACE_COUNT) {
        return;
    }
    st->dirty_mask |= (1u << (uint32_t)slot);
}

void shell_state_mark_all_dirty(shell_state_t *st)
{
    if (!st) {
        return;
    }
    st->dirty_mask = (1u << SHELL_SURFACE_COUNT) - 1u;
}

void shell_state_set_clock(shell_state_t *st, const char *hhmm)
{
    if (!st || !hhmm || strcmp(st->clock_hhmm, hhmm) == 0) {
        return;
    }
    copy_str(st->clock_hhmm, sizeof(st->clock_hhmm), hhmm);
    shell_state_mark_dirty(st, SHELL_SURFACE_TOPBAR);
    shell_state_mark_dirty(st, SHELL_SURFACE_STATUS_PILL);
    if (st->form_factor == SHELL_FORM_MOBILE) {
        shell_state_mark_dirty(st, SHELL_SURFACE_MOBILE_HOME);
    }
}

void shell_state_set_telemetry(shell_state_t *st, int32_t cpu_permille,
                               int32_t mem_permille, bool ssh_up, bool usb_up)
{
    if (!st) {
        return;
    }
    if (cpu_permille < 0) cpu_permille = 0;
    if (cpu_permille > 1000) cpu_permille = 1000;
    if (mem_permille < 0) mem_permille = 0;
    if (mem_permille > 1000) mem_permille = 1000;

    bool changed = (st->cpu_permille != cpu_permille) ||
                   (st->mem_permille != mem_permille) ||
                   (st->ssh_enabled != ssh_up) ||
                   (st->usb_mounted != usb_up);
    st->cpu_permille = cpu_permille;
    st->mem_permille = mem_permille;
    st->ssh_enabled = ssh_up;
    st->usb_mounted = usb_up;
    if (changed) {
        if (st->form_factor == SHELL_FORM_MOBILE) {
            shell_state_mark_dirty(st, SHELL_SURFACE_MOBILE_HOME);
        }
        if (st->active_overlay == SHELL_OVERLAY_CONTROL) {
            shell_state_mark_dirty(st, SHELL_SURFACE_OVERLAY);
        }
    }
}

void shell_state_show_snackbar(shell_state_t *st, const char *msg, uint64_t now_ms)
{
    if (!st || !msg || msg[0] == '\0') {
        return;
    }
    copy_str(st->snackbar_text, sizeof(st->snackbar_text), msg);
    st->snackbar_visible = true;
    st->snackbar_expire_ms = now_ms + SHELL_SNACKBAR_TTL_MS;
    push_notification(st, "系统提示", msg);
    shell_state_mark_dirty(st, SHELL_SURFACE_TOPBAR);
    if (st->active_overlay != SHELL_OVERLAY_NONE) {
        shell_state_mark_dirty(st, SHELL_SURFACE_OVERLAY);
    }
}

void shell_state_tick(shell_state_t *st, uint64_t now_ms)
{
    if (!st) {
        return;
    }
    if (st->snackbar_visible && now_ms >= st->snackbar_expire_ms) {
        st->snackbar_visible = false;
        st->snackbar_text[0] = '\0';
        shell_state_mark_dirty(st, SHELL_SURFACE_TOPBAR);
        if (st->active_overlay != SHELL_OVERLAY_NONE) {
            shell_state_mark_dirty(st, SHELL_SURFACE_OVERLAY);
        }
    }
    if (st->power_confirm_pending && now_ms >= st->power_confirm_deadline_ms) {
        st->power_confirm_pending = false;
        if (st->active_overlay == SHELL_OVERLAY_LAUNCHER) {
            shell_state_mark_dirty(st, SHELL_SURFACE_OVERLAY);
        }
    }
}

void shell_state_apply_window_list(shell_state_t *st,
                                   const wm_evt_shell_window_list_t *hdr,
                                   const wm_shell_window_info_t *wins,
                                   uint32_t count)
{
    uint32_t prev_visible;
    shell_form_factor_t new_ff;
    uint32_t new_scale;
    bool new_dark;
    bool layout_changed;

    if (!st || !hdr) {
        return;
    }
    prev_visible = st->visible_normal_count;

    if (count > WM_SHELL_MAX_WINDOWS) {
        count = WM_SHELL_MAX_WINDOWS;
    }
    st->list_generation = hdr->generation;
    st->focused_handle = hdr->focused_handle;
    st->window_count = count;
    if (count > 0u && wins) {
        memcpy(st->windows, wins, (size_t)count * sizeof(wm_shell_window_info_t));
    }

    st->compact_split = (hdr->flags & WM_SHELL_STATE_COMPACT_SPLIT) != 0u;
    st->show_desktop_hidden = (hdr->flags & WM_SHELL_STATE_SHOW_DESKTOP) != 0u;
    new_dark = (hdr->flags & WM_SHELL_STATE_DARK_MODE) != 0u;

    uint32_t vis = 0u;
    if (!st->show_desktop_hidden) {
        for (uint32_t i = 0; i < count; i++) {
            if ((st->windows[i].flags & WM_SHELL_WIN_MINIMIZED) == 0u) {
                vis++;
            }
        }
    }
    st->visible_normal_count = vis;

    new_ff = (hdr->form_factor <= (uint32_t)SHELL_FORM_MOBILE)
                 ? (shell_form_factor_t)hdr->form_factor
                 : SHELL_FORM_DESKTOP;
    new_scale = ui_clamp_scale_pct(hdr->scale_pct);

    layout_changed = (new_ff != st->form_factor) || (new_scale != st->scale_pct);
    bool theme_changed = (new_dark != st->dark_mode) || (new_scale != st->scale_pct);

    st->form_factor = new_ff;
    st->scale_pct = new_scale;
    st->dark_mode = new_dark;

    if (theme_changed) {
        sync_theme(st);
    }

    if (layout_changed) {
        shell_intent_t it;
        if (st->active_overlay != SHELL_OVERLAY_NONE) {
            request_overlay(st, SHELL_OVERLAY_NONE);
        }
        shell_layout_compute_chrome(st->screen_w, st->screen_h, st->scale_pct,
                                    st->form_factor, &st->chrome_layout);
        memset(&it, 0, sizeof(it));
        it.kind = SHELL_INTENT_REBUILD_CHROME;
        push_intent(st, &it);
        shell_state_mark_all_dirty(st);
    } else if (st->form_factor == SHELL_FORM_MOBILE &&
               ((prev_visible == 0u) != (vis == 0u))) {
        shell_intent_t it;
        memset(&it, 0, sizeof(it));
        it.kind = SHELL_INTENT_SYNC_MOBILE_HOME;
        push_intent(st, &it);
    }

    shell_state_mark_dirty(st, SHELL_SURFACE_TOPBAR);
    shell_state_mark_dirty(st, SHELL_SURFACE_PRIMARY_BAR);
    if (st->active_overlay == SHELL_OVERLAY_OVERVIEW ||
        st->active_overlay == SHELL_OVERLAY_CONTROL) {
        shell_state_mark_dirty(st, SHELL_SURFACE_OVERLAY);
    }
}

void shell_state_handle_hotkey(shell_state_t *st, uint32_t hotkey_id, uint64_t now_ms)
{
    (void)now_ms;
    if (!st) {
        return;
    }
    if (hotkey_id == WM_SHELL_HK_LAUNCHER) {
        toggle_overlay(st, SHELL_OVERLAY_LAUNCHER);
    } else if (hotkey_id == WM_SHELL_HK_OVERVIEW) {
        toggle_overlay(st, SHELL_OVERLAY_OVERVIEW);
    }
}

void shell_state_handle_dismiss(shell_state_t *st)
{
    if (!st || st->active_overlay == SHELL_OVERLAY_NONE) {
        return;
    }
    request_overlay(st, SHELL_OVERLAY_NONE);
}

void shell_state_notify_overlay_oom(shell_state_t *st, uint64_t now_ms)
{
    if (!st) {
        return;
    }
    st->active_overlay = SHELL_OVERLAY_NONE;
    memset(&st->overlay_spec, 0, sizeof(st->overlay_spec));
    shell_state_show_snackbar(st, "内存预算不足，无法打开浮层", now_ms);
}

uint32_t shell_state_count_app_windows(const shell_state_t *st, shell_app_id_t id)
{
    uint32_t n = 0u;
    if (!st) {
        return 0u;
    }
    for (uint32_t i = 0; i < st->window_count; i++) {
        if (shell_app_match_title(st->windows[i].title) == id) {
            n++;
        }
    }
    return n;
}

static void handle_pinned_app_click(shell_state_t *st, shell_app_id_t id, uint64_t now_ms)
{
    uint32_t matches[WM_SHELL_MAX_WINDOWS];
    uint32_t mcount = 0u;
    int focused_idx = -1;

    for (uint32_t i = 0; i < st->window_count; i++) {
        if (shell_app_match_title(st->windows[i].title) == id) {
            if (st->windows[i].handle == st->focused_handle &&
                (st->windows[i].flags & WM_SHELL_WIN_MINIMIZED) == 0u) {
                focused_idx = (int)mcount;
            }
            matches[mcount++] = st->windows[i].handle;
        }
    }

    if (mcount == 0u) {
        emit_launch_app(st, id);
    } else if (mcount == 1u) {
        if (focused_idx == 0 && st->form_factor == SHELL_FORM_DESKTOP) {
            emit_wm_action(st, matches[0], WM_SHELL_ACT_MINIMIZE, now_ms);
        } else {
            emit_wm_action(st, matches[0], WM_SHELL_ACT_ACTIVATE, now_ms);
        }
    } else {
        uint32_t next_idx = (focused_idx >= 0) ? (((uint32_t)focused_idx + 1u) % mcount) : 0u;
        emit_wm_action(st, matches[next_idx], WM_SHELL_ACT_ACTIVATE, now_ms);
    }
}

shell_rect_t shell_geom_mobile_settings_btn(const shell_state_t *st)
{
    shell_rect_t r = { 0, 0, 0, 0 };
    if (!st || st->form_factor != SHELL_FORM_MOBILE) {
        return r;
    }
    int32_t sw = (int32_t)st->chrome_layout.chrome[SHELL_SURFACE_TOPBAR].width;
    int32_t sh = (int32_t)st->chrome_layout.chrome[SHELL_SURFACE_TOPBAR].height;
    int32_t bw = ui_dp_to_px(40, st->scale_pct);
    r.x = sw - bw;
    r.y = 0;
    r.w = bw;
    r.h = sh;
    return r;
}

shell_rect_t shell_geom_control_slider_brightness(const shell_state_t *st)
{
    shell_rect_t r = { 0, 0, 0, 0 };
    if (!st) return r;
    int32_t pad = ui_dp_to_px(16, st->scale_pct);
    int32_t ow = (int32_t)st->overlay_spec.width;
    r.x = pad;
    r.y = ui_dp_to_px(196, st->scale_pct);
    r.w = ow - 2 * pad;
    r.h = ui_dp_to_px(28, st->scale_pct);
    return r;
}

shell_rect_t shell_geom_control_slider_volume(const shell_state_t *st)
{
    shell_rect_t r = { 0, 0, 0, 0 };
    if (!st) return r;
    int32_t pad = ui_dp_to_px(16, st->scale_pct);
    int32_t ow = (int32_t)st->overlay_spec.width;
    r.x = pad;
    r.y = ui_dp_to_px(244, st->scale_pct);
    r.w = ow - 2 * pad;
    r.h = ui_dp_to_px(28, st->scale_pct);
    return r;
}

shell_rect_t shell_geom_control_scale_segmented(const shell_state_t *st)
{
    shell_rect_t r = { 0, 0, 0, 0 };
    if (!st) return r;
    int32_t pad = ui_dp_to_px(16, st->scale_pct);
    int32_t ow = (int32_t)st->overlay_spec.width;
    r.x = pad;
    r.y = ui_dp_to_px(292, st->scale_pct);
    r.w = ow - 2 * pad;
    r.h = ui_dp_to_px(36, st->scale_pct);
    return r;
}

shell_launcher_grid_t shell_geom_launcher_grid(const shell_state_t *st, size_t item_count)
{
    shell_launcher_grid_t g;
    memset(&g, 0, sizeof(g));
    if (!st) {
        g.cols = 1;
        return g;
    }
    uint32_t s = st->scale_pct;
    int32_t ow = (int32_t)st->overlay_spec.width;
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

    g.x = pad;
    g.y = ui_dp_to_px(84, s);
    g.cols = cols;
    g.cell_w = avail_w / cols;
    g.cell_h = ui_dp_to_px(84, s);
    g.rows = (item_count > 0u)
                 ? (int32_t)((item_count + (size_t)cols - 1u) / (size_t)cols)
                 : 0;
    return g;
}

shell_rect_t shell_geom_launcher_cell(const shell_launcher_grid_t *g, size_t idx)
{
    shell_rect_t r = { 0, 0, 0, 0 };
    if (!g || g->cols <= 0) {
        return r;
    }
    int32_t col = (int32_t)(idx % (size_t)g->cols);
    int32_t row = (int32_t)(idx / (size_t)g->cols);
    r.x = g->x + col * g->cell_w;
    r.y = g->y + row * g->cell_h;
    r.w = g->cell_w;
    r.h = g->cell_h;
    return r;
}

static void handle_overlay_click(shell_state_t *st, int32_t px, int32_t py, uint64_t now_ms)
{
    uint32_t s = st->scale_pct;
    int32_t ow = (int32_t)st->overlay_spec.width;
    int32_t oh = (int32_t)st->overlay_spec.height;
    int32_t pad = ui_dp_to_px(16, s);

    if (st->active_overlay == SHELL_OVERLAY_LAUNCHER) {
        /* 1. Dynamic app grid (shared SSOT with shell_ui_render.c) */
        shell_app_id_t ids[SHELL_APP_COUNT];
        size_t n = shell_app_filter(st->search_query, ids, SHELL_APP_COUNT);
        shell_launcher_grid_t grid = shell_geom_launcher_grid(st, n);
        for (size_t i = 0; i < n; i++) {
            shell_rect_t cr = shell_geom_launcher_cell(&grid, i);
            if (shell_rect_contains(cr, px, py)) {
                emit_launch_app(st, ids[i]);
                request_overlay(st, SHELL_OVERLAY_NONE);
                return;
            }
        }
        /* 2. Footer buttons: right side Power, optional Split (Compact), +Terminal */
        int32_t foot_y = oh - ui_dp_to_px(48, s);
        int32_t btn_h = ui_dp_to_px(32, s);
        int32_t pwr_w = ui_dp_to_px(36, s);
        shell_rect_t pwr_r = { ow - pad - pwr_w, foot_y, pwr_w, btn_h };
        if (shell_rect_contains(pwr_r, px, py)) {
            if (st->power_confirm_pending && now_ms < st->power_confirm_deadline_ms) {
                shell_intent_t it;
                memset(&it, 0, sizeof(it));
                it.kind = SHELL_INTENT_POWEROFF;
                push_intent(st, &it);
                st->power_confirm_pending = false;
                request_overlay(st, SHELL_OVERLAY_NONE);
            } else {
                st->power_confirm_pending = true;
                st->power_confirm_deadline_ms = now_ms + SHELL_POWER_CONFIRM_MS;
                shell_state_show_snackbar(st, "3 秒内再次点击电源按钮关机", now_ms);
            }
            return;
        }
        int32_t cursor_x = pwr_r.x - ui_dp_to_px(8, s);
        if (st->form_factor == SHELL_FORM_COMPACT) {
            int32_t split_w = ui_dp_to_px(84, s);
            shell_rect_t sp_r = { cursor_x - split_w, foot_y, split_w, btn_h };
            if (shell_rect_contains(sp_r, px, py)) {
                emit_wm_action(st, 0u, WM_SHELL_ACT_TOGGLE_COMPACT_SPLIT, now_ms);
                request_overlay(st, SHELL_OVERLAY_NONE);
                return;
            }
            cursor_x = sp_r.x - ui_dp_to_px(8, s);
        }
        int32_t term_w = ui_dp_to_px(84, s);
        shell_rect_t term_r = { cursor_x - term_w, foot_y, term_w, btn_h };
        if (shell_rect_contains(term_r, px, py)) {
            emit_launch_app(st, SHELL_APP_TERMINAL);
            request_overlay(st, SHELL_OVERLAY_NONE);
            return;
        }
    } else if (st->active_overlay == SHELL_OVERLAY_OVERVIEW) {
        /* Header buttons: Show Desktop & Close All */
        int32_t hdr_y = ui_dp_to_px(12, s);
        int32_t btn_h = ui_dp_to_px(32, s);
        int32_t btn_w = ui_dp_to_px(88, s);
        shell_rect_t close_all_r = { ow - pad - btn_w, hdr_y, btn_w, btn_h };
        shell_rect_t show_desk_r = { close_all_r.x - ui_dp_to_px(8, s) - btn_w, hdr_y, btn_w, btn_h };

        if (shell_rect_contains(close_all_r, px, py)) {
            if (st->window_count > 0u) {
                emit_wm_action(st, 0u, WM_SHELL_ACT_CLOSE_ALL, now_ms);
            }
            request_overlay(st, SHELL_OVERLAY_NONE);
            return;
        }
        if (shell_rect_contains(show_desk_r, px, py)) {
            /* Guard against wm_scene_toggle_show_desktop() restoring hidden apps */
            if (st->visible_normal_count > 0u) {
                emit_wm_action(st, 0u, WM_SHELL_ACT_SHOW_DESKTOP, now_ms);
            }
            request_overlay(st, SHELL_OVERLAY_NONE);
            return;
        }

        if (st->window_count == 0u) {
            int32_t eb_w = ui_dp_to_px(120, s);
            int32_t eb_h = ui_dp_to_px(36, s);
            shell_rect_t eb = { (ow - eb_w) / 2, oh / 2 + ui_dp_to_px(12, s), eb_w, eb_h };
            if (shell_rect_contains(eb, px, py)) {
                emit_launch_app(st, SHELL_APP_TERMINAL);
                request_overlay(st, SHELL_OVERLAY_NONE);
            }
            return;
        }

        /* Window cards grid (Desktop 3 cols, Compact 2 cols, Mobile 1 col) */
        int32_t cols = (st->form_factor == SHELL_FORM_DESKTOP) ? 3
                       : (st->form_factor == SHELL_FORM_COMPACT ? 2 : 1);
        int32_t gap = ui_dp_to_px(12, s);
        int32_t card_w = (ow - 2 * pad - (cols - 1) * gap) / cols;
        int32_t card_h = ui_dp_to_px(120, s);
        int32_t grid_top = ui_dp_to_px(56, s);
        int32_t close_sz = ui_dp_to_px(28, s);

        for (uint32_t i = 0; i < st->window_count; i++) {
            int32_t col = (int32_t)(i % (uint32_t)cols);
            int32_t row = (int32_t)(i / (uint32_t)cols);
            shell_rect_t cr = {
                pad + col * (card_w + gap),
                grid_top + row * (card_h + gap),
                card_w,
                card_h,
            };
            if (cr.y + cr.h > oh) {
                break;
            }
            if (shell_rect_contains(cr, px, py)) {
                shell_rect_t close_r = {
                    cr.x + cr.w - close_sz - ui_dp_to_px(6, s),
                    cr.y + ui_dp_to_px(6, s),
                    close_sz,
                    close_sz,
                };
                if (shell_rect_contains(close_r, px, py)) {
                    emit_wm_action(st, st->windows[i].handle, WM_SHELL_ACT_CLOSE, now_ms);
                    /* Keep Overview open for rapid multi-window closing */
                } else {
                    emit_wm_action(st, st->windows[i].handle, WM_SHELL_ACT_ACTIVATE, now_ms);
                    request_overlay(st, SHELL_OVERLAY_NONE);
                }
                return;
            }
        }
    } else if (st->active_overlay == SHELL_OVERLAY_CONTROL) {
        /* 1. 2x2 Quick tiles */
        int32_t gap = ui_dp_to_px(8, s);
        int32_t tile_w = (ow - 2 * pad - gap) / 2;
        int32_t tile_h = ui_dp_to_px(56, s);
        int32_t tile_top = ui_dp_to_px(16, s);
        for (int idx = 0; idx < 4; idx++) {
            int col = idx % 2;
            int row = idx / 2;
            shell_rect_t tr = { pad + col * (tile_w + gap), tile_top + row * (tile_h + gap), tile_w, tile_h };
            if (shell_rect_contains(tr, px, py)) {
                if (idx == 0) {
                    st->wifi_enabled = false;
                    shell_state_mark_dirty(st, SHELL_SURFACE_OVERLAY);
                    shell_state_show_snackbar(st, "Wi-Fi 不可用 (无无线驱动)", now_ms);
                } else if (idx == 1) {
                    shell_intent_t it;
                    memset(&it, 0, sizeof(it));
                    it.kind = SHELL_INTENT_TOGGLE_SSH;
                    push_intent(st, &it);
                } else if (idx == 2) {
                    bool next_dark = !st->dark_mode;
                    wm_req_shell_set_config_t cfg;
                    memset(&cfg, 0, sizeof(cfg));
                    cfg.field_mask = WM_SHELL_CFG_DARK_MODE;
                    cfg.dark_mode = next_dark ? 1u : 0u;
                    if (st->privileged) {
                        st->dark_mode = next_dark;
                        sync_theme(st);
                        shell_state_mark_all_dirty(st);
                    }
                    emit_wm_config(st, &cfg, now_ms);
                } else {
                    shell_intent_t it;
                    memset(&it, 0, sizeof(it));
                    it.kind = SHELL_INTENT_REFRESH_SERVICES;
                    push_intent(st, &it);
                }
                return;
            }
        }

        /* 2. 4 Seed color dots (shifted right of "切换主题" label) */
        int32_t seed_y = ui_dp_to_px(148, s);
        int32_t dot_sz = ui_dp_to_px(28, s);
        int32_t dot_gap = ui_dp_to_px(12, s);
        int32_t seed_x0 = pad + ui_dp_to_px(76, s);
        for (int i = 0; i < (int)GFX_SEED_COUNT; i++) {
            shell_rect_t dr = { seed_x0 + i * (dot_sz + dot_gap), seed_y, dot_sz, dot_sz };
            if (shell_rect_contains(dr, px, py)) {
                wm_req_shell_set_config_t cfg;
                memset(&cfg, 0, sizeof(cfg));
                cfg.field_mask = WM_SHELL_CFG_THEME_SEED;
                cfg.theme_seed = (uint32_t)i;
                st->seed = (gfx_seed_t)i;
                sync_theme(st);
                shell_state_mark_all_dirty(st);
                emit_wm_config(st, &cfg, now_ms);
                return;
            }
        }

        /* 3. Brightness & Volume sliders */
        shell_rect_t br_r = shell_geom_control_slider_brightness(st);
        if (shell_rect_contains(br_r, px, py)) {
            int32_t span = br_r.w > 1 ? br_r.w - 1 : 1;
            int32_t rel = px - br_r.x;
            if (rel < 0) rel = 0;
            if (rel > span) rel = span;
            st->brightness_pct = 20 + (int32_t)(((int64_t)rel * 80) / span);
            shell_state_mark_dirty(st, SHELL_SURFACE_OVERLAY);
            return;
        }
        shell_rect_t vol_r = shell_geom_control_slider_volume(st);
        if (shell_rect_contains(vol_r, px, py)) {
            int32_t span = vol_r.w > 1 ? vol_r.w - 1 : 1;
            int32_t rel = px - vol_r.x;
            if (rel < 0) rel = 0;
            if (rel > span) rel = span;
            st->volume_pct = (int32_t)(((int64_t)rel * 100) / span);
            shell_state_mark_dirty(st, SHELL_SURFACE_OVERLAY);
            return;
        }

        /* 4. HiDPI scale segmented button (100 / 125 / 150 / 200) */
        shell_rect_t seg_r = shell_geom_control_scale_segmented(st);
        if (shell_rect_contains(seg_r, px, py)) {
            static const uint32_t scales[4] = { 100u, 125u, 150u, 200u };
            int32_t hit = (seg_r.w > 0) ? (int32_t)(((int64_t)(px - seg_r.x) * 4) / seg_r.w) : -1;
            if (hit >= 0 && hit < 4) {
                wm_req_shell_set_config_t cfg;
                memset(&cfg, 0, sizeof(cfg));
                cfg.field_mask = WM_SHELL_CFG_SCALE;
                cfg.scale_pct = scales[hit];
                emit_wm_config(st, &cfg, now_ms);
            }
            return;
        }

        /* 5. Clear notifications button */
        int32_t clr_y = ui_dp_to_px(344, s);
        int32_t clr_w = ui_dp_to_px(76, s);
        int32_t clr_h = ui_dp_to_px(24, s);
        shell_rect_t clr_r = { ow - pad - clr_w, clr_y, clr_w, clr_h };
        if (shell_rect_contains(clr_r, px, py)) {
            st->notif_count = 0u;
            shell_state_mark_dirty(st, SHELL_SURFACE_OVERLAY);
            return;
        }
    }
}

void shell_state_handle_click(shell_state_t *st, shell_surface_slot_t slot,
                              int32_t px, int32_t py, uint64_t now_ms)
{
    uint32_t s;
    if (!st) {
        return;
    }
    s = st->scale_pct;

    if (slot == SHELL_SURFACE_OVERLAY) {
        handle_overlay_click(st, px, py, now_ms);
        return;
    }

    if (slot == SHELL_SURFACE_TOPBAR) {
        if (st->form_factor == SHELL_FORM_MOBILE) {
            /* Locked UX rule #4: Mobile app-mode top-right Settings shortcut does NOT open Control Center */
            if (st->visible_normal_count > 0u) {
                shell_rect_t sr = shell_geom_mobile_settings_btn(st);
                if (shell_rect_contains(sr, px, py)) {
                    emit_launch_app(st, SHELL_APP_SETTINGS);
                    return;
                }
            }
            toggle_overlay(st, SHELL_OVERLAY_CONTROL);
            return;
        }
        if (st->form_factor == SHELL_FORM_COMPACT) {
            int32_t tw = (int32_t)st->chrome_layout.chrome[SHELL_SURFACE_TOPBAR].width;
            if (px >= tw - ui_dp_to_px(132, s)) {
                toggle_overlay(st, SHELL_OVERLAY_CONTROL);
            }
        }
        return;
    }

    if (slot == SHELL_SURFACE_STATUS_PILL) {
        toggle_overlay(st, SHELL_OVERLAY_CONTROL);
        return;
    }

    if (slot == SHELL_SURFACE_PRIMARY_BAR) {
        if (st->form_factor == SHELL_FORM_DESKTOP) {
            /* Floating Dock (Shell 03): [Launcher] [3 pinned apps] | [Overview] */
            int32_t dw = (int32_t)st->chrome_layout.chrome[SHELL_SURFACE_PRIMARY_BAR].width;
            int32_t pill_h = ui_dp_to_px(GFX_CHROME_SHELF_H, s);
            if (py >= pill_h) {
                return;
            }
            int32_t item_w = ui_dp_to_px(40, s);
            int32_t gap = ui_dp_to_px(6, s);
            int32_t pad_x = ui_dp_to_px(10, s);
            if (px < pad_x + item_w) {
                toggle_overlay(st, SHELL_OVERLAY_LAUNCHER);
                return;
            }
            if (px >= dw - pad_x - item_w) {
                toggle_overlay(st, SHELL_OVERLAY_OVERVIEW);
                return;
            }
            shell_app_id_t pinned[SHELL_APP_COUNT];
            size_t np = shell_app_pinned(SHELL_PIN_DESKTOP, pinned, SHELL_APP_COUNT);
            int32_t base_x = pad_x + item_w + gap;
            for (size_t i = 0; i < np; i++) {
                int32_t ix = base_x + (int32_t)i * (item_w + gap);
                if (px >= ix && px < ix + item_w) {
                    handle_pinned_app_click(st, pinned[i], now_ms);
                    return;
                }
            }
        } else if (st->form_factor == SHELL_FORM_COMPACT) {
            /* Left Rail: top Launcher, middle 5 pinned apps, bottom Split + Overview */
            int32_t rh = (int32_t)st->chrome_layout.chrome[SHELL_SURFACE_PRIMARY_BAR].height;
            int32_t item_h = ui_dp_to_px(44, s);
            int32_t pad_y = ui_dp_to_px(10, s);
            if (py < pad_y + item_h) {
                toggle_overlay(st, SHELL_OVERLAY_LAUNCHER);
                return;
            }
            if (py >= rh - pad_y - item_h) {
                toggle_overlay(st, SHELL_OVERLAY_OVERVIEW);
                return;
            }
            if (py >= rh - pad_y - 2 * item_h - ui_dp_to_px(6, s)) {
                emit_wm_action(st, 0u, WM_SHELL_ACT_TOGGLE_COMPACT_SPLIT, now_ms);
                return;
            }
            shell_app_id_t pinned[SHELL_APP_COUNT];
            size_t np = shell_app_pinned(SHELL_PIN_COMPACT, pinned, SHELL_APP_COUNT);
            int32_t base_y = pad_y + item_h + ui_dp_to_px(10, s);
            int32_t slot_h = ui_dp_to_px(44, s);
            for (size_t i = 0; i < np; i++) {
                int32_t iy = base_y + (int32_t)i * (slot_h + ui_dp_to_px(4, s));
                if (py >= iy && py < iy + slot_h) {
                    handle_pinned_app_click(st, pinned[i], now_ms);
                    return;
                }
            }
        } else {
            /* Mobile NavBar: [Back] [Home pill] [Overview] */
            int32_t nw = (int32_t)st->chrome_layout.chrome[SHELL_SURFACE_PRIMARY_BAR].width;
            int32_t third = nw / 3;
            if (px < third || px < 2 * third) {
                /* Back or Home pill: close overlay if open; else Show Desktop ONLY if visible_normal > 0 */
                if (st->active_overlay != SHELL_OVERLAY_NONE) {
                    request_overlay(st, SHELL_OVERLAY_NONE);
                } else if (st->visible_normal_count > 0u) {
                    emit_wm_action(st, 0u, WM_SHELL_ACT_SHOW_DESKTOP, now_ms);
                }
            } else {
                toggle_overlay(st, SHELL_OVERLAY_OVERVIEW);
            }
        }
        return;
    }

    if (slot == SHELL_SURFACE_MOBILE_HOME && st->form_factor == SHELL_FORM_MOBILE) {
        int32_t hw = (int32_t)st->chrome_layout.chrome[SHELL_SURFACE_MOBILE_HOME].width;
        int32_t hh = (int32_t)st->chrome_layout.chrome[SHELL_SURFACE_MOBILE_HOME].height;
        int32_t pad = ui_dp_to_px(16, s);

        /* Bottom Mobile Dock (4 squircle buttons: All Apps, Terminal, Monitor, Files) */
        int32_t dock_h = ui_dp_to_px(72, s);
        int32_t dock_y = hh - dock_h - ui_dp_to_px(12, s);
        if (py >= dock_y && py < dock_y + dock_h) {
            int32_t col_w = (hw - 2 * pad) / 4;
            int32_t idx = (px - pad) / (col_w > 0 ? col_w : 1);
            if (idx == 0) {
                toggle_overlay(st, SHELL_OVERLAY_LAUNCHER);
            } else if (idx == 1) {
                emit_launch_app(st, SHELL_APP_TERMINAL);
            } else if (idx == 2) {
                emit_launch_app(st, SHELL_APP_MONITOR);
            } else if (idx == 3) {
                emit_launch_app(st, SHELL_APP_FILES);
            }
            return;
        }
        /* Monitor widget card */
        shell_rect_t mon_card = { pad, ui_dp_to_px(140, s), hw - 2 * pad, ui_dp_to_px(110, s) };
        if (shell_rect_contains(mon_card, px, py)) {
            emit_launch_app(st, SHELL_APP_MONITOR);
            return;
        }
        /* Storage & SSH widget card */
        shell_rect_t sto_card = { pad, ui_dp_to_px(264, s), hw - 2 * pad, ui_dp_to_px(96, s) };
        if (shell_rect_contains(sto_card, px, py)) {
            emit_launch_app(st, SHELL_APP_FILES);
            return;
        }
    }
}

void shell_state_handle_key(shell_state_t *st, uint32_t keycode, uint32_t ascii,
                            bool pressed, uint64_t now_ms)
{
    (void)now_ms;
    if (!st || !pressed) {
        return;
    }
    if (st->active_overlay == SHELL_OVERLAY_NONE) {
        return;
    }
    if (keycode == SHELL_KEY_ESC) {
        if (st->active_overlay == SHELL_OVERLAY_LAUNCHER && st->search_query[0] != '\0') {
            st->search_query[0] = '\0';
            st->launcher_focus_idx = 0;
            shell_state_mark_dirty(st, SHELL_SURFACE_OVERLAY);
        } else {
            request_overlay(st, SHELL_OVERLAY_NONE);
        }
        return;
    }
    if (st->active_overlay == SHELL_OVERLAY_LAUNCHER) {
        shell_app_id_t ids[SHELL_APP_COUNT];
        size_t n = shell_app_filter(st->search_query, ids, SHELL_APP_COUNT);
        if (keycode == SHELL_KEY_ENTER) {
            if (n > 0u) {
                size_t idx = (st->launcher_focus_idx >= 0 && (size_t)st->launcher_focus_idx < n)
                                 ? (size_t)st->launcher_focus_idx : 0u;
                emit_launch_app(st, ids[idx]);
                request_overlay(st, SHELL_OVERLAY_NONE);
            }
            return;
        }
        if (keycode == SHELL_KEY_BACKSPACE) {
            size_t len = strlen(st->search_query);
            if (len > 0u) {
                st->search_query[len - 1u] = '\0';
                st->launcher_focus_idx = 0;
                shell_state_mark_dirty(st, SHELL_SURFACE_OVERLAY);
            }
            return;
        }
        if (keycode == SHELL_KEY_TAB || keycode == SHELL_KEY_RIGHT || keycode == SHELL_KEY_DOWN) {
            if (n > 0u) {
                st->launcher_focus_idx = (st->launcher_focus_idx + 1) % (int32_t)n;
                shell_state_mark_dirty(st, SHELL_SURFACE_OVERLAY);
            }
            return;
        }
        if (keycode == SHELL_KEY_LEFT || keycode == SHELL_KEY_UP) {
            if (n > 0u) {
                st->launcher_focus_idx = (st->launcher_focus_idx + (int32_t)n - 1) % (int32_t)n;
                shell_state_mark_dirty(st, SHELL_SURFACE_OVERLAY);
            }
            return;
        }
        if (ascii >= 0x20u && ascii <= 0x7Eu) {
            size_t len = strlen(st->search_query);
            if (len + 1u < SHELL_SEARCH_MAX) {
                st->search_query[len] = (char)ascii;
                st->search_query[len + 1u] = '\0';
                st->launcher_focus_idx = 0;
                shell_state_mark_dirty(st, SHELL_SURFACE_OVERLAY);
            }
        }
    }
}

uint32_t shell_state_drain_intents(shell_state_t *st, shell_intent_t *out, uint32_t max_out)
{
    uint32_t n;
    if (!st || !out || max_out == 0u) {
        return 0u;
    }
    n = st->intents.count;
    if (n > max_out) {
        n = max_out;
    }
    if (n > 0u) {
        memcpy(out, st->intents.items, (size_t)n * sizeof(shell_intent_t));
    }
    if (n < st->intents.count) {
        uint32_t rem = st->intents.count - n;
        memmove(st->intents.items, st->intents.items + n, (size_t)rem * sizeof(shell_intent_t));
        st->intents.count = rem;
    } else {
        st->intents.count = 0u;
    }
    return n;
}

void shell_state_apply_external_config(shell_state_t *st,
                                       uint32_t scale_pct,
                                       gfx_seed_t seed,
                                       bool dark_mode)
{
    if (!st) return;
    uint32_t clamped = ui_clamp_scale_pct(scale_pct);
    bool scale_changed = (st->scale_pct != clamped);
    bool theme_changed = (st->seed != seed) || (st->dark_mode != dark_mode);
    if (!scale_changed && !theme_changed) {
        return;
    }
    st->seed = seed;
    st->dark_mode = dark_mode;
    if (scale_changed) {
        st->scale_pct = clamped;
        st->form_factor = shell_layout_derive_form_factor(st->screen_w, st->scale_pct);
        shell_layout_compute_chrome(st->screen_w, st->screen_h, st->scale_pct,
                                    st->form_factor, &st->chrome_layout);
        shell_intent_t it;
        memset(&it, 0, sizeof(it));
        it.kind = SHELL_INTENT_REBUILD_CHROME;
        push_intent(st, &it);
    }
    sync_theme(st);
    shell_state_mark_all_dirty(st);
}
