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

static void request_overlay_role(shell_state_t *st, shell_overlay_kind_t kind,
                                 const char *role)
{
    shell_intent_t it;
    if (!st) {
        return;
    }
    bool same_launcher = (st->active_overlay == kind && kind == SHELL_OVERLAY_LAUNCHER);
    if (st->active_overlay == kind && kind != SHELL_OVERLAY_LAUNCHER) {
        return;
    }
    st->active_overlay = kind;
    st->power_confirm_pending = false;
    if (kind == SHELL_OVERLAY_LAUNCHER) {
        st->search_query[0] = '\0';
        st->launcher_focus_idx = 0;
        st->launcher_page = 0u;
        if (role && role[0] != '\0') {
            copy_str(st->launcher_role_filter, sizeof(st->launcher_role_filter), role);
        } else {
            st->launcher_role_filter[0] = '\0';
        }
    } else {
        st->launcher_role_filter[0] = '\0';
    }
    shell_layout_compute_overlay(&st->chrome_layout, kind, &st->overlay_spec);
    if (kind == SHELL_OVERLAY_LAUNCHER) {
        shell_state_rebuild_launcher(st);
    }
    if (!same_launcher) {
        memset(&it, 0, sizeof(it));
        it.kind = SHELL_INTENT_SWITCH_OVERLAY;
        it.overlay_kind = kind;
        push_intent(st, &it);
    }
    shell_state_mark_dirty(st, SHELL_SURFACE_OVERLAY);
    shell_state_mark_dirty(st, SHELL_SURFACE_TOPBAR);
    shell_state_mark_dirty(st, SHELL_SURFACE_PRIMARY_BAR);
    shell_state_mark_dirty(st, SHELL_SURFACE_STATUS_PILL);
}

