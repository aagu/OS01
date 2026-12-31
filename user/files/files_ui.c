/*
 * user/files/files_ui.c — Minimal M3 / Nautilus-inspired libui.so view for /bin/files.
 *
 * Pure C11, zero floating-point, zero libgui/libinput dependency.
 * Layout follows MD3 Desktop Top App Bar + GNOME Files minimalism:
 *   - Single unified header bar: flat nav icon buttons + path pill + search +
 *     1 primary "New" button + 1 overflow menu popover ("More").
 *   - Zero secondary button walls or duplicate bottom action bars.
 *   - Overlays (UI_POPOVER / UI_DIALOG) are declared AFTER page content.
 */
#include "files_model.h"

#include <stdio.h>
#include <string.h>
#include <ui/ui.h>
#include <ui/widgets.h>

typedef struct files_ui_state {
    files_model_t        *model;
    ui_textfield_state_t  search_tf;
    ui_textfield_state_t  dlg_tf;
    files_dialog_kind_t   last_dlg_kind;
    uint64_t              now_ms;
    int32_t               last_click_row;
    uint64_t              last_click_ms;
    bool                  menu_open;
    ui_rect_t             menu_anchor;
} files_ui_state_t;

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

static const char *entry_kind_label(files_entry_kind_t k)
{
    switch (k) {
    case FILES_KIND_DIR:     return "Folder";
    case FILES_KIND_SYMLINK: return "Link";
    default:                 return "File";
    }
}

static void build_sidebar(ui_ctx_t *ctx, files_model_t *m, uint64_t now_ms, bool compact)
{
    const ui_color_scheme_t *c = ui_get_theme(ctx);
    ui_style_t sb_st;
    memset(&sb_st, 0, sizeof(sb_st));
    sb_st.dir = UI_DIR_COLUMN;
    sb_st.w = UI_SIZE_FIXED(compact ? 168 : 192);
    sb_st.h = UI_SIZE_GROW(1);
    sb_st.padding = UI_EDGES_ALL(UI_SPACE_2);
    sb_st.gap_dp = UI_SPACE_1;
    sb_st.bg_argb = c->surface_container_low;
    sb_st.border_argb = c->outline_variant;
    sb_st.border_w_dp = 1;

    UI_COLUMN(ctx, "files_sidebar", sb_st) {
        ui_text(ctx, "places_hdr", "Places", tst_text(UI_TEXT_LABEL, c->on_surface_variant));
        for (size_t i = 0; i < FILES_PLACES_COUNT; i++) {
            bool active = (strcmp(m->cwd, g_files_places[i].path) == 0);
            UI_ID_INDEX(ctx, (uint64_t)i) {
                if (ui_list_item(ctx, "place_item", g_files_places[i].label, NULL,
                                 GFX_ICON_FILES, NULL, active, true)) {
                    (void)files_model_open_dir(m, g_files_places[i].path, true);
                    m->places_drawer_open = false;
                }
            }
        }

        if (m->mount_count > 0u) {
            ui_text(ctx, "mounts_hdr", "Devices", tst_text(UI_TEXT_LABEL, c->on_surface_variant));
            for (size_t i = 0; i < m->mount_count; i++) {
                const files_mount_t *mt = &m->mounts[i];
                bool active = (strcmp(m->cwd, mt->mountpoint) == 0);
                UI_ID_INDEX(ctx, (uint64_t)(100u + i)) {
                    UI_ROW(ctx, "mount_row", st_row(UI_SPACE_1)) {
                        if (ui_button(ctx, "mount_open", mt->mountpoint, GFX_ICON_USB,
                                      active ? UI_BTN_TONAL : UI_BTN_TEXT, true)) {
                            (void)files_model_open_dir(m, mt->mountpoint, true);
                            m->places_drawer_open = false;
                        }
                        if (mt->external) {
                            if (ui_icon_button(ctx, "mount_eject", GFX_ICON_POWER,
                                               UI_ICON_BTN_STANDARD, false, true)) {
                                (void)files_model_unmount(m, i, now_ms);
                            }
                        }
                    }
                }
            }
        }
    }
}

