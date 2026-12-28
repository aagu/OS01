/*
 * user/settings/settings_render.c — Material Design 3 zero-float renderer for /bin/settings (GUI-6G)
 */
#include "settings_render.h"

#include "gfx_cjk_font.h"
#include "gui/gui_m3_widgets.h"

#include <stdio.h>
#include <string.h>

static void draw_chip(gfx_surface_t *surf,
                      const gui_m3_theme_t *th,
                      settings_rect_t r,
                      const char *label,
                      bool selected,
                      uint32_t scale_pct)
{
    int32_t rad = gui_dp_to_px(10, scale_pct);
    uint32_t bg = selected ? th->scheme.secondary_container : th->scheme.surface_container_high;
    uint32_t fg = selected ? th->scheme.on_secondary_container : th->scheme.on_surface;
    gfx_m3_fill_rrect(surf, r.x, r.y, r.w, r.h, rad, bg);
    if (selected) {
        gfx_m3_stroke_rrect(surf, r.x, r.y, r.w, r.h, rad, gui_dp_to_px(2, scale_pct), th->scheme.primary);
    } else {
        gfx_m3_stroke_rrect(surf, r.x, r.y, r.w, r.h, rad, 1, th->scheme.outline_variant);
    }
    int32_t tw = gfx_cjk_measure_text(label, scale_pct);
    int32_t tx = r.x + (r.w - tw) / 2;
    if (tx < r.x + gui_dp_to_px(6, scale_pct)) tx = r.x + gui_dp_to_px(6, scale_pct);
    int32_t ty = r.y + (r.h - gui_dp_to_px(14, scale_pct)) / 2;
    gfx_cjk_draw_text(surf, label, tx, ty, scale_pct, fg);
}

static void draw_toggle_row(gfx_surface_t *surf,
                            const gui_m3_theme_t *th,
                            settings_rect_t r,
                            const char *title,
                            bool enabled,
                            uint32_t scale_pct)
{
    int32_t rad = gui_dp_to_px(12, scale_pct);
    gfx_m3_fill_rrect(surf, r.x, r.y, r.w, r.h, rad, th->scheme.surface_container);
    gfx_m3_stroke_rrect(surf, r.x, r.y, r.w, r.h, rad, 1, th->scheme.outline_variant);

    int32_t tx = r.x + gui_dp_to_px(14, scale_pct);
    int32_t ty = r.y + (r.h - gui_dp_to_px(14, scale_pct)) / 2;
    gfx_cjk_draw_text(surf, title, tx, ty, scale_pct, th->scheme.on_surface);

    /* Pill switch on right */
    int32_t sw = gui_dp_to_px(44, scale_pct);
    int32_t sh = gui_dp_to_px(24, scale_pct);
    int32_t sx = r.x + r.w - sw - gui_dp_to_px(14, scale_pct);
    int32_t sy = r.y + (r.h - sh) / 2;
    gfx_m3_fill_rrect(surf, sx, sy, sw, sh, sh / 2,
                      enabled ? th->scheme.primary : th->scheme.surface_container_highest);
    int32_t knob_r = gui_dp_to_px(8, scale_pct);
    int32_t kx = enabled ? (sx + sw - knob_r - gui_dp_to_px(4, scale_pct))
                         : (sx + knob_r + gui_dp_to_px(4, scale_pct));
    gfx_m3_fill_circle(surf, kx, sy + sh / 2, knob_r,
                       enabled ? th->scheme.on_primary : th->scheme.outline);
}

static void draw_list_row(gfx_surface_t *surf,
                          const gui_m3_theme_t *th,
                          settings_rect_t r,
                          const char *label,
                          bool active,
                          uint32_t scale_pct)
{
    int32_t rad = gui_dp_to_px(8, scale_pct);
    uint32_t bg = active ? th->scheme.primary_container : th->scheme.surface_container_low;
    uint32_t fg = active ? th->scheme.on_primary_container : th->scheme.on_surface;
    gfx_m3_fill_rrect(surf, r.x, r.y, r.w, r.h, rad, bg);
    gfx_m3_stroke_rrect(surf, r.x, r.y, r.w, r.h, rad, 1,
                        active ? th->scheme.primary : th->scheme.outline_variant);
    int32_t tx = r.x + gui_dp_to_px(12, scale_pct);
    int32_t ty = r.y + (r.h - gui_dp_to_px(14, scale_pct)) / 2;
    gfx_cjk_draw_text(surf, label, tx, ty, scale_pct, fg);
}