static void request_overlay(shell_state_t *st, shell_overlay_kind_t kind)
{
    request_overlay_role(st, kind, NULL);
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

static void emit_launch_app_id(shell_state_t *st, const char *app_id)
{
    shell_intent_t it;
    if (!st || !app_id || app_id[0] == '\0') {
        return;
    }
    memset(&it, 0, sizeof(it));
    it.kind = SHELL_INTENT_LAUNCH_APP;
    copy_str(it.app_id, sizeof(it.app_id), app_id);
    push_intent(st, &it);
}

static void launch_shortcut_role(shell_state_t *st, const char *role, uint64_t now_ms)
{
    if (!st || !role || role[0] == '\0') {
        return;
    }
    const app_entry_t *def = app_catalog_default(st->catalog, role);
    if (def && def->id[0] != '\0') {
        emit_launch_app_id(st, def->id);
        return;
    }
    size_t cnt = app_catalog_filter(st->catalog, NULL, role,
                                    (uint32_t)st->form_factor, NULL, 0u);
    if (cnt == 0u) {
        shell_state_show_snackbar(st, "应用不可用", now_ms);
        return;
    }
    if (cnt == 1u) {
        const app_entry_t *only = NULL;
        if (app_catalog_filter(st->catalog, NULL, role,
                               (uint32_t)st->form_factor, &only, 1u) == 1u && only) {
            emit_launch_app_id(st, only->id);
        }
        return;
    }
    request_overlay_role(st, SHELL_OVERLAY_LAUNCHER, role);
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

void shell_state_rebuild_launcher(shell_state_t *st)
{
    if (!st) {
        return;
    }
    const char *role = (st->launcher_role_filter[0] != '\0' &&
                        st->active_overlay == SHELL_OVERLAY_LAUNCHER)
                           ? st->launcher_role_filter
                           : NULL;
    if (st->catalog) {
        st->launcher_item_count = app_catalog_filter(
            st->catalog, st->search_query, role,
            (uint32_t)st->form_factor, st->launcher_items,
            SHELL_LAUNCHER_MAX_ITEMS);
    } else {
        st->launcher_item_count = 0u;
    }
    if (st->launcher_item_count > SHELL_LAUNCHER_MAX_ITEMS) {
        st->launcher_item_count = SHELL_LAUNCHER_MAX_ITEMS;
    }
    shell_launcher_grid_t g;
    memset(&g, 0, sizeof(g));
    if (st->active_overlay == SHELL_OVERLAY_LAUNCHER) {
        shell_layout_launcher_grid(st->overlay_spec.width, st->overlay_spec.height,
                                   st->scale_pct, st->form_factor,
                                   st->launcher_item_count, &g);
    }
    if (st->launcher_item_count == 0u) {
        st->launcher_focus_idx = 0;
        st->launcher_page = 0u;
    } else {
        if (st->launcher_focus_idx < 0 ||
            (size_t)st->launcher_focus_idx >= st->launcher_item_count) {
            st->launcher_focus_idx = 0;
        }
        if (g.per_page > 0 && g.page_count > 0) {
            if (st->launcher_page >= (uint32_t)g.page_count) {
                st->launcher_page = (uint32_t)(g.page_count - 1);
            }
        } else {
            st->launcher_page = 0u;
        }
    }
    shell_state_mark_dirty(st, SHELL_SURFACE_OVERLAY);
}

void shell_state_set_catalog(shell_state_t *st, app_catalog_t *catalog)
{
    if (!st) {
        return;
    }
    st->catalog = catalog;
    shell_state_rebuild_launcher(st);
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

void shell_state_apply_window_list_v2(shell_state_t *st,
                                       const wm_evt_shell_window_list_v2_t *hdr,
                                       const wm_shell_window_info_v2_t *wins,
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
    if (count > 0u) {
        if (wins) {
            memcpy(st->windows, wins,
                   (size_t)count * sizeof(wm_shell_window_info_v2_t));
        } else {
            memset(st->windows, 0,
                   (size_t)count * sizeof(wm_shell_window_info_v2_t));
        }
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
        if (st->active_overlay == SHELL_OVERLAY_LAUNCHER) {
            shell_state_rebuild_launcher(st);
        }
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
    shell_state_mark_dirty(st, SHELL_SURFACE_MOBILE_HOME);
    if (st->active_overlay == SHELL_OVERLAY_OVERVIEW ||
        st->active_overlay == SHELL_OVERLAY_CONTROL) {
        shell_state_mark_dirty(st, SHELL_SURFACE_OVERLAY);
    }
}

void shell_state_apply_window_list(shell_state_t *st,
                                   const wm_evt_shell_window_list_t *hdr,
                                   const wm_shell_window_info_t *wins,
                                   uint32_t count)
{
    wm_evt_shell_window_list_v2_t v2hdr;
    wm_shell_window_info_v2_t conv[WM_SHELL_MAX_WINDOWS];
    if (!st || !hdr) {
        return;
    }
    if (count > WM_SHELL_MAX_WINDOWS) {
        count = WM_SHELL_MAX_WINDOWS;
    }
    memset(&v2hdr, 0, sizeof(v2hdr));
    v2hdr.generation = hdr->generation;
    v2hdr.focused_handle = hdr->focused_handle;
    v2hdr.form_factor = hdr->form_factor;
    v2hdr.scale_pct = hdr->scale_pct;
    v2hdr.flags = hdr->flags;
    v2hdr.count = hdr->count;
    memset(conv, 0, sizeof(conv));
    for (uint32_t i = 0; i < count; i++) {
        if (!wins) {
            break;
        }
        conv[i].handle = wins[i].handle;
        conv[i].pid = wins[i].pid;
        conv[i].layer = wins[i].layer;
        conv[i].mode = wins[i].mode;
        conv[i].flags = wins[i].flags;
        conv[i].frame_x = wins[i].frame_x;
        conv[i].frame_y = wins[i].frame_y;
        conv[i].frame_w = wins[i].frame_w;
        conv[i].frame_h = wins[i].frame_h;
        memcpy(conv[i].title, wins[i].title, sizeof(conv[i].title));
        conv[i].app_id[0] = '\0';
    }
    shell_state_apply_window_list_v2(st, &v2hdr, conv, count);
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

uint32_t shell_state_count_app_windows(const shell_state_t *st, const char *id)
{
    uint32_t n = 0u;
    if (!st || !id || id[0] == '\0') {
        return 0u;
    }
    for (uint32_t i = 0; i < st->window_count; i++) {
        if (strcmp(st->windows[i].app_id, id) == 0) {
            n++;
        }
    }
    return n;
}

static void handle_pinned_app_click(shell_state_t *st, const char *id, uint64_t now_ms)
{
    if (!st || !id || id[0] == '\0') {
        return;
    }
    for (uint32_t i = 0; i < st->window_count; i++) {
        if (strcmp(st->windows[i].app_id, id) != 0) {
            continue;
        }
        uint32_t handle = st->windows[i].handle;
        bool focused = (handle == st->focused_handle) &&
                       ((st->windows[i].flags & WM_SHELL_WIN_MINIMIZED) == 0u);
        if (!focused) {
            emit_wm_action(st, handle, WM_SHELL_ACT_ACTIVATE, now_ms);
        }
        return;
    }
    emit_launch_app_id(st, id);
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
    shell_layout_launcher_grid(st->overlay_spec.width, st->overlay_spec.height,
                               st->scale_pct, st->form_factor, item_count, &g);
    return g;
}

shell_rect_t shell_geom_launcher_cell(const shell_launcher_grid_t *g, size_t idx)
{
    return shell_layout_launcher_cell(g, idx);
}

static void handle_overlay_click(shell_state_t *st, int32_t px, int32_t py, uint64_t now_ms)
{
    uint32_t s = st->scale_pct;
    int32_t ow = (int32_t)st->overlay_spec.width;
    int32_t oh = (int32_t)st->overlay_spec.height;
    int32_t pad = ui_dp_to_px(16, s);

    if (st->active_overlay == SHELL_OVERLAY_LAUNCHER) {
        shell_launcher_grid_t grid = shell_geom_launcher_grid(st, st->launcher_item_count);
        if (grid.per_page > 0 && st->launcher_item_count > 0u) {
            uint32_t base = st->launcher_page * (uint32_t)grid.per_page;
            for (uint32_t local = 0; local < (uint32_t)grid.per_page; local++) {
                size_t idx = (size_t)base + (size_t)local;
                if (idx >= st->launcher_item_count) {
                    break;
                }
                shell_rect_t cr = shell_layout_launcher_cell(&grid, local);
                if (cr.w > 0 && cr.h > 0 && shell_rect_contains(cr, px, py)) {
                    emit_launch_app_id(st, st->launcher_items[idx]->id);
                    request_overlay(st, SHELL_OVERLAY_NONE);
                    return;
                }
            }
        }
        if (grid.prev_btn.w > 0 && shell_rect_contains(grid.prev_btn, px, py)) {
            if (st->launcher_page > 0u) {
                st->launcher_page--;
                st->launcher_focus_idx = (int32_t)(st->launcher_page * (uint32_t)grid.per_page);
                if (st->launcher_item_count > 0u &&
                    (size_t)st->launcher_focus_idx >= st->launcher_item_count) {
                    st->launcher_focus_idx = 0;
                }
                shell_state_mark_dirty(st, SHELL_SURFACE_OVERLAY);
            }
            return;
        }
        if (grid.next_btn.w > 0 && shell_rect_contains(grid.next_btn, px, py)) {
            if (grid.page_count > 0 &&
                st->launcher_page + 1u < (uint32_t)grid.page_count) {
                st->launcher_page++;
                st->launcher_focus_idx = (int32_t)(st->launcher_page * (uint32_t)grid.per_page);
                if (st->launcher_item_count > 0u &&
                    (size_t)st->launcher_focus_idx >= st->launcher_item_count) {
                    st->launcher_focus_idx = 0;
                }
                shell_state_mark_dirty(st, SHELL_SURFACE_OVERLAY);
            }
            return;
        }
        if (grid.power_btn.w > 0 && shell_rect_contains(grid.power_btn, px, py)) {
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
        if (grid.split_btn.w > 0 && shell_rect_contains(grid.split_btn, px, py)) {
            emit_wm_action(st, 0u, WM_SHELL_ACT_TOGGLE_COMPACT_SPLIT, now_ms);
            request_overlay(st, SHELL_OVERLAY_NONE);
            return;
        }
        if (grid.terminal_btn.w > 0 && shell_rect_contains(grid.terminal_btn, px, py)) {
            launch_shortcut_role(st, "terminal", now_ms);
            if (st->active_overlay == SHELL_OVERLAY_LAUNCHER &&
                st->launcher_role_filter[0] == '\0') {
                request_overlay(st, SHELL_OVERLAY_NONE);
            }
            return;
        }
        return;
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
                launch_shortcut_role(st, "terminal", now_ms);
                if (st->active_overlay == SHELL_OVERLAY_OVERVIEW) {
                    request_overlay(st, SHELL_OVERLAY_NONE);
                }
            }
            return;
        }

        /* Window cards grid (shared layout with render) */
        shell_overview_grid_t og;
        shell_layout_overview_grid((uint32_t)ow, (uint32_t)oh, s,
                                   st->form_factor, &og);
        int32_t close_sz = ui_dp_to_px(28, s);

        for (uint32_t i = 0; i < st->window_count; i++) {
            shell_rect_t cr = shell_layout_overview_card(&og, i);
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
                    launch_shortcut_role(st, "settings", now_ms);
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
        if (st->form_factor == SHELL_FORM_DESKTOP ||
            st->form_factor == SHELL_FORM_COMPACT) {
            uint32_t form = (uint32_t)st->form_factor;
            const app_entry_t *pinned[8];
            size_t np = app_catalog_pinned(st->catalog, form, pinned, 8u);
            const shell_surface_spec_t *sp = &st->chrome_layout.chrome[SHELL_SURFACE_PRIMARY_BAR];
            shell_bar_slots_t slots;
            shell_layout_bar_slots(sp->width, sp->height, s, st->form_factor, np, &slots);
            if (shell_rect_contains(slots.launcher, px, py)) {
                toggle_overlay(st, SHELL_OVERLAY_LAUNCHER);
                return;
            }
            if (st->form_factor == SHELL_FORM_COMPACT &&
                slots.split.w > 0 && shell_rect_contains(slots.split, px, py)) {
                emit_wm_action(st, 0u, WM_SHELL_ACT_TOGGLE_COMPACT_SPLIT, now_ms);
                return;
            }
            if (shell_rect_contains(slots.overview, px, py)) {
                toggle_overlay(st, SHELL_OVERLAY_OVERVIEW);
                return;
            }
            for (size_t i = 0; i < slots.app_slots && i < np; i++) {
                if (shell_rect_contains(slots.apps[i], px, py)) {
                    handle_pinned_app_click(st, pinned[i]->id, now_ms);
                    return;
                }
            }
            return;
        } else {
            /* Mobile NavBar: [Back] [Home pill] [Overview] */
            int32_t nw = (int32_t)st->chrome_layout.chrome[SHELL_SURFACE_PRIMARY_BAR].width;
            int32_t third = nw / 3;
            if (px < third || px < 2 * third) {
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

        /* Bottom Mobile Dock: All Apps + pinned apps in shared slots */
        const app_entry_t *pinned[8];
        size_t np = app_catalog_pinned(st->catalog, SHELL_FORM_MOBILE, pinned, 8u);
        shell_bar_slots_t slots;
        shell_layout_bar_slots((uint32_t)hw, (uint32_t)hh, s, SHELL_FORM_MOBILE,
                               np, &slots);
        if (shell_rect_contains(slots.launcher, px, py)) {
            toggle_overlay(st, SHELL_OVERLAY_LAUNCHER);
            return;
        }
        for (size_t i = 0; i < slots.app_slots && i < np; i++) {
            if (shell_rect_contains(slots.apps[i], px, py)) {
                handle_pinned_app_click(st, pinned[i]->id, now_ms);
                return;
            }
        }
        /* Monitor widget card */
        shell_rect_t mon_card = { pad, ui_dp_to_px(140, s), hw - 2 * pad, ui_dp_to_px(110, s) };
        if (shell_rect_contains(mon_card, px, py)) {
            launch_shortcut_role(st, "system-monitor", now_ms);
            return;
        }
        /* Storage & SSH widget card */
        shell_rect_t sto_card = { pad, ui_dp_to_px(264, s), hw - 2 * pad, ui_dp_to_px(96, s) };
        if (shell_rect_contains(sto_card, px, py)) {
            launch_shortcut_role(st, "file-manager", now_ms);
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
            st->launcher_page = 0u;
            shell_state_rebuild_launcher(st);
            shell_state_mark_dirty(st, SHELL_SURFACE_OVERLAY);
        } else {
            request_overlay(st, SHELL_OVERLAY_NONE);
        }
        return;
    }
    if (st->active_overlay == SHELL_OVERLAY_LAUNCHER) {
        shell_launcher_grid_t grid = shell_geom_launcher_grid(st, st->launcher_item_count);
        size_t n = st->launcher_item_count;
        if (keycode == SHELL_KEY_ENTER) {
            if (n > 0u) {
                size_t idx = (st->launcher_focus_idx >= 0 &&
                              (size_t)st->launcher_focus_idx < n)
                                 ? (size_t)st->launcher_focus_idx : 0u;
                emit_launch_app_id(st, st->launcher_items[idx]->id);
                request_overlay(st, SHELL_OVERLAY_NONE);
            }
            return;
        }
        if (keycode == SHELL_KEY_BACKSPACE) {
            size_t len = strlen(st->search_query);
            if (len > 0u) {
                st->search_query[len - 1u] = '\0';
                st->launcher_focus_idx = 0;
                st->launcher_page = 0u;
                shell_state_rebuild_launcher(st);
            }
            return;
        }
        if (keycode == SHELL_KEY_TAB || keycode == SHELL_KEY_RIGHT ||
            keycode == SHELL_KEY_DOWN || keycode == SHELL_KEY_LEFT ||
            keycode == SHELL_KEY_UP) {
            if (n > 0u) {
                int32_t cur = (st->launcher_focus_idx >= 0 &&
                               (size_t)st->launcher_focus_idx < n)
                                  ? st->launcher_focus_idx : 0;
                if (keycode == SHELL_KEY_LEFT || keycode == SHELL_KEY_UP) {
                    cur = (cur + (int32_t)n - 1) % (int32_t)n;
                } else {
                    cur = (cur + 1) % (int32_t)n;
                }
                st->launcher_focus_idx = cur;
                if (grid.per_page > 0) {
                    uint32_t page = (uint32_t)cur / (uint32_t)grid.per_page;
                    if (grid.page_count > 0 && page >= (uint32_t)grid.page_count) {
                        page = (uint32_t)(grid.page_count - 1);
                    }
                    st->launcher_page = page;
                }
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
                st->launcher_page = 0u;
                shell_state_rebuild_launcher(st);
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
