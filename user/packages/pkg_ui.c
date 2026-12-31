/*
 * user/packages/pkg_ui.c — Declarative libui.so view for /bin/packages (GUI-7D).
 *
 * Pure C11, zero floating-point, zero libgui/libinput dependency.
 * All overlays (UI_DIALOG) are declared AFTER page content.
 */
#include "pkg_model.h"

#include <stdio.h>
#include <string.h>
#include <ui/canvas.h>
#include <ui/ui.h>
#include <ui/widgets.h>

typedef struct pkg_ui_state {
    pkg_model_t          *model;
    ui_textfield_state_t  search_tf;
    uint64_t              now_ms;
    bool                  want_quit;
} pkg_ui_state_t;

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

typedef struct progress_draw_ctx {
    bool     running;
    uint32_t anim_tick;
    uint32_t track_argb;
    uint32_t bar_argb;
} progress_draw_ctx_t;

static progress_draw_ctx_t g_progress_ctx;

static void draw_progress_canvas(gfx_surface_t *surface,
                                 ui_rect_t bounds,
                                 const ui_interact_t *interact,
                                 void *user_data)
{
    (void)interact;
    const progress_draw_ctx_t *pc = (const progress_draw_ctx_t *)user_data;
    if (!surface || !pc || bounds.w <= 0 || bounds.h <= 0) return;

    gfx_m3_fill_rect(surface, bounds.x, bounds.y, bounds.w, bounds.h, pc->track_argb);
    if (!pc->running) return;

    int32_t seg_w = bounds.w / 3;
    if (seg_w < 24) seg_w = 24;
    int32_t travel = bounds.w + seg_w;
    int32_t pos = (int32_t)((pc->anim_tick * 24u) % (uint32_t)travel) - seg_w;
    int32_t x0 = pos < 0 ? 0 : pos;
    int32_t x1 = (pos + seg_w) > bounds.w ? bounds.w : (pos + seg_w);
    if (x1 > x0) {
        gfx_m3_fill_rect(surface, bounds.x + x0, bounds.y, x1 - x0, bounds.h, pc->bar_argb);
    }
}

static void build_detail_pane(ui_ctx_t *ctx, pkg_model_t *m, bool mobile)
{
    const ui_color_scheme_t *c = ui_get_theme(ctx);
    ui_style_t detail_st;
    memset(&detail_st, 0, sizeof(detail_st));
    detail_st.dir = UI_DIR_COLUMN;
    detail_st.w = mobile ? UI_SIZE_GROW(1) : UI_SIZE_FIXED(300);
    detail_st.h = UI_SIZE_GROW(1);
    detail_st.padding = UI_EDGES_ALL(UI_SPACE_3);
    detail_st.gap_dp = UI_SPACE_2;
    detail_st.bg_argb = c->surface_container_low;
    detail_st.border_argb = c->outline_variant;
    detail_st.border_w_dp = 1;

    UI_COLUMN(ctx, "detail_pane", detail_st) {
        if (mobile) {
            if (ui_button(ctx, "btn_mobile_back", "< Back", GFX_ICON_COUNT, UI_BTN_TEXT, true)) {
                m->mobile_show_detail = false;
            }
        }

        const pkg_item_t *it = pkg_model_selected_item(m);
        if (!it) {
            ui_text(ctx, "detail_empty", "Select a package",
                    tst_text(UI_TEXT_BODY, c->on_surface_variant));
            continue;
        }

        ui_text(ctx, "detail_name", it->name, tst_text(UI_TEXT_TITLE, c->on_surface));
        char meta[128];
        if (it->status == PKG_STATUS_UPGRADABLE && it->avail_version[0]) {
            snprintf(meta, sizeof(meta), "v%s -> v%s | %s",
                     it->version, it->avail_version, it->type);
        } else {
            snprintf(meta, sizeof(meta), "v%s | %s", it->version, it->type);
        }
        ui_text(ctx, "detail_meta", meta, tst_text(UI_TEXT_LABEL, c->on_surface_variant));

        bool busy = m->job_running;
        UI_ROW(ctx, "detail_actions", st_row(UI_SPACE_2)) {
            if (it->status == PKG_STATUS_AVAILABLE) {
                if (ui_button(ctx, "btn_install", "Install", GFX_ICON_COUNT,
                              UI_BTN_FILLED, !busy)) {
                    pkg_model_request_job(m, PKG_JOB_INSTALL, it->name);
                }
            } else if (it->status == PKG_STATUS_UPGRADABLE) {
                if (ui_button(ctx, "btn_upgrade", "Upgrade", GFX_ICON_COUNT,
                              UI_BTN_FILLED, !busy)) {
                    pkg_model_request_job(m, PKG_JOB_UPGRADE, it->name);
                }
                if (ui_button(ctx, "btn_remove_sec", "Remove", GFX_ICON_COUNT,
                              UI_BTN_OUTLINED, !busy)) {
                    pkg_model_open_dialog(m, PKG_DIALOG_CONFIRM_REMOVE, it->name);
                }
            } else {
                if (ui_button(ctx, "btn_remove", "Remove", GFX_ICON_COUNT,
                              UI_BTN_OUTLINED, !busy)) {
                    pkg_model_open_dialog(m, PKG_DIALOG_CONFIRM_REMOVE, it->name);
                }
            }
        }

        if (it->status == PKG_STATUS_AVAILABLE) {
            ui_text(ctx, "detail_not_inst",
                    "Not installed (install to inspect files)",
                    tst_text(UI_TEXT_BODY, c->on_surface_variant));
            continue;
        }

        char fhdr[64];
        if (m->detail_loading) {
            snprintf(fhdr, sizeof(fhdr), "Files: loading...");
        } else {
            snprintf(fhdr, sizeof(fhdr), "Files (%zu):", m->detail_files.count);
        }
        ui_text(ctx, "detail_fhdr", fhdr, tst_text(UI_TEXT_BODY, c->on_surface));

        ui_style_t fscroll = st_col(2);
        fscroll.h = UI_SIZE_GROW(1);
        UI_SCROLL_VIEW(ctx, "detail_files", fscroll) {
            for (size_t i = 0; i < m->detail_files.count; i++) {
                const pkg_file_entry_t *fe = &m->detail_files.entries[i];
                char fline[160];
                if (fe->kind == PKG_FILE_SYMLINK) {
                    snprintf(fline, sizeof(fline), "@ %s -> %s", fe->path, fe->mode_or_target);
                } else {
                    char sz[24];
                    pkg_format_size(fe->size, sz, sizeof(sz));
                    snprintf(fline, sizeof(fline), "  %s (%s)", fe->path, sz);
                }
                UI_ID_INDEX(ctx, (uint64_t)i) {
                    ui_text(ctx, "file_line", fline,
                            tst_text(UI_TEXT_LABEL, c->on_surface_variant));
                }
            }
        }
    }
}