static void build_preview_panel(ui_ctx_t *ctx, files_model_t *m)
{
    const ui_color_scheme_t *c = ui_get_theme(ctx);
    ui_style_t pv_st;
    memset(&pv_st, 0, sizeof(pv_st));
    pv_st.dir = UI_DIR_COLUMN;
    pv_st.w = UI_SIZE_FIXED(260);
    pv_st.h = UI_SIZE_GROW(1);
    pv_st.padding = UI_EDGES_ALL(UI_SPACE_3);
    pv_st.gap_dp = UI_SPACE_2;
    pv_st.bg_argb = c->surface_container_low;
    pv_st.border_argb = c->outline_variant;
    pv_st.border_w_dp = 1;

    UI_COLUMN(ctx, "files_preview", pv_st) {
        UI_ROW(ctx, "pv_hdr", st_row(UI_SPACE_2)) {
            ui_text(ctx, "pv_title", m->preview_entry.name[0] ? m->preview_entry.name : "Preview",
                    tst_text(UI_TEXT_TITLE, c->on_surface));
            ui_spacer(ctx, 1);
            if (ui_icon_button(ctx, "pv_close", GFX_ICON_CLOSE,
                               UI_ICON_BTN_STANDARD, false, true)) {
                m->preview_open = false;
            }
        }

        char sz_buf[32];
        files_fmt_size(m->preview_entry.size, sz_buf, sizeof(sz_buf));
        char meta[96];
        snprintf(meta, sizeof(meta), "%s  |  %s",
                 entry_kind_label(m->preview_entry.kind), sz_buf);
        ui_text(ctx, "pv_meta", meta, tst_text(UI_TEXT_LABEL, c->on_surface_variant));

        if (!m->preview.is_binary && m->preview.text[0] != '\0') {
            ui_style_t text_scroll = st_col(2);
            text_scroll.h = UI_SIZE_GROW(1);
            UI_SCROLL_VIEW(ctx, "pv_text_scroll", text_scroll) {
                ui_text_style_t mono = tst_text(UI_TEXT_LABEL, c->on_surface);
                mono.monospace = true;
                mono.wrap = true;
                ui_text(ctx, "pv_text", m->preview.text, mono);
            }
        } else if (m->preview.is_binary) {
            ui_text(ctx, "pv_bin", "Binary file (read-only metadata)",
                    tst_text(UI_TEXT_BODY, c->on_surface_variant));
        } else {
            ui_text(ctx, "pv_empty", "No text preview available",
                    tst_text(UI_TEXT_BODY, c->on_surface_variant));
        }
    }
}

