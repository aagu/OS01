/*
 * user/settings/settings_ui.c — Declarative libui.so view for /bin/settings (GUI-7D).
 *
 * Pure C11, zero floating-point, zero libgui/libinput dependency.
 * All overlays (UI_DIALOG) are declared AFTER page content so modal focus
 * and hit barriers sit on top of all flow nodes.
 */
#include "settings_model.h"

#include <stdio.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include <ui/ui.h>
#include <ui/widgets.h>

uint64_t settings_ui_monotonic_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0ull;
    }
    return (uint64_t)ts.tv_sec * 1000ull + (uint64_t)(ts.tv_nsec / 1000000l);
}

static ui_style_t st_col(int32_t gap_dp)
{
    ui_style_t s;
    memset(&s, 0, sizeof(s));
    s.dir = UI_DIR_COLUMN;
    s.w = UI_SIZE_GROW(1);
    s.h = UI_SIZE_FIT();
    s.gap_dp = gap_dp;
    return s;
}

static ui_style_t st_row(int32_t gap_dp)
{
    ui_style_t s;
    memset(&s, 0, sizeof(s));
    s.dir = UI_DIR_ROW;
    s.w = UI_SIZE_GROW(1);
    s.h = UI_SIZE_FIT();
    s.gap_dp = gap_dp;
    s.align = UI_ALIGN_CENTER;
    return s;
}

static ui_text_style_t tst_text(int32_t size_dp, uint32_t color)
{
    ui_text_style_t t;
    memset(&t, 0, sizeof(t));
    t.family = GFX_FONT_FAMILY_SANS;
    t.size_dp = size_dp;
    t.color_argb = color;
    return t;
}

static void build_appearance(ui_ctx_t *ctx, settings_model_t *m, uint64_t now_ms)
{
    const ui_color_scheme_t *c = ui_get_theme(ctx);

    ui_text(ctx, "sec_sub_seed", "Color Seed", tst_text(UI_TEXT_TITLE, c->on_surface));
    ui_style_t chip_row = st_row(UI_SPACE_2);
    chip_row.wrap = true;
    UI_ROW(ctx, "seed_row", chip_row) {
        static const char *const names[4] = { "Sage", "Slate", "Orchid", "Clay" };
        for (int i = 0; i < 4; i++) {
            bool sel = (m->cfg.theme_seed == (uint32_t)i);
            bool prev = sel;
            UI_ID_INDEX(ctx, (uint64_t)i) {
                if (ui_chip(ctx, "seed_chip", names[i], GFX_ICON_COUNT,
                            UI_CHIP_FILTER, &sel, true) && sel != prev) {
                    (void)settings_model_set_seed(m, (uint32_t)i, now_ms);
                    ui_set_theme(ctx, (ui_seed_t)m->cfg.theme_seed, m->cfg.dark_mode);
                }
            }
        }
    }

    ui_style_t card_st = st_col(UI_SPACE_2);
    card_st.padding = UI_EDGES_ALL(UI_SPACE_3);
    UI_CARD(ctx, "dark_card", UI_CARD_FILLED, card_st) {
        bool dark = m->cfg.dark_mode;
        if (ui_switch(ctx, "dark_switch", "Dark Mode", &dark, true)) {
            (void)settings_model_toggle_dark(m, now_ms);
            ui_set_theme(ctx, (ui_seed_t)m->cfg.theme_seed, m->cfg.dark_mode);
        }
    }

    ui_text(ctx, "sec_sub_ring", "Focus Ring", tst_text(UI_TEXT_TITLE, c->on_surface));
    UI_ROW(ctx, "ring_row", chip_row) {
        static const char *const labels[3] = { "Ring 0dp", "Ring 1dp", "Ring 2dp" };
        for (int i = 0; i < 3; i++) {
            bool sel = (m->cfg.focus_ring_dp == (uint8_t)i);
            bool prev = sel;
            UI_ID_INDEX(ctx, (uint64_t)i) {
                if (ui_chip(ctx, "ring_chip", labels[i], GFX_ICON_COUNT,
                            UI_CHIP_FILTER, &sel, true) && sel != prev) {
                    (void)settings_model_set_focus_ring(m, (uint8_t)i, now_ms);
                }
            }
        }
    }

    ui_text(ctx, "sec_sub_wp", "Wallpaper", tst_text(UI_TEXT_TITLE, c->on_surface));
    UI_COLUMN(ctx, "wp_list", st_col(UI_SPACE_1)) {
        bool is_none = (strcmp(m->cfg.wallpaper, "none") == 0);
        if (ui_list_item(ctx, "wp_none", "Wallpaper: None", NULL,
                         GFX_ICON_COUNT, is_none ? "Active" : NULL, is_none, true)) {
            (void)settings_model_select_wallpaper(m, "none", now_ms);
        }
        for (size_t i = 0; i < m->wallpaper_count; i++) {
            const char *wp = m->wallpapers[i];
            const char *base = strrchr(wp, '/');
            const char *lbl = base ? base + 1 : wp;
            bool active = (strcmp(m->cfg.wallpaper, wp) == 0);
            UI_ID_INDEX(ctx, (uint64_t)(i + 1u)) {
                if (ui_list_item(ctx, "wp_item", lbl, NULL,
                                 GFX_ICON_COUNT, active ? "Active" : NULL, active, true)) {
                    (void)settings_model_select_wallpaper(m, wp, now_ms);
                }
            }
        }
    }
}