static void draw_button(gfx_surface_t *surf,
                        const gui_m3_theme_t *th,
                        settings_rect_t r,
                        const char *label,
                        bool danger,
                        uint32_t scale_pct)
{
    int32_t rad = gui_dp_to_px(10, scale_pct);
    uint32_t bg = danger ? th->scheme.error : th->scheme.primary;
    uint32_t fg = danger ? th->scheme.on_error : th->scheme.on_primary;
    gfx_m3_fill_rrect(surf, r.x, r.y, r.w, r.h, rad, bg);
    int32_t tw = gfx_cjk_measure_text(label, scale_pct);
    int32_t tx = r.x + (r.w - tw) / 2;
    if (tx < r.x + gui_dp_to_px(6, scale_pct)) tx = r.x + gui_dp_to_px(6, scale_pct);
    int32_t ty = r.y + (r.h - gui_dp_to_px(14, scale_pct)) / 2;
    gfx_cjk_draw_text(surf, label, tx, ty, scale_pct, fg);
}

void settings_render_frame(gfx_surface_t *surf,
                           const settings_model_t *m,
                           const settings_layout_t *lay)
{
    if (!surf || !surf->pixels || !m || !lay) return;

    gui_m3_theme_t th;
    gui_m3_theme_init(&th, (gfx_seed_t)m->cfg.theme_seed, m->cfg.dark_mode ? 1 : 0, lay->scale_pct);
    uint32_t s = lay->scale_pct;

    /* Background */
    gfx_m3_fill_rect(surf, 0, 0, surf->width, surf->height, th.scheme.surface);

    /* Navigation rail / mobile tab bar */
    gfx_m3_fill_rect(surf, lay->nav_area.x, lay->nav_area.y,
                     lay->nav_area.w, lay->nav_area.h,
                     th.scheme.surface_container_low);

    if (lay->form != SETTINGS_FORM_MOBILE) {
        gfx_cjk_draw_text(surf, "Settings",
                          lay->nav_area.x + gui_dp_to_px(16, s),
                          gui_dp_to_px(18, s),
                          s, th.scheme.on_surface);
    }

    static const char *const nav_labels[SETTINGS_SEC_COUNT] = {
        "Appearance", "Display", "Services", "System"
    };
    static const char *const nav_short[SETTINGS_SEC_COUNT] = {
        "Theme", "Display", "Net/Svc", "System"
    };

    for (int i = 0; i < (int)SETTINGS_SEC_COUNT; i++) {
        bool sel = (m->section == (settings_section_t)i);
        settings_rect_t nr = lay->nav_items[i];
        int32_t rad = gui_dp_to_px(lay->form == SETTINGS_FORM_MOBILE ? 0 : 12, s);
        if (sel) {
            gfx_m3_fill_rrect(surf, nr.x, nr.y, nr.w, nr.h, rad, th.scheme.secondary_container);
        }
        const char *lbl = (lay->form == SETTINGS_FORM_WIDE) ? nav_labels[i] : nav_short[i];
        int32_t tx = nr.x + gui_dp_to_px(12, s);
        if (lay->form == SETTINGS_FORM_MOBILE) {
            int32_t tw = gfx_cjk_measure_text(lbl, s);
            tx = nr.x + (nr.w - tw) / 2;
        }
        int32_t ty = nr.y + (nr.h - gui_dp_to_px(14, s)) / 2;
        gfx_cjk_draw_text(surf, lbl, tx, ty, s,
                          sel ? th.scheme.on_secondary_container : th.scheme.on_surface_variant);
    }

    /* Section Header */
    int32_t pad = gui_dp_to_px(16, s);
    int32_t hx = lay->content_area.x + pad;
    int32_t hy = lay->content_area.y + gui_dp_to_px(18, s);
    gfx_cjk_draw_text(surf, nav_labels[m->section], hx, hy, s, th.scheme.on_surface);

    /* Section Content */
    switch (m->section) {
    case SETTINGS_SEC_APPEARANCE: {
        static const char *const seed_names[4] = { "Sage", "Slate", "Orchid", "Clay" };
        for (int i = 0; i < 4; i++) {
            draw_chip(surf, &th, lay->seed_chips[i], seed_names[i],
                      m->cfg.theme_seed == (uint32_t)i, s);
        }
        draw_toggle_row(surf, &th, lay->dark_toggle, "Dark Mode", m->cfg.dark_mode, s);

        static const char *const focus_names[3] = { "Ring 0dp", "Ring 1dp", "Ring 2dp" };
        for (int i = 0; i < 3; i++) {
            draw_chip(surf, &th, lay->focus_chips[i], focus_names[i],
                      m->cfg.focus_ring_dp == (uint8_t)i, s);
        }

        for (size_t i = 0; i < lay->wp_row_count; i++) {
            if (i == 0u) {
                bool is_none = (strcmp(m->cfg.wallpaper, "none") == 0);
                draw_list_row(surf, &th, lay->wp_rows[i], "Wallpaper: None", is_none, s);
            } else {
                const char *wp = m->wallpapers[i - 1u];
                const char *base = strrchr(wp, '/');
                bool active = (strcmp(m->cfg.wallpaper, wp) == 0);
                draw_list_row(surf, &th, lay->wp_rows[i], base ? base + 1 : wp, active, s);
            }
        }
        break;
    }
    case SETTINGS_SEC_DISPLAY: {
        static const uint32_t scales[4] = { 100u, 125u, 150u, 200u };
        static const char *const scale_labels[4] = { "100%", "125%", "150%", "200%" };
        for (int i = 0; i < 4; i++) {
            draw_chip(surf, &th, lay->scale_chips[i], scale_labels[i],
                      m->cfg.scale_pct == scales[i], s);
        }
        draw_toggle_row(surf, &th, lay->tty_sync_toggle,
                        "Sync TTY Scale (setscale --all)", m->cfg.tty_sync, s);

        for (size_t i = 0; i < lay->res_row_count; i++) {
            char buf[48];
            uint32_t rw = m->display_modes.modes[i].width;
            uint32_t rh = m->display_modes.modes[i].height;
            bool cur = m->display_modes.has_current &&
                       m->display_modes.current_w == rw &&
                       m->display_modes.current_h == rh;
            snprintf(buf, sizeof(buf), "%ux%u%s", (unsigned)rw, (unsigned)rh, cur ? " (Active)" : "");
            draw_list_row(surf, &th, lay->res_rows[i], buf, cur, s);
        }
        break;
    }
    case SETTINGS_SEC_SERVICES: {
        int32_t info_y = lay->content_area.y + gui_dp_to_px(56, s);
        int32_t card_h = gui_dp_to_px(76, s);
        int32_t cw = lay->content_area.w - 2 * pad;
        gfx_m3_fill_rrect(surf, hx, info_y, cw, card_h, gui_dp_to_px(12, s), th.scheme.surface_container);
        char line1[96], line2[96];
        snprintf(line1, sizeof(line1), "IPv4: %s", m->sysinfo.has_ip ? m->sysinfo.ip_addr : "Unavailable");
        snprintf(line2, sizeof(line2), "Wi-Fi: Unavailable (no driver)   USB Mounts: %u",
                 (unsigned)m->mount_count);
        gfx_cjk_draw_text(surf, line1, hx + gui_dp_to_px(14, s), info_y + gui_dp_to_px(14, s), s, th.scheme.on_surface);
        gfx_cjk_draw_text(surf, line2, hx + gui_dp_to_px(14, s), info_y + gui_dp_to_px(42, s), s, th.scheme.on_surface_variant);

        char ssh_lbl[64];
        if (m->ssh.running) {
            snprintf(ssh_lbl, sizeof(ssh_lbl), "SSH (dropbear) — Running (PID %lld)", (long long)m->ssh.pid);
        } else {
            snprintf(ssh_lbl, sizeof(ssh_lbl), "SSH (dropbear) — Stopped");
        }
        draw_toggle_row(surf, &th, lay->ssh_toggle, ssh_lbl, m->ssh.running, s);
        draw_chip(surf, &th, lay->refresh_btn, "Refresh", false, s);
        break;
    }
    case SETTINGS_SEC_SYSTEM: {
        int32_t info_y = lay->content_area.y + gui_dp_to_px(56, s);
        int32_t card_h = gui_dp_to_px(132, s);
        int32_t cw = lay->content_area.w - 2 * pad;
        gfx_m3_fill_rrect(surf, hx, info_y, cw, card_h, gui_dp_to_px(12, s), th.scheme.surface_container);

        char l1[128], l2[128], l3[128];
        snprintf(l1, sizeof(l1), "OS: %s %s (%s)", m->sysinfo.sysname, m->sysinfo.release, m->sysinfo.machine);
        uint64_t up_m = m->sysinfo.uptime_sec / 60ull;
        uint64_t up_s = m->sysinfo.uptime_sec % 60ull;
        snprintf(l2, sizeof(l2), "Uptime: %llum %llus", (unsigned long long)up_m, (unsigned long long)up_s);
        snprintf(l3, sizeof(l3), "Memory: %llu / %llu MiB available",
                 (unsigned long long)(m->sysinfo.mem_avail_kb / 1024ull),
                 (unsigned long long)(m->sysinfo.mem_total_kb / 1024ull));

        gfx_cjk_draw_text(surf, l1, hx + gui_dp_to_px(14, s), info_y + gui_dp_to_px(16, s), s, th.scheme.on_surface);
        gfx_cjk_draw_text(surf, l2, hx + gui_dp_to_px(14, s), info_y + gui_dp_to_px(50, s), s, th.scheme.on_surface_variant);
        gfx_cjk_draw_text(surf, l3, hx + gui_dp_to_px(14, s), info_y + gui_dp_to_px(84, s), s, th.scheme.on_surface_variant);

        draw_button(surf, &th, lay->bugreport_btn,
                    m->job.active ? "Running command..." : "Collect Bug Report",
                    false, s);
        draw_chip(surf, &th, lay->reboot_btn, "Reboot", false, s);
        draw_button(surf, &th, lay->poweroff_btn, "Power Off", true, s);
        break;
    }
    default:
        break;
    }

    /* Confirmation Dialog */
    if (m->confirm != SETTINGS_CONFIRM_NONE) {
        gfx_m3_fill_rect(surf, 0, 0, surf->width, surf->height, 0x80000000u);
        gfx_m3_draw_shadow(surf, lay->dialog_box.x, lay->dialog_box.y,
                           lay->dialog_box.w, lay->dialog_box.h,
                           gui_dp_to_px(16, s), GFX_ELEVATION_2, m->cfg.dark_mode ? 1 : 0);
        gfx_m3_fill_rrect(surf, lay->dialog_box.x, lay->dialog_box.y,
                          lay->dialog_box.w, lay->dialog_box.h,
                          gui_dp_to_px(16, s), th.scheme.surface_container_high);
        const char *q = (m->confirm == SETTINGS_CONFIRM_REBOOT)
                            ? "Confirm System Reboot?"
                            : "Confirm System Power Off?";
        gfx_cjk_draw_text(surf, q,
                          lay->dialog_box.x + gui_dp_to_px(20, s),
                          lay->dialog_box.y + gui_dp_to_px(26, s),
                          s, th.scheme.on_surface);
        draw_chip(surf, &th, lay->dialog_cancel, "Cancel", false, s);
        draw_button(surf, &th, lay->dialog_ok, "Confirm", true, s);
    }

    /* Snackbar */
    if (m->snackbar_visible && m->snackbar[0] != '\0') {
        gfx_m3_fill_rrect(surf, lay->snackbar_rect.x, lay->snackbar_rect.y,
                          lay->snackbar_rect.w, lay->snackbar_rect.h,
                          gui_dp_to_px(8, s), th.scheme.on_surface);
        gfx_cjk_draw_text(surf, m->snackbar,
                          lay->snackbar_rect.x + gui_dp_to_px(14, s),
                          lay->snackbar_rect.y + (lay->snackbar_rect.h - gui_dp_to_px(14, s)) / 2,
                          s, th.scheme.surface);
    }
}