void files_ui_build(ui_ctx_t *ctx, files_ui_state_t *ui)
{
    if (!ctx || !ui || !ui->model) return;
    files_model_t *m = ui->model;
    const ui_color_scheme_t *c = ui_get_theme(ctx);
    ui_form_factor_t ff = ui_form_factor(ctx);
    bool desktop = (ff == UI_FORM_DESKTOP);
    bool mobile = (ff == UI_FORM_MOBILE);

    if (!ui->search_tf.buf) {
        ui->search_tf.buf = m->search_query;
        ui->search_tf.cap = sizeof(m->search_query);
        ui->search_tf.len = strlen(m->search_query);
        ui->search_tf.cursor = ui->search_tf.len;
        ui->search_tf.sel_anchor = ui->search_tf.len;
    }
    if (m->dialog_kind != ui->last_dlg_kind) {
        ui->last_dlg_kind = m->dialog_kind;
        ui->dlg_tf.buf = m->dialog_input;
        ui->dlg_tf.cap = sizeof(m->dialog_input);
        ui->dlg_tf.len = strlen(m->dialog_input);
        ui->dlg_tf.cursor = ui->dlg_tf.len;
        ui->dlg_tf.sel_anchor = ui->dlg_tf.len;
        ui->dlg_tf.scroll_x_px = 0;
    }

    ui_style_t root_st;
    memset(&root_st, 0, sizeof(root_st));
    root_st.dir = UI_DIR_COLUMN;
    root_st.w = UI_SIZE_GROW(1);
    root_st.h = UI_SIZE_GROW(1);
    root_st.bg_argb = c->surface;

    const files_entry_t *sel_e = files_model_selected_entry(m);
    bool has_sel = (sel_e != NULL);

    UI_COLUMN(ctx, "files_root", root_st) {
        /* ── Single Minimal Header Bar (Nautilus / MD3 Dense Top Bar) ── */
        ui_style_t bar_st = st_row(UI_SPACE_2);
        bar_st.padding = UI_EDGES_XY(UI_SPACE_3, UI_SPACE_2);
        bar_st.bg_argb = c->surface_container;
        bar_st.border_argb = c->outline_variant;
        bar_st.border_w_dp = 1;

        UI_ROW(ctx, "files_header", bar_st) {
            if (!desktop) {
                if (ui_icon_button(ctx, "btn_places", GFX_ICON_MENU,
                                   UI_ICON_BTN_STANDARD, m->places_drawer_open, true)) {
                    m->places_drawer_open = !m->places_drawer_open;
                }
            }
            if (ui_icon_button(ctx, "btn_back", GFX_ICON_ARROW_BACK,
                               UI_ICON_BTN_STANDARD, false, m->hist_pos > 0u)) {
                (void)files_model_go_back(m);
            }
            if (ui_icon_button(ctx, "btn_up", GFX_ICON_ARROW_UP,
                               UI_ICON_BTN_STANDARD, false, strcmp(m->cwd, "/") != 0)) {
                (void)files_model_go_up(m);
            }

            /* Path breadcrumb pill */
            ui_style_t pill_st;
            memset(&pill_st, 0, sizeof(pill_st));
            pill_st.dir = UI_DIR_ROW;
            pill_st.w = UI_SIZE_GROW(1);
            pill_st.h = UI_SIZE_FIXED(34);
            pill_st.padding = UI_EDGES_XY(UI_SPACE_3, 0);
            pill_st.align = UI_ALIGN_CENTER;
            pill_st.bg_argb = c->surface_container_highest;
            pill_st.radius_dp = 17;
            UI_ROW(ctx, "files_path_pill", pill_st) {
                ui_text(ctx, "files_cwd", m->cwd, tst_text(UI_TEXT_BODY, c->on_surface));
            }

            /* Compact search input */
            if (!mobile) {
                ui_style_t sbox_st;
                memset(&sbox_st, 0, sizeof(sbox_st));
                sbox_st.w = UI_SIZE_FIXED(160);
                sbox_st.h = UI_SIZE_FIT();
                UI_ROW(ctx, "files_search_wrap", sbox_st) {
                    ui_textfield_opts_t sopts;
                    memset(&sopts, 0, sizeof(sopts));
                    sopts.placeholder = "Search...";
                    sopts.variant = UI_TEXTFIELD_FILLED;
                    sopts.enabled = true;
                    uint32_t tf_ev = ui_textfield(ctx, "files_search", &ui->search_tf, &sopts);
                    if ((tf_ev & UI_TEXTFIELD_CHANGED) != 0u) {
                        files_model_rebuild_view(m);
                    }
                }
            }

            /* Single primary action button per MD3 guidance */
            if (ui_button(ctx, "btn_mkdir", "New", GFX_ICON_EDITOR, UI_BTN_FILLED, true)) {
                files_model_open_dialog(m, FILES_DIALOG_MKDIR);
            }

            /* Overflow menu button (opens clean popover with secondary actions) */
            if (ui_icon_button(ctx, "btn_more", GFX_ICON_MORE_VERT,
                               UI_ICON_BTN_STANDARD, ui->menu_open, true)) {
                ui->menu_open = !ui->menu_open;
            }
            ui_interact_t more_it = ui_query_interact(ctx, "btn_more");
            if (more_it.rect.w > 0 && more_it.rect.h > 0) {
                ui->menu_anchor = more_it.rect;
            }
        }

        /* ── Main Content Split (Sidebar + Virtual List + Optional Preview) ── */
        ui_style_t body_st;
        memset(&body_st, 0, sizeof(body_st));
        body_st.dir = UI_DIR_ROW;
        body_st.w = UI_SIZE_GROW(1);
        body_st.h = UI_SIZE_GROW(1);

        UI_ROW(ctx, "files_body", body_st) {
            if (desktop || m->places_drawer_open) {
                build_sidebar(ctx, m, ui->now_ms, !desktop);
            }

            ui_style_t list_st;
            memset(&list_st, 0, sizeof(list_st));
            list_st.dir = UI_DIR_COLUMN;
            list_st.w = UI_SIZE_GROW(1);
            list_st.h = UI_SIZE_GROW(1);
            list_st.padding = UI_EDGES_XY(UI_SPACE_2, UI_SPACE_1);

            if (m->visible_count == 0u) {
                UI_COLUMN(ctx, "files_empty_box", list_st) {
                    ui_text(ctx, "files_empty", "(empty directory)",
                            tst_text(UI_TEXT_BODY, c->on_surface_variant));
                }
            } else {
                UI_VIRTUAL_LIST(ctx, "files_vlist", (uint32_t)m->visible_count, 44, list_st, idx) {
                    const files_entry_t *e = &m->entries[m->visible_idx[idx]];
                    bool sel = ((int32_t)idx == m->selected);
                    char sz[32];
                    if (e->kind == FILES_KIND_DIR) {
                        snprintf(sz, sizeof(sz), "Folder");
                    } else {
                        files_fmt_size(e->size, sz, sizeof(sz));
                    }
                    if (ui_list_item(ctx, "file_row", e->name, entry_kind_label(e->kind),
                                     e->kind == FILES_KIND_DIR ? GFX_ICON_FILES : GFX_ICON_EDITOR,
                                     sz, sel, true)) {
                        int32_t row = (int32_t)idx;
                        bool dbl = (row == ui->last_click_row &&
                                    ui->now_ms - ui->last_click_ms <= 450ull);
                        ui->last_click_row = row;
                        ui->last_click_ms = ui->now_ms;
                        files_model_select(m, row);
                        if (dbl) {
                            files_model_activate_selected(m, ui->now_ms);
                        }
                    }
                }
            }

            if (m->preview_open && !mobile) {
                build_preview_panel(ctx, m);
            }
        }
    }

    /* ── Snackbar Banner ── */
    if (m->snackbar_visible && m->snackbar_msg[0] != '\0') {
        ui_style_t sb_st;
        memset(&sb_st, 0, sizeof(sb_st));
        sb_st.dir = UI_DIR_ROW;
        sb_st.w = UI_SIZE_FIT();
        sb_st.h = UI_SIZE_FIT();
        sb_st.padding = UI_EDGES_XY(UI_SPACE_4, UI_SPACE_2);
        sb_st.bg_argb = c->on_surface;
        sb_st.radius_dp = UI_RADIUS_WINDOW;
        sb_st.elevation = 2u;
        UI_ROW(ctx, "files_snackbar", sb_st) {
            ui_text(ctx, "files_snackbar_txt", m->snackbar_msg,
                    tst_text(UI_TEXT_BODY, c->surface));
        }
    }

    /* ── Overflow Menu Popover (MUST be declared AFTER page content) ── */
    if (ui->menu_open) {
        UI_POPOVER(ctx, "files_more_menu", ui->menu_anchor, 210, &ui->menu_open) {
            if (ui_list_item(ctx, "mnu_refresh", "Refresh", NULL,
                             GFX_ICON_RESTORE, NULL, false, true)) {
                (void)files_model_refresh(m);
                files_model_refresh_mounts(m);
                ui->menu_open = false;
            }
            if (ui_list_item(ctx, "mnu_terminal", "Open Terminal", NULL,
                             GFX_ICON_TERMINAL, NULL, false, true)) {
                files_model_request_open_terminal(m);
                ui->menu_open = false;
            }
            bool hidden = m->show_hidden;
            bool prev_hidden = hidden;
            if (ui_switch(ctx, "mnu_hidden", "Show Hidden", &hidden, true) &&
                hidden != prev_hidden) {
                m->show_hidden = hidden;
                files_model_rebuild_view(m);
            }
            if (has_sel) {
                if (ui_list_item(ctx, "mnu_open", "Open", NULL,
                                 GFX_ICON_FILES, NULL, false, true)) {
                    files_model_activate_selected(m, ui->now_ms);
                    ui->menu_open = false;
                }
                if (ui_list_item(ctx, "mnu_copy", "Copy", NULL,
                                 GFX_ICON_FILES, NULL, false, true)) {
                    files_model_stage_clipboard(m, FILES_CLIP_COPY, ui->now_ms);
                    ui->menu_open = false;
                }
                if (ui_list_item(ctx, "mnu_cut", "Cut", NULL,
                                 GFX_ICON_SPLIT, NULL, false, true)) {
                    files_model_stage_clipboard(m, FILES_CLIP_CUT, ui->now_ms);
                    ui->menu_open = false;
                }
                if (ui_list_item(ctx, "mnu_rename", "Rename", NULL,
                                 GFX_ICON_EDITOR, NULL, false, true)) {
                    files_model_open_dialog(m, FILES_DIALOG_RENAME);
                    ui->menu_open = false;
                }
                if (ui_list_item(ctx, "mnu_delete", "Delete", NULL,
                                 GFX_ICON_CLOSE, NULL, false, true)) {
                    files_model_open_dialog(m, FILES_DIALOG_DELETE);
                    ui->menu_open = false;
                }
                if (ui_list_item(ctx, "mnu_path", "Copy Path", NULL,
                                 GFX_ICON_OVERVIEW, NULL, false, true)) {
                    files_model_request_copy_path(m, ui->now_ms);
                    ui->menu_open = false;
                }
            }
            if (m->clip_mode != FILES_CLIP_NONE) {
                if (ui_list_item(ctx, "mnu_paste", "Paste", NULL,
                                 GFX_ICON_PACKAGES, NULL, false, true)) {
                    (void)files_model_paste(m, ui->now_ms);
                    ui->menu_open = false;
                }
            }
        }
    }

    /* ── Modal Dialog (MUST be declared AFTER page content) ── */
    bool dlg_open = (m->dialog_kind != FILES_DIALOG_NONE);
    if (dlg_open) {
        const char *title = "Confirm";
        if (m->dialog_kind == FILES_DIALOG_MKDIR) title = "New Folder";
        else if (m->dialog_kind == FILES_DIALOG_RENAME) title = "Rename";
        else if (m->dialog_kind == FILES_DIALOG_DELETE) title = "Delete";

        UI_DIALOG(ctx, "files_dlg", title, &dlg_open) {
            if (m->dialog_kind == FILES_DIALOG_DELETE) {
                char msg[FILES_NAME_MAX + 48u];
                snprintf(msg, sizeof(msg), "Delete '%s'?", m->dialog_target);
                ui_text(ctx, "files_dlg_msg", msg,
                        tst_text(UI_TEXT_BODY, c->on_surface_variant));
            } else {
                ui_textfield_opts_t dopts;
                memset(&dopts, 0, sizeof(dopts));
                dopts.placeholder = "Enter name...";
                dopts.variant = UI_TEXTFIELD_OUTLINED;
                dopts.enabled = true;
                uint32_t dev = ui_textfield(ctx, "files_dlg_input", &ui->dlg_tf, &dopts);
                if ((dev & UI_TEXTFIELD_SUBMITTED) != 0u) {
                    (void)files_model_confirm_dialog(m, ui->now_ms);
                }
            }
            UI_ROW(ctx, "files_dlg_btns", st_row(UI_SPACE_2)) {
                ui_spacer(ctx, 1);
                if (ui_button(ctx, "files_dlg_cancel", "Cancel", GFX_ICON_CLOSE, UI_BTN_TEXT, true)) {
                    files_model_close_dialog(m);
                }
                if (ui_button(ctx, "files_dlg_ok", "OK", GFX_ICON_FILES, UI_BTN_FILLED, true)) {
                    (void)files_model_confirm_dialog(m, ui->now_ms);
                }
            }
        }
        if (!dlg_open && m->dialog_kind != FILES_DIALOG_NONE) {
            files_model_close_dialog(m);
        }
    }
}