static void build_display(ui_ctx_t *ctx, settings_model_t *m, uint64_t now_ms)
{
    const ui_color_scheme_t *c = ui_get_theme(ctx);

    ui_text(ctx, "sec_sub_scale", "Display Scale", tst_text(UI_TEXT_TITLE, c->on_surface));
    ui_style_t chip_row = st_row(UI_SPACE_2);
    chip_row.wrap = true;
    UI_ROW(ctx, "scale_row", chip_row) {
        static const uint32_t scales[4] = { 100u, 125u, 150u, 200u };
        static const char *const labels[4] = { "100%", "125%", "150%", "200%" };
        for (int i = 0; i < 4; i++) {
            bool sel = (m->cfg.scale_pct == scales[i]);
            bool prev = sel;
            UI_ID_INDEX(ctx, (uint64_t)i) {
                if (ui_chip(ctx, "scale_chip", labels[i], GFX_ICON_COUNT,
                            UI_CHIP_FILTER, &sel, true) && sel != prev) {
                    (void)settings_model_set_scale(m, scales[i], now_ms);
                    ui_set_scale_pct(ctx, scales[i]);
                }
            }
        }
    }

    ui_style_t card_st = st_col(UI_SPACE_2);
    card_st.padding = UI_EDGES_ALL(UI_SPACE_3);
    UI_CARD(ctx, "tty_sync_card", UI_CARD_FILLED, card_st) {
        bool sync = m->cfg.tty_sync;
        if (ui_switch(ctx, "tty_sync_sw", "Sync TTY Scale (setscale --all)", &sync, true)) {
            (void)settings_model_toggle_tty_sync(m, now_ms);
        }
    }

    ui_text(ctx, "sec_sub_res", "Resolution Modes", tst_text(UI_TEXT_TITLE, c->on_surface));
    UI_COLUMN(ctx, "res_list", st_col(UI_SPACE_1)) {
        if (m->display_modes.count == 0u) {
            ui_text(ctx, "res_empty", "No display modes reported",
                    tst_text(UI_TEXT_BODY, c->on_surface_variant));
        }
        for (size_t i = 0; i < m->display_modes.count; i++) {
            uint32_t rw = m->display_modes.modes[i].width;
            uint32_t rh = m->display_modes.modes[i].height;
            bool cur = m->display_modes.has_current &&
                       m->display_modes.current_w == rw &&
                       m->display_modes.current_h == rh;
            char buf[48];
            snprintf(buf, sizeof(buf), "%ux%u", (unsigned)rw, (unsigned)rh);
            UI_ID_INDEX(ctx, (uint64_t)i) {
                if (ui_list_item(ctx, "res_item", buf, NULL,
                                 GFX_ICON_COUNT, cur ? "Active" : NULL, cur, true)) {
                    (void)settings_model_apply_resolution(m, rw, rh, now_ms);
                }
            }
        }
    }
}

