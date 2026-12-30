/* user/ui_gallery/gallery_ui.c — Declarative MD3 Widget Gallery UI tree.
 *
 * Shared identically between /bin/ui_gallery and tools/tests/ui_gallery_golden_runner.c.
 * Consumes ONLY <ui/ui.h> and <ui/widgets.h> (zero libgui, zero libinput).
 */
#include "gallery_model.h"

#include <stdio.h>
#include <string.h>

static void text_heading(ui_ctx_t *ctx, const char *s)
{
    const ui_color_scheme_t *sc = ui_get_theme(ctx);
    ui_text_style_t ts;
    memset(&ts, 0, sizeof(ts));
    ts.family = GFX_FONT_FAMILY_SANS;
    ts.size_dp = 16;
    ts.color_argb = sc->on_surface;
    ui_text(ctx, NULL, s, ts);
}

static void text_body(ui_ctx_t *ctx, const char *s)
{
    const ui_color_scheme_t *sc = ui_get_theme(ctx);
    ui_text_style_t ts;
    memset(&ts, 0, sizeof(ts));
    ts.family = GFX_FONT_FAMILY_SANS;
    ts.size_dp = 13;
    ts.color_argb = sc->on_surface_variant;
    ts.wrap = true;
    ui_text(ctx, NULL, s, ts);
}

static void build_tab_controls(ui_ctx_t *ctx, gallery_model_t *m)
{
    ui_style_t sv_st;
    memset(&sv_st, 0, sizeof(sv_st));
    sv_st.w = UI_SIZE_GROW(1);
    sv_st.h = UI_SIZE_GROW(1);
    sv_st.padding = UI_EDGES_ALL(16);
    sv_st.gap_dp = 14;

    UI_SCROLL_VIEW(ctx, "controls_scroll", sv_st) {
        ui_style_t card_base;
        memset(&card_base, 0, sizeof(card_base));
        card_base.w = UI_SIZE_GROW(1);
        card_base.h = UI_SIZE_FIT();
        card_base.gap_dp = 12;

        UI_CARD(ctx, "card_buttons", UI_CARD_ELEVATED, card_base) {
            text_heading(ctx, "Buttons & Icon Buttons");
            ui_style_t row_st;
            memset(&row_st, 0, sizeof(row_st));
            row_st.w = UI_SIZE_GROW(1);
            row_st.h = UI_SIZE_FIT();
            row_st.gap_dp = 10;
            row_st.cross_gap_dp = 8;
            row_st.wrap = true;
            row_st.align = UI_ALIGN_CENTER;

            UI_ROW(ctx, NULL, row_st) {
                if (ui_button(ctx, "btn_filled", "Filled", GFX_ICON_APPS, UI_BTN_FILLED, true))
                    m->action_count++;
                if (ui_button(ctx, "btn_tonal", "Tonal", GFX_ICON_SETTINGS, UI_BTN_TONAL, true))
                    m->action_count++;
                if (ui_button(ctx, "btn_outlined", "Outlined", GFX_ICON_COUNT, UI_BTN_OUTLINED, true))
                    m->action_count++;
                if (ui_button(ctx, "btn_text", "Text", GFX_ICON_COUNT, UI_BTN_TEXT, true))
                    m->action_count++;
                (void)ui_button(ctx, "btn_disabled", "Disabled", GFX_ICON_COUNT, UI_BTN_FILLED, false);
            }

            UI_ROW(ctx, NULL, row_st) {
                (void)ui_icon_button(ctx, "ib_std", GFX_ICON_SEARCH, UI_ICON_BTN_STANDARD, false, true);
                (void)ui_icon_button(ctx, "ib_fill", GFX_ICON_WIFI, UI_ICON_BTN_FILLED, true, true);
                (void)ui_icon_button(ctx, "ib_tonal", GFX_ICON_VOLUME, UI_ICON_BTN_TONAL, true, true);
                (void)ui_icon_button(ctx, "ib_out", GFX_ICON_SUN, UI_ICON_BTN_OUTLINED, false, true);
            }
        }

        UI_CARD(ctx, "card_selection", UI_CARD_FILLED, card_base) {
            text_heading(ctx, "Selection Controls & Slider");
            ui_style_t row_st;
            memset(&row_st, 0, sizeof(row_st));
            row_st.w = UI_SIZE_GROW(1);
            row_st.h = UI_SIZE_FIT();
            row_st.gap_dp = 16;
            row_st.cross_gap_dp = 8;
            row_st.wrap = true;
            row_st.align = UI_ALIGN_CENTER;

            UI_ROW(ctx, NULL, row_st) {
                (void)ui_switch(ctx, "sw_notify", "Notifications", &m->switch_notify, true);
                (void)ui_switch(ctx, "sw_compact", "Compact Mode", &m->switch_compact, true);
                (void)ui_checkbox(ctx, "cb_sync", "Auto Sync", &m->check_sync, true);
                (void)ui_checkbox(ctx, "cb_tel", "Diagnostics", &m->check_telemetry, true);
            }

            UI_ROW(ctx, NULL, row_st) {
                (void)ui_radio(ctx, "rad_0", "Low", &m->radio_choice, 0, true);
                (void)ui_radio(ctx, "rad_1", "Balanced", &m->radio_choice, 1, true);
                (void)ui_radio(ctx, "rad_2", "High", &m->radio_choice, 2, true);
            }

            char vol_buf[40];
            snprintf(vol_buf, sizeof(vol_buf), "Volume: %d%%", m->slider_volume);
            text_body(ctx, vol_buf);
            (void)ui_slider(ctx, "slider_vol", &m->slider_volume, 0, 100, 4, true);
        }

        UI_CARD(ctx, "card_chips", UI_CARD_OUTLINED, card_base) {
            text_heading(ctx, "Chips");
            ui_style_t row_st;
            memset(&row_st, 0, sizeof(row_st));
            row_st.w = UI_SIZE_GROW(1);
            row_st.h = UI_SIZE_FIT();
            row_st.gap_dp = 8;
            row_st.cross_gap_dp = 8;
            row_st.wrap = true;

            UI_ROW(ctx, NULL, row_st) {
                (void)ui_chip(ctx, "chip_assist", "Assist", GFX_ICON_APPS, UI_CHIP_ASSIST, NULL, true);
                (void)ui_chip(ctx, "chip_md3", "MD3 Tokens", GFX_ICON_SETTINGS, UI_CHIP_FILTER, &m->chip_filter_md3, true);
                (void)ui_chip(ctx, "chip_utf8", "UTF-8 CJK", GFX_ICON_EDITOR, UI_CHIP_FILTER, &m->chip_filter_utf8, true);
                (void)ui_chip(ctx, "chip_input", "libui.so", GFX_ICON_PACKAGES, UI_CHIP_INPUT, &m->chip_input_tag, true);
            }
        }
    }
}