void pkg_ui_build(ui_ctx_t *ctx, pkg_ui_state_t *ui)
{
    if (!ctx || !ui || !ui->model) return;
    pkg_model_t *m = ui->model;
    const ui_color_scheme_t *c = ui_get_theme(ctx);
    bool mobile = (ui_form_factor(ctx) == UI_FORM_MOBILE);
    bool busy = m->job_running;

    /* Sync search_tf metadata if initialized */
    if (!ui->search_tf.buf) {
        ui->search_tf.buf = m->search_text;
        ui->search_tf.cap = sizeof(m->search_text);
        ui->search_tf.len = strlen(m->search_text);
        ui->search_tf.cursor = ui->search_tf.len;
        ui->search_tf.sel_anchor = ui->search_tf.len;
    }

    ui_style_t root_st;
    memset(&root_st, 0, sizeof(root_st));
    root_st.dir = UI_DIR_COLUMN;
    root_st.w = UI_SIZE_GROW(1);
    root_st.h = UI_SIZE_GROW(1);
    root_st.bg_argb = c->surface;

    UI_COLUMN(ctx, "pkg_root", root_st) {
        /* ── Top Action Toolbar ── */
        ui_style_t bar_st = st_row(UI_SPACE_2);
        bar_st.padding = UI_EDGES_XY(UI_SPACE_3, UI_SPACE_2);
        bar_st.bg_argb = c->surface_container;
        bar_st.border_argb = c->outline_variant;
        bar_st.border_w_dp = 1;
        bar_st.wrap = true;
        UI_ROW(ctx, "pkg_toolbar", bar_st) {
            if (ui_button(ctx, "btn_update", "Update", GFX_ICON_COUNT, UI_BTN_FILLED, !busy)) {
                pkg_model_request_job(m, PKG_JOB_UPDATE, "");
            }
            char upg_lbl[32];
            if (m->list.upgradable_count > 0u) {
                snprintf(upg_lbl, sizeof(upg_lbl), "Upgr (%zu)", m->list.upgradable_count);
            } else {
                snprintf(upg_lbl, sizeof(upg_lbl), "Upgrade All");
            }
            if (ui_button(ctx, "btn_upgrade_all", upg_lbl, GFX_ICON_COUNT, UI_BTN_TONAL, !busy)) {
                if (m->list.upgradable_count > 0u) {
                    pkg_model_open_dialog(m, PKG_DIALOG_CONFIRM_UPGRADE_ALL, "");
                } else {
                    pkg_model_show_snackbar(m, "All packages are up to date", false, ui->now_ms);
                }
            }
            if (ui_button(ctx, "btn_verify", "Verify", GFX_ICON_COUNT, UI_BTN_OUTLINED, !busy)) {
                pkg_model_request_job(m, PKG_JOB_VERIFY, "");
            }
            if (ui_button(ctx, "btn_rollback", "Rollback", GFX_ICON_COUNT, UI_BTN_OUTLINED, !busy)) {
                pkg_model_open_dialog(m, PKG_DIALOG_CONFIRM_ROLLBACK, "");
            }
        }

        /* ── Filters & Search Row ── */
        ui_style_t filter_st = st_row(UI_SPACE_2);
        filter_st.padding = UI_EDGES_XY(UI_SPACE_3, UI_SPACE_2);
        filter_st.wrap = true;
        UI_ROW(ctx, "pkg_filters", filter_st) {
            static const char *const k_labels[PKG_FILTER_COUNT] = {
                "All", "Installed", "Upgradable", "Available"
            };
            for (int i = 0; i < PKG_FILTER_COUNT; i++) {
                bool sel = ((int)m->filter == i);
                bool prev = sel;
                UI_ID_INDEX(ctx, (uint64_t)i) {
                    if (ui_chip(ctx, "flt_chip", k_labels[i], GFX_ICON_COUNT,
                                UI_CHIP_FILTER, &sel, true) && sel != prev) {
                        pkg_model_set_filter(m, (pkg_filter_t)i);
                    }
                }
            }
            ui_textfield_opts_t opts;
            memset(&opts, 0, sizeof(opts));
            opts.placeholder = "Search packages...";
            opts.variant = UI_TEXTFIELD_OUTLINED;
            opts.enabled = true;
            uint32_t tf_ev = ui_textfield(ctx, "pkg_search", &ui->search_tf, &opts);
            if ((tf_ev & UI_TEXTFIELD_CHANGED) != 0u) {
                pkg_model_rebuild_filter(m);
            }
        }

        /* ── Indeterminate Progress Bar (custom canvas, diff-safe) ── */
        ui_style_t prog_st;
        memset(&prog_st, 0, sizeof(prog_st));
        prog_st.w = UI_SIZE_GROW(1);
        prog_st.h = UI_SIZE_FIXED(4);
        g_progress_ctx.running = m->job_running;
        g_progress_ctx.anim_tick = m->anim_tick;
        g_progress_ctx.track_argb = c->surface_container_high;
        g_progress_ctx.bar_argb = c->primary;
        uint64_t prog_ver = m->job_running ? ((uint64_t)m->anim_tick + 2ull) : 1ull;
        UI_CUSTOM_CANVAS(ctx, "pkg_progress", prog_st,
                         draw_progress_canvas, &g_progress_ctx, prog_ver);

        /* ── Main Content Split (List + Detail) ── */
        ui_style_t body_st;
        memset(&body_st, 0, sizeof(body_st));
        body_st.dir = UI_DIR_ROW;
        body_st.w = UI_SIZE_GROW(1);
        body_st.h = UI_SIZE_GROW(1);

        UI_ROW(ctx, "pkg_body", body_st) {
            if (!mobile || !m->mobile_show_detail) {
                ui_style_t list_st;
                memset(&list_st, 0, sizeof(list_st));
                list_st.dir = UI_DIR_COLUMN;
                list_st.w = UI_SIZE_GROW(1);
                list_st.h = UI_SIZE_GROW(1);
                list_st.padding = UI_EDGES_XY(UI_SPACE_2, UI_SPACE_1);

                if (m->filtered_count == 0u) {
                    UI_COLUMN(ctx, "pkg_list_empty_box", list_st) {
                        ui_text(ctx, "pkg_list_empty",
                                m->job_running ? "Loading packages..." : "No matching packages",
                                tst_text(UI_TEXT_BODY, c->on_surface_variant));
                    }
                } else {
                    UI_VIRTUAL_LIST(ctx, "pkg_vlist", (uint32_t)m->filtered_count, 44, list_st, idx) {
                        const pkg_item_t *it = &m->list.items[m->filtered[idx]];
                        bool sel = ((int32_t)idx == m->selected_idx);
                        const char *badge = "Available";
                        if (it->status == PKG_STATUS_INSTALLED) badge = "Installed";
                        else if (it->status == PKG_STATUS_UPGRADABLE) badge = "Upgradable";

                        char sub[96];
                        if (it->status == PKG_STATUS_UPGRADABLE && it->avail_version[0]) {
                            snprintf(sub, sizeof(sub), "%s -> %s", it->version, it->avail_version);
                        } else {
                            snprintf(sub, sizeof(sub), "%s (%s)", it->version, it->type);
                        }
                        if (ui_list_item(ctx, "pkg_row", it->name, sub,
                                         GFX_ICON_COUNT, badge, sel, true)) {
                            pkg_model_select_row(m, (int32_t)idx);
                            if (mobile) m->mobile_show_detail = true;
                        }
                    }
                }
            }

            if (!mobile || m->mobile_show_detail) {
                build_detail_pane(ctx, m, mobile);
            }
        }

        /* ── Bottom Log Drawer ── */
        ui_style_t log_bar_st = st_row(UI_SPACE_2);
        log_bar_st.padding = UI_EDGES_XY(UI_SPACE_3, UI_SPACE_1);
        log_bar_st.bg_argb = c->surface_container_high;
        log_bar_st.border_argb = c->outline_variant;
        log_bar_st.border_w_dp = 1;
        UI_ROW(ctx, "log_bar", log_bar_st) {
            ui_text(ctx, "log_status", m->last_status_line,
                    tst_text(UI_TEXT_LABEL, c->on_surface));
            ui_spacer(ctx, 1);
            if (ui_button(ctx, "btn_log_toggle",
                          m->log_expanded ? "Hide Log" : "Log",
                          GFX_ICON_COUNT, UI_BTN_TEXT, true)) {
                m->log_expanded = !m->log_expanded;
            }
        }

        if (m->log_expanded) {
            ui_style_t log_body_st = st_col(2);
            log_body_st.h = UI_SIZE_FIXED(120);
            log_body_st.padding = UI_EDGES_ALL(UI_SPACE_2);
            log_body_st.bg_argb = c->surface_container_low;
            UI_SCROLL_VIEW(ctx, "log_scroll", log_body_st) {
                uint32_t total = pkg_log_ring_count(&m->log);
                char lbuf[512];
                for (uint32_t i = 0; i < total; i++) {
                    bool is_err = false;
                    if (pkg_log_ring_get(&m->log, i, lbuf, sizeof(lbuf), &is_err)) {
                        UI_ID_INDEX(ctx, (uint64_t)i) {
                            ui_text(ctx, "log_line", lbuf,
                                    tst_text(UI_TEXT_LABEL,
                                             is_err ? c->error : c->on_surface_variant));
                        }
                    }
                }
            }
        }
    }

    /* ── Snackbar Banner ── */
    if (m->snackbar_text[0] != '\0') {
        ui_style_t sb_st;
        memset(&sb_st, 0, sizeof(sb_st));
        sb_st.dir = UI_DIR_ROW;
        sb_st.w = UI_SIZE_FIT();
        sb_st.h = UI_SIZE_FIT();
        sb_st.padding = UI_EDGES_XY(UI_SPACE_4, UI_SPACE_2);
        sb_st.bg_argb = m->snackbar_is_error ? c->error : c->on_surface;
        sb_st.radius_dp = UI_RADIUS_WINDOW;
        sb_st.elevation = 2u;
        UI_ROW(ctx, "pkg_snackbar", sb_st) {
            ui_text(ctx, "pkg_snackbar_txt", m->snackbar_text,
                    tst_text(UI_TEXT_BODY, m->snackbar_is_error ? c->on_error : c->surface));
        }
    }

    /* ── Confirmation Dialog (MUST be declared AFTER page content) ── */
    bool dlg_open = (m->dialog != PKG_DIALOG_NONE);
    if (dlg_open) {
        const char *title = "Confirm Action";
        char body[160] = {0};
        if (m->dialog == PKG_DIALOG_CONFIRM_REMOVE) {
            title = "Remove Package";
            snprintf(body, sizeof(body), "Remove '%s' from the system?", m->dialog_target);
        } else if (m->dialog == PKG_DIALOG_CONFIRM_ROLLBACK) {
            title = "Rollback Transaction";
            snprintf(body, sizeof(body), "Rollback to the previous package snapshot?");
        } else if (m->dialog == PKG_DIALOG_CONFIRM_UPGRADE_ALL) {
            title = "Upgrade All Packages";
            snprintf(body, sizeof(body), "Upgrade all %zu upgradable package(s)?",
                     m->list.upgradable_count);
        }
        UI_DIALOG(ctx, "pkg_dlg", title, &dlg_open) {
            ui_text(ctx, "pkg_dlg_body", body,
                    tst_text(UI_TEXT_BODY, c->on_surface_variant));
            UI_ROW(ctx, "pkg_dlg_btns", st_row(UI_SPACE_2)) {
                ui_spacer(ctx, 1);
                if (ui_button(ctx, "pkg_dlg_cancel", "Cancel", GFX_ICON_COUNT, UI_BTN_TEXT, true)) {
                    pkg_model_dialog_cancel(m);
                }
                if (ui_button(ctx, "pkg_dlg_ok", "Confirm", GFX_ICON_COUNT, UI_BTN_FILLED, true)) {
                    pkg_model_dialog_confirm(m);
                }
            }
        }
        if (!dlg_open && m->dialog != PKG_DIALOG_NONE) {
            pkg_model_dialog_cancel(m);
        }
    }
}