static void build_services(ui_ctx_t *ctx, settings_model_t *m, uint64_t now_ms)
{
    const ui_color_scheme_t *c = ui_get_theme(ctx);

    ui_style_t card_st = st_col(UI_SPACE_2);
    card_st.padding = UI_EDGES_ALL(UI_SPACE_4);
    UI_CARD(ctx, "net_card", UI_CARD_FILLED, card_st) {
        char line1[96], line2[96];
        snprintf(line1, sizeof(line1), "IPv4: %s",
                 m->sysinfo.has_ip ? m->sysinfo.ip_addr : "Unavailable");
        snprintf(line2, sizeof(line2), "Wi-Fi: Unavailable (no driver)   USB Mounts: %u",
                 (unsigned)m->mount_count);
        ui_text(ctx, "net_ip", line1, tst_text(UI_TEXT_BODY, c->on_surface));
        ui_text(ctx, "net_meta", line2, tst_text(UI_TEXT_BODY, c->on_surface_variant));
    }

    UI_CARD(ctx, "ssh_card", UI_CARD_OUTLINED, card_st) {
        char ssh_lbl[64];
        if (m->ssh.running) {
            snprintf(ssh_lbl, sizeof(ssh_lbl), "SSH (dropbear) - Running (PID %lld)",
                     (long long)m->ssh.pid);
        } else {
            snprintf(ssh_lbl, sizeof(ssh_lbl), "SSH (dropbear) - Stopped");
        }
        bool running = m->ssh.running;
        if (ui_switch(ctx, "ssh_sw", ssh_lbl, &running, true)) {
            (void)settings_model_toggle_ssh(m, "/bin/dropbear", now_ms);
        }
    }

    UI_ROW(ctx, "svc_actions", st_row(UI_SPACE_2)) {
        if (ui_button(ctx, "btn_refresh", "Refresh", GFX_ICON_COUNT, UI_BTN_TONAL, true)) {
            settings_model_refresh_system(m, "/proc", "/usr/share/wallpapers");
            settings_model_show_snackbar(m, "System status refreshed", now_ms);
        }
    }
}

static void build_system(ui_ctx_t *ctx, settings_model_t *m, uint64_t now_ms)
{
    const ui_color_scheme_t *c = ui_get_theme(ctx);

    ui_style_t card_st = st_col(UI_SPACE_2);
    card_st.padding = UI_EDGES_ALL(UI_SPACE_4);
    UI_CARD(ctx, "sys_card", UI_CARD_FILLED, card_st) {
        char l1[128], l2[128], l3[128];
        snprintf(l1, sizeof(l1), "OS: %s %s (%s)",
                 m->sysinfo.sysname, m->sysinfo.release, m->sysinfo.machine);
        uint64_t up_m = m->sysinfo.uptime_sec / 60ull;
        uint64_t up_s = m->sysinfo.uptime_sec % 60ull;
        snprintf(l2, sizeof(l2), "Uptime: %llum %llus",
                 (unsigned long long)up_m, (unsigned long long)up_s);
        snprintf(l3, sizeof(l3), "Memory: %llu / %llu MiB available",
                 (unsigned long long)(m->sysinfo.mem_avail_kb / 1024ull),
                 (unsigned long long)(m->sysinfo.mem_total_kb / 1024ull));
        ui_text(ctx, "sys_os", l1, tst_text(UI_TEXT_BODY, c->on_surface));
        ui_text(ctx, "sys_up", l2, tst_text(UI_TEXT_BODY, c->on_surface_variant));
        ui_text(ctx, "sys_mem", l3, tst_text(UI_TEXT_BODY, c->on_surface_variant));
    }

    ui_style_t act_row = st_row(UI_SPACE_2);
    act_row.wrap = true;
    UI_ROW(ctx, "sys_actions", act_row) {
        if (ui_button(ctx, "btn_bugreport",
                      m->job.active ? "Running command..." : "Collect Bug Report",
                      GFX_ICON_COUNT, UI_BTN_FILLED, !m->job.active)) {
            (void)settings_model_run_bugreport(m, now_ms);
        }
        if (ui_button(ctx, "btn_reboot", "Reboot", GFX_ICON_COUNT, UI_BTN_OUTLINED, true)) {
            settings_model_request_confirm(m, SETTINGS_CONFIRM_REBOOT);
        }
        if (ui_button(ctx, "btn_poweroff", "Power Off", GFX_ICON_COUNT, UI_BTN_FILLED, true)) {
            settings_model_request_confirm(m, SETTINGS_CONFIRM_POWEROFF);
        }
    }
}