static void build_tab_vlist(ui_ctx_t *ctx, gallery_model_t *m)
{
    static const char *const k_sub_tabs[3] = { "All (10,000)", "Services", "Packages" };

    ui_style_t col_st;
    memset(&col_st, 0, sizeof(col_st));
    col_st.w = UI_SIZE_GROW(1);
    col_st.h = UI_SIZE_GROW(1);
    col_st.padding = UI_EDGES_ALL(16);
    col_st.gap_dp = 12;

    UI_COLUMN(ctx, "vlist_page", col_st) {
        (void)ui_tabs(ctx, "vlist_tabs", k_sub_tabs, 3u, &m->sub_tab);

        char info_buf[96];
        snprintf(info_buf, sizeof(info_buf),
                 "Virtualized 10,000-row list (selected #%d) — O(visible) Arena allocation.",
                 m->selected_vlist_row);
        text_body(ctx, info_buf);

        ui_style_t vl_st;
        memset(&vl_st, 0, sizeof(vl_st));
        vl_st.w = UI_SIZE_GROW(1);
        vl_st.h = UI_SIZE_GROW(1);
        vl_st.bg_argb = ui_get_theme(ctx)->surface_container_low;
        vl_st.border_argb = ui_get_theme(ctx)->outline_variant;
        vl_st.border_w_dp = 1;
        vl_st.radius_dp = 12;

        UI_VIRTUAL_LIST(ctx, "main_vlist", GALLERY_VLIST_COUNT, 48, vl_st, idx) {
            char title[48];
            char tag[24];
            snprintf(title, sizeof(title), "OS01 Item #%05u", idx);
            snprintf(tag, sizeof(tag), "Row %u", idx);
            gfx_icon_id_t ic = (idx % 3u == 0u) ? GFX_ICON_PACKAGES
                             : (idx % 3u == 1u) ? GFX_ICON_FILES
                                                : GFX_ICON_MONITOR;
            if (ui_list_item(ctx, "row", title, NULL, ic, tag,
                             m->selected_vlist_row == (int32_t)idx, true)) {
                m->selected_vlist_row = (int32_t)idx;
            }
        }
    }
}

static void build_tab_input(ui_ctx_t *ctx, gallery_model_t *m)
{
    ui_style_t sv_st;
    memset(&sv_st, 0, sizeof(sv_st));
    sv_st.w = UI_SIZE_GROW(1);
    sv_st.h = UI_SIZE_GROW(1);
    sv_st.padding = UI_EDGES_ALL(16);
    sv_st.gap_dp = 14;

    UI_SCROLL_VIEW(ctx, "input_scroll", sv_st) {
        ui_style_t card_base;
        memset(&card_base, 0, sizeof(card_base));
        card_base.w = UI_SIZE_GROW(1);
        card_base.h = UI_SIZE_FIT();
        card_base.gap_dp = 12;

        UI_CARD(ctx, "card_tf", UI_CARD_ELEVATED, card_base) {
            text_heading(ctx, "Single-Line UTF-8 TextFields");

            ui_textfield_opts_t o1;
            memset(&o1, 0, sizeof(o1));
            o1.label = "Display Name (Outlined)";
            o1.placeholder = "Enter UTF-8 text...";
            o1.variant = UI_TEXTFIELD_OUTLINED;
            o1.enabled = true;
            o1.error = m->tf_error;
            (void)ui_textfield(ctx, "tf_name", &m->tf_name, &o1);

            ui_textfield_opts_t o2;
            memset(&o2, 0, sizeof(o2));
            o2.label = "Quick Filter (Filled)";
            o2.placeholder = "Search widgets...";
            o2.variant = UI_TEXTFIELD_FILLED;
            o2.enabled = true;
            o2.error = false;
            (void)ui_textfield(ctx, "tf_search", &m->tf_search, &o2);

            (void)ui_checkbox(ctx, "cb_tf_err", "Simulate validation error", &m->tf_error, true);
        }

        UI_CARD(ctx, "card_overlays", UI_CARD_OUTLINED, card_base) {
            text_heading(ctx, "Modal Dialog & Popover Overlays");
            text_body(ctx, "Dialog traps Tab focus and blocks background clicks; Popover clamps to viewport.");

            ui_style_t row_st;
            memset(&row_st, 0, sizeof(row_st));
            row_st.w = UI_SIZE_GROW(1);
            row_st.h = UI_SIZE_FIT();
            row_st.gap_dp = 12;
            row_st.wrap = true;

            UI_ROW(ctx, NULL, row_st) {
                if (ui_button(ctx, "btn_open_dlg", "Open Dialog", GFX_ICON_OVERVIEW, UI_BTN_FILLED, true)) {
                    m->dialog_open = true;
                }
                if (ui_button(ctx, "btn_open_pop", "Open Popover", GFX_ICON_APPS, UI_BTN_TONAL, true)) {
                    m->popover_open = !m->popover_open;
                }
            }
        }
    }
}

static void build_tab_cards(ui_ctx_t *ctx, gallery_model_t *m)
{
    ui_style_t sv_st;
    memset(&sv_st, 0, sizeof(sv_st));
    sv_st.w = UI_SIZE_GROW(1);
    sv_st.h = UI_SIZE_GROW(1);
    sv_st.padding = UI_EDGES_ALL(16);
    sv_st.gap_dp = 14;

    UI_SCROLL_VIEW(ctx, "cards_scroll", sv_st) {
        ui_style_t card_base;
        memset(&card_base, 0, sizeof(card_base));
        card_base.w = UI_SIZE_GROW(1);
        card_base.h = UI_SIZE_FIT();
        card_base.gap_dp = 10;

        UI_CARD(ctx, "demo_elevated", UI_CARD_ELEVATED, card_base) {
            text_heading(ctx, "Elevated Card (L1 Shadow)");
            text_body(ctx, "Pure integer Flexbox + MD3 tokens from libui_theme.a.");
            if (ui_button(ctx, "btn_pop_mobile", "Quick Actions", GFX_ICON_SETTINGS, UI_BTN_TONAL, true)) {
                m->popover_open = !m->popover_open;
            }
        }

        UI_CARD(ctx, "demo_filled", UI_CARD_FILLED, card_base) {
            text_heading(ctx, "Filled Card");
            (void)ui_list_item(ctx, "li_a", "Zero-FP Core",
                               "libui.so strictly links libwm, libgfx, libc",
                               GFX_ICON_TERMINAL, "OK", false, true);
        }

        UI_CARD(ctx, "demo_outlined", UI_CARD_OUTLINED, card_base) {
            text_heading(ctx, "Outlined Card");
            (void)ui_list_item(ctx, "li_b", "Event-Driven",
                               "poll() loop, 0 dirty rects on idle frames",
                               GFX_ICON_MONITOR, "0%", true, true);
        }
    }
}