void settings_ui_build(ui_ctx_t *ctx, settings_model_t *m)
{
    static const char *const sec_titles[SETTINGS_SEC_COUNT] = {
        "Appearance", "Display", "Services", "System"
    };
    static const ui_nav_item_t nav_items[SETTINGS_SEC_COUNT] = {
        { GFX_ICON_SETTINGS, "Appearance" },
        { GFX_ICON_SETTINGS, "Display" },
        { GFX_ICON_WIFI,     "Services" },
        { GFX_ICON_MONITOR,     "System" },
    };

    if (!ctx || !m) return;
    uint64_t now_ms = settings_ui_monotonic_ms();
    const ui_color_scheme_t *c = ui_get_theme(ctx);
    bool mobile = (ui_form_factor(ctx) == UI_FORM_MOBILE);
    int32_t sel_sec = (int32_t)m->section;

    ui_style_t root_st;
    memset(&root_st, 0, sizeof(root_st));
    root_st.dir = mobile ? UI_DIR_COLUMN : UI_DIR_ROW;
    root_st.w = UI_SIZE_GROW(1);
    root_st.h = UI_SIZE_GROW(1);
    root_st.bg_argb = c->surface;

    ui_style_t content_st;
    memset(&content_st, 0, sizeof(content_st));
    content_st.dir = UI_DIR_COLUMN;
    content_st.w = UI_SIZE_GROW(1);
    content_st.h = UI_SIZE_GROW(1);
    content_st.padding = UI_EDGES_ALL(UI_SPACE_4);
    content_st.gap_dp = UI_SPACE_3;

    UI_BOX(ctx, "settings_root", root_st) {
        if (!mobile) {
            if (ui_nav_rail(ctx, "nav_rail", nav_items, SETTINGS_SEC_COUNT, &sel_sec)) {
                settings_model_set_section(m, (settings_section_t)sel_sec);
            }
        }

        UI_SCROLL_VIEW(ctx, "content_scroll", content_st) {
            ui_text(ctx, "sec_title", sec_titles[m->section],
                    tst_text(UI_TEXT_HEADLINE, c->on_surface));

            switch (m->section) {
            case SETTINGS_SEC_APPEARANCE:
                build_appearance(ctx, m, now_ms);
                break;
            case SETTINGS_SEC_DISPLAY:
                build_display(ctx, m, now_ms);
                break;
            case SETTINGS_SEC_SERVICES:
                build_services(ctx, m, now_ms);
                break;
            case SETTINGS_SEC_SYSTEM:
                build_system(ctx, m, now_ms);
                break;
            default:
                break;
            }
        }

        if (mobile) {
            if (ui_nav_bar(ctx, "nav_bar", nav_items, SETTINGS_SEC_COUNT, &sel_sec)) {
                settings_model_set_section(m, (settings_section_t)sel_sec);
            }
        }
    }

    /* Snackbar banner (non-modal, above main flow) */
    if (m->snackbar_visible && m->snackbar[0] != '\0') {
        ui_style_t sb_st;
        memset(&sb_st, 0, sizeof(sb_st));
        sb_st.dir = UI_DIR_ROW;
        sb_st.w = UI_SIZE_FIT();
        sb_st.h = UI_SIZE_FIT();
        sb_st.padding = UI_EDGES_XY(UI_SPACE_4, UI_SPACE_2);
        sb_st.bg_argb = c->on_surface;
        sb_st.radius_dp = UI_RADIUS_WINDOW;
        sb_st.elevation = 2u;
        UI_ROW(ctx, "snackbar", sb_st) {
            ui_text(ctx, "snackbar_txt", m->snackbar,
                    tst_text(UI_TEXT_BODY, c->surface));
        }
    }

    /* Confirmation Dialog MUST be declared AFTER page content (GUI-7D rule). */
    bool dlg_open = (m->confirm != SETTINGS_CONFIRM_NONE);
    if (dlg_open) {
        const char *title = (m->confirm == SETTINGS_CONFIRM_REBOOT)
                                ? "Confirm System Reboot?"
                                : "Confirm System Power Off?";
        UI_DIALOG(ctx, "confirm_dlg", title, &dlg_open) {
            ui_text(ctx, "dlg_msg",
                    "This action will interrupt active sessions.",
                    tst_text(UI_TEXT_BODY, c->on_surface_variant));
            UI_ROW(ctx, "dlg_btns", st_row(UI_SPACE_2)) {
                ui_spacer(ctx, 1);
                if (ui_button(ctx, "dlg_cancel", "Cancel", GFX_ICON_COUNT, UI_BTN_TEXT, true)) {
                    settings_model_cancel_confirm(m);
                }
                if (ui_button(ctx, "dlg_ok", "Confirm", GFX_ICON_COUNT, UI_BTN_FILLED, true)) {
                    (void)settings_model_accept_confirm(m, now_ms);
                }
            }
        }
        if (!dlg_open && m->confirm != SETTINGS_CONFIRM_NONE) {
            settings_model_cancel_confirm(m);
        }
    }
}