void ui_gallery_build(ui_ctx_t *ctx, gallery_model_t *m)
{
    if (!ctx || !m) return;
    const ui_color_scheme_t *sc = ui_get_theme(ctx);
    ui_form_factor_t ff = ui_form_factor(ctx);

    static const ui_nav_item_t k_nav_items[4] = {
        { GFX_ICON_APPS,     "Controls" },
        { GFX_ICON_FILES,    "List" },
        { GFX_ICON_EDITOR,   "Input" },
        { GFX_ICON_OVERVIEW, "Cards" }
    };

    ui_style_t page_st;
    memset(&page_st, 0, sizeof(page_st));
    page_st.dir = UI_DIR_COLUMN;
    page_st.w = UI_SIZE_GROW(1);
    page_st.h = UI_SIZE_GROW(1);
    page_st.bg_argb = sc->surface;

    UI_BOX(ctx, "gallery_root", page_st) {
        bool nav_clicked = false;
        UI_TOP_APP_BAR(ctx, "top_bar", "OS01 UI Gallery", GFX_ICON_APPS, &nav_clicked) {
            if (ui_icon_button(ctx, "btn_theme_toggle",
                               ui_is_dark_theme(ctx) ? GFX_ICON_SUN : GFX_ICON_MOON,
                               UI_ICON_BTN_TONAL, false, true)) {
                m->dark = !m->dark;
                ui_set_theme(ctx, m->seed, m->dark);
            }
        }
        if (nav_clicked) {
            m->active_tab = (m->active_tab + 1) % 4;
        }

        ui_style_t body_st;
        memset(&body_st, 0, sizeof(body_st));
        body_st.dir = (ff == UI_FORM_MOBILE) ? UI_DIR_COLUMN : UI_DIR_ROW;
        body_st.w = UI_SIZE_GROW(1);
        body_st.h = UI_SIZE_GROW(1);

        UI_BOX(ctx, "body_split", body_st) {
            if (ff != UI_FORM_MOBILE) {
                (void)ui_nav_rail(ctx, "nav_rail", k_nav_items, 4u, &m->active_tab);
            }

            if (m->active_tab == 0) {
                build_tab_controls(ctx, m);
            } else if (m->active_tab == 1) {
                build_tab_vlist(ctx, m);
            } else if (m->active_tab == 2) {
                build_tab_input(ctx, m);
            } else {
                build_tab_cards(ctx, m);
            }

            if (ff == UI_FORM_MOBILE) {
                (void)ui_nav_bar(ctx, "nav_bar", k_nav_items, 4u, &m->active_tab);
            }
        }

        /* Overlays (attached to viewport root by libui) */
        UI_DIALOG(ctx, "demo_dialog", "Confirm Gallery Action", &m->dialog_open) {
            text_body(ctx, "This MD3 Dialog traps Tab focus inside the modal and dismisses on Escape or scrim click.");
            ui_style_t act_st;
            memset(&act_st, 0, sizeof(act_st));
            act_st.dir = UI_DIR_ROW;
            act_st.w = UI_SIZE_GROW(1);
            act_st.h = UI_SIZE_FIT();
            act_st.justify = UI_JUSTIFY_END;
            act_st.gap_dp = 8;
            UI_ROW(ctx, NULL, act_st) {
                if (ui_button(ctx, "dlg_cancel", "Cancel", GFX_ICON_COUNT, UI_BTN_TEXT, true)) {
                    m->dialog_open = false;
                }
                if (ui_button(ctx, "dlg_ok", "Confirm", GFX_ICON_COUNT, UI_BTN_FILLED, true)) {
                    m->action_count++;
                    m->dialog_open = false;
                }
            }
        }

        ui_interact_t anchor_in = (m->active_tab == 2)
            ? ui_query_interact(ctx, "btn_open_pop")
            : ui_query_interact(ctx, "btn_pop_mobile");
        ui_rect_t anchor_rect = anchor_in.rect;
        if (anchor_rect.w <= 0 || anchor_rect.h <= 0) {
            anchor_rect = (ui_rect_t){ 24, 160, 140, 40 };
        }

        UI_POPOVER(ctx, "demo_popover", anchor_rect, 220, &m->popover_open) {
            text_heading(ctx, "Quick Popover");
            if (ui_list_item(ctx, "pop_item_1", "Switch to Light", NULL, GFX_ICON_SUN, NULL, !m->dark, true)) {
                m->dark = false;
                ui_set_theme(ctx, m->seed, m->dark);
                m->popover_open = false;
            }
            if (ui_list_item(ctx, "pop_item_2", "Switch to Dark", NULL, GFX_ICON_MOON, NULL, m->dark, true)) {
                m->dark = true;
                ui_set_theme(ctx, m->seed, m->dark);
                m->popover_open = false;
            }
        }
    }
}
