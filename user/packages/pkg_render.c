#include "pkg_render.h"

#include <stdio.h>
#include <string.h>

static void draw_clipped_text(gfx_surface_t *s, int32_t x, int32_t y, int32_t max_w,
                              const char *text, uint32_t color, uint32_t scale_pct) {
    if (!s || !text || !text[0] || max_w <= 4) return;
    int32_t char_w = pkg_dp(8, scale_pct);
    if (char_w < 6) char_w = 6;
    size_t max_chars = (size_t)(max_w / char_w);
    if (max_chars == 0u) return;

    char buf[160];
    size_t len = strlen(text);
    if (len <= max_chars && len < sizeof(buf)) {
        gfx_cjk_draw_text(s, text, x, y, scale_pct, color);
        return;
    }
    if (max_chars >= sizeof(buf)) max_chars = sizeof(buf) - 1u;
    if (max_chars > 3u) {
        size_t cut = max_chars - 3u;
        while (cut > 0u && (((unsigned char)text[cut]) & 0xC0u) == 0x80u) {
            cut--;
        }
        memcpy(buf, text, cut);
        buf[cut] = '.';
        buf[cut + 1u] = '.';
        buf[cut + 2u] = '.';
        buf[cut + 3u] = '\0';
    } else {
        size_t cut = max_chars;
        while (cut > 0u && (((unsigned char)text[cut]) & 0xC0u) == 0x80u) {
            cut--;
        }
        memcpy(buf, text, cut);
        buf[cut] = '\0';
    }
    gfx_cjk_draw_text(s, buf, x, y, scale_pct, color);
}

static void draw_button(gfx_surface_t *s, pkg_rect_t r, const char *label,
                        uint32_t bg, uint32_t fg, uint32_t border,
                        uint32_t scale_pct, bool disabled) {
    if (r.w <= 0 || r.h <= 0) return;
    int32_t rad = pkg_dp(8, scale_pct);
    if (rad > r.h / 2) rad = r.h / 2;
    gfx_m3_fill_rrect(s, r.x, r.y, r.w, r.h, rad, bg);
    if (border != 0u) {
        gfx_m3_stroke_rrect(s, r.x, r.y, r.w, r.h, rad, 1, border);
    }
    int32_t pad = pkg_dp(6, scale_pct);
    int32_t ty = r.y + (r.h - 16) / 2;
    if (ty < r.y) ty = r.y;
    (void)disabled;
    draw_clipped_text(s, r.x + pad, ty, r.w - pad * 2, label, fg, scale_pct);
}

static void draw_toolbar(gfx_surface_t *s, const gfx_color_scheme_t *c,
                         const pkg_model_t *m, const pkg_layout_t *l) {
    gfx_m3_fill_rect(s, l->toolbar_rect.x, l->toolbar_rect.y,
                     l->toolbar_rect.w, l->toolbar_rect.h, c->surface_container);
    gfx_m3_fill_rect(s, l->toolbar_rect.x, l->toolbar_rect.y + l->toolbar_rect.h - 1,
                     l->toolbar_rect.w, 1, c->outline_variant);

    bool busy = m->job_running;
    uint32_t pri_bg = busy ? c->surface_container_high : c->primary;
    uint32_t pri_fg = busy ? c->on_surface_variant : c->on_primary;
    uint32_t ton_bg = busy ? c->surface_container_high : c->secondary_container;
    uint32_t ton_fg = busy ? c->on_surface_variant : c->on_secondary_container;
    uint32_t out_bg = c->surface_container_low;
    uint32_t out_fg = busy ? c->on_surface_variant : c->on_surface;

    draw_button(s, l->btn_update, "Update", pri_bg, pri_fg, 0u, l->scale_pct, busy);

    char upg_lbl[32];
    if (m->list.upgradable_count > 0u) {
        snprintf(upg_lbl, sizeof(upg_lbl), "Upgr (%zu)", m->list.upgradable_count);
    } else {
        snprintf(upg_lbl, sizeof(upg_lbl), "Upgrade All");
    }
    draw_button(s, l->btn_upgrade_all, upg_lbl, ton_bg, ton_fg, 0u, l->scale_pct, busy);
    draw_button(s, l->btn_verify, "Verify", out_bg, out_fg, c->outline_variant, l->scale_pct, busy);
    draw_button(s, l->btn_rollback, "Rollback", out_bg, out_fg, c->outline_variant, l->scale_pct, busy);
}

static void draw_filters_and_search(gfx_surface_t *s, const gfx_color_scheme_t *c,
                                    const pkg_model_t *m, const pkg_layout_t *l) {
    int32_t top = l->toolbar_rect.y + l->toolbar_rect.h;
    int32_t h = l->progress_rect.y - top;
    if (h > 0) {
        gfx_m3_fill_rect(s, 0, top, (int32_t)l->phys_w, h, c->surface);
    }

    static const char *k_filter_labels[PKG_FILTER_COUNT] = {
        "All", "Installed", "Upgradable", "Available"
    };
    for (int i = 0; i < PKG_FILTER_COUNT; i++) {
        bool sel = ((int)m->filter == i);
        uint32_t bg = sel ? c->secondary_container : c->surface_container_low;
        uint32_t fg = sel ? c->on_secondary_container : c->on_surface_variant;
        uint32_t bd = sel ? c->primary : c->outline_variant;
        draw_button(s, l->filter_rects[i], k_filter_labels[i], bg, fg, bd, l->scale_pct, false);
    }

    /* Search bar */
    pkg_rect_t sr = l->search_rect;
    int32_t rad = sr.h / 2;
    gfx_m3_fill_rrect(s, sr.x, sr.y, sr.w, sr.h, rad, c->surface_container_high);
    if (m->search_focused) {
        gfx_m3_stroke_rrect(s, sr.x, sr.y, sr.w, sr.h, rad, 2, c->primary);
    } else {
        gfx_m3_stroke_rrect(s, sr.x, sr.y, sr.w, sr.h, rad, 1, c->outline_variant);
    }
    int32_t pad = pkg_dp(10, l->scale_pct);
    int32_t ty = sr.y + (sr.h - 16) / 2;
    if (m->search_text[0]) {
        char sbuf[PKG_SEARCH_MAX + 4u];
        snprintf(sbuf, sizeof(sbuf), "%s%s", m->search_text, m->search_focused ? "_" : "");
        draw_clipped_text(s, sr.x + pad, ty, sr.w - pad * 2, sbuf, c->on_surface, l->scale_pct);
    } else {
        const char *ph = m->search_focused ? "Type to filter packages_" : "Search packages...";
        draw_clipped_text(s, sr.x + pad, ty, sr.w - pad * 2, ph, c->on_surface_variant, l->scale_pct);
    }
}

static void draw_progress_bar(gfx_surface_t *s, const gfx_color_scheme_t *c,
                              const pkg_model_t *m, const pkg_layout_t *l) {
    pkg_rect_t pr = l->progress_rect;
    if (pr.w <= 0 || pr.h <= 0) return;
    gfx_m3_fill_rect(s, pr.x, pr.y, pr.w, pr.h, c->surface_container_high);
    if (!m->job_running) return;
    /* Pure-integer indeterminate sliding bar */
    int32_t seg_w = pr.w / 3;
    if (seg_w < 24) seg_w = 24;
    int32_t travel = pr.w + seg_w;
    int32_t pos = (int32_t)((m->anim_tick * 24u) % (uint32_t)travel) - seg_w;
    int32_t x0 = pos < 0 ? 0 : pos;
    int32_t x1 = (pos + seg_w) > pr.w ? pr.w : (pos + seg_w);
    if (x1 > x0) {
        gfx_m3_fill_rect(s, pr.x + x0, pr.y, x1 - x0, pr.h, c->primary);
    }
}

static void draw_package_list(gfx_surface_t *s, const gfx_color_scheme_t *c,
                              const pkg_model_t *m, const pkg_layout_t *l) {
    pkg_rect_t lr = l->list_rect;
    if (lr.w <= 0 || lr.h <= 0) return;
    gfx_m3_fill_rect(s, lr.x, lr.y, lr.w, lr.h, c->surface);

    int32_t pad = pkg_dp(10, l->scale_pct);
    if (m->filtered_count == 0u) {
        const char *empty = m->job_running ? "Loading packages..." : "No matching packages";
        draw_clipped_text(s, lr.x + pad, lr.y + pkg_dp(16, l->scale_pct),
                          lr.w - pad * 2, empty, c->on_surface_variant, l->scale_pct);
        return;
    }

    int32_t max_rows = l->visible_rows + 1;
    for (int32_t i = 0; i < max_rows; i++) {
        int32_t idx = m->list_scroll + i;
        if (idx < 0 || (size_t)idx >= m->filtered_count) break;
        int32_t ry = lr.y + i * l->row_h;
        if (ry >= lr.y + lr.h) break;
        int32_t rh = l->row_h;
        if (ry + rh > lr.y + lr.h) rh = (lr.y + lr.h) - ry;

        const pkg_item_t *it = &m->list.items[m->filtered[idx]];
        bool sel = (idx == m->selected_idx);
        uint32_t bg = sel ? c->secondary_container
                          : ((i & 1) ? c->surface_container_low : c->surface);
        gfx_m3_fill_rect(s, lr.x, ry, lr.w, rh, bg);
        gfx_m3_fill_rect(s, lr.x, ry + rh - 1, lr.w, 1, c->outline_variant);

        /* Status badge on right */
        const char *badge = "Available";
        uint32_t b_bg = c->surface_container_high;
        uint32_t b_fg = c->on_surface_variant;
        if (it->status == PKG_STATUS_INSTALLED) {
            badge = "Installed";
            b_bg = c->primary_container;
            b_fg = c->on_primary_container;
        } else if (it->status == PKG_STATUS_UPGRADABLE) {
            badge = "Upgradable";
            b_bg = c->primary_container;
            b_fg = c->on_primary_container;
        }
        int32_t bw = pkg_dp(86, l->scale_pct);
        int32_t bh = pkg_dp(22, l->scale_pct);
        pkg_rect_t br = { lr.x + lr.w - bw - pad, ry + (rh - bh) / 2, bw, bh };
        draw_button(s, br, badge, b_bg, b_fg, 0u, l->scale_pct, false);

        /* Package name + version/type */
        int32_t text_w = br.x - (lr.x + pad) - pkg_dp(6, l->scale_pct);
        int32_t ty = ry + (rh - 16) / 2;
        char line[160];
        if (it->status == PKG_STATUS_UPGRADABLE && it->avail_version[0]) {
            snprintf(line, sizeof(line), "%s  %s -> %s", it->name, it->version, it->avail_version);
        } else {
            snprintf(line, sizeof(line), "%s  %s (%s)", it->name, it->version, it->type);
        }
        draw_clipped_text(s, lr.x + pad, ty, text_w, line,
                          sel ? c->on_secondary_container : c->on_surface, l->scale_pct);
    }
}

static void draw_detail_pane(gfx_surface_t *s, const gfx_color_scheme_t *c,
                             const pkg_model_t *m, const pkg_layout_t *l) {
    if (!l->show_detail_pane || l->detail_rect.w <= 0 || l->detail_rect.h <= 0) return;
    pkg_rect_t dr = l->detail_rect;
    gfx_m3_fill_rect(s, dr.x, dr.y, dr.w, dr.h, c->surface_container_low);
    gfx_m3_fill_rect(s, dr.x, dr.y, 1, dr.h, c->outline_variant);

    int32_t pad = pkg_dp(10, l->scale_pct);
    int32_t y = dr.y + pad;

    if (l->form == PKG_FORM_MOBILE) {
        draw_button(s, l->mobile_back_btn, "< Back", c->surface_container_high,
                    c->on_surface, c->outline_variant, l->scale_pct, false);
        y = l->mobile_back_btn.y + l->mobile_back_btn.h + pad;
    }

    const pkg_item_t *it = pkg_model_selected_item(m);
    if (!it) {
        draw_clipped_text(s, dr.x + pad, y, dr.w - pad * 2,
                          "Select a package", c->on_surface_variant, l->scale_pct);
        return;
    }

    draw_clipped_text(s, dr.x + pad, y, dr.w - pad * 2, it->name, c->on_surface, l->scale_pct);
    y += pkg_dp(22, l->scale_pct);

    char meta[128];
    if (it->status == PKG_STATUS_UPGRADABLE && it->avail_version[0]) {
        snprintf(meta, sizeof(meta), "v%s -> v%s | %s", it->version, it->avail_version, it->type);
    } else {
        snprintf(meta, sizeof(meta), "v%s | %s", it->version, it->type);
    }
    draw_clipped_text(s, dr.x + pad, y, dr.w - pad * 2, meta, c->on_surface_variant, l->scale_pct);

    /* Action buttons */
    bool busy = m->job_running;
    if (it->status == PKG_STATUS_AVAILABLE) {
        draw_button(s, l->detail_btn_primary, "Install",
                    busy ? c->surface_container_high : c->primary,
                    busy ? c->on_surface_variant : c->on_primary,
                    0u, l->scale_pct, busy);
    } else if (it->status == PKG_STATUS_UPGRADABLE) {
        draw_button(s, l->detail_btn_primary, "Upgrade",
                    busy ? c->surface_container_high : c->primary,
                    busy ? c->on_surface_variant : c->on_primary,
                    0u, l->scale_pct, busy);
        draw_button(s, l->detail_btn_secondary, "Remove",
                    busy ? c->surface_container_high : c->error,
                    busy ? c->on_surface_variant : c->on_error,
                    0u, l->scale_pct, busy);
    } else {
        draw_button(s, l->detail_btn_primary, "Remove",
                    busy ? c->surface_container_high : c->error,
                    busy ? c->on_surface_variant : c->on_error,
                    0u, l->scale_pct, busy);
    }

    /* File list section */
    int32_t fy = l->detail_btn_primary.y + l->detail_btn_primary.h + pkg_dp(12, l->scale_pct);
    gfx_m3_fill_rect(s, dr.x + pad, fy - pkg_dp(4, l->scale_pct), dr.w - pad * 2, 1, c->outline_variant);

    if (it->status == PKG_STATUS_AVAILABLE) {
        draw_clipped_text(s, dr.x + pad, fy + pkg_dp(4, l->scale_pct), dr.w - pad * 2,
                          "Not installed (install to inspect files)",
                          c->on_surface_variant, l->scale_pct);
        return;
    }

    char fhdr[64];
    if (m->detail_loading) {
        snprintf(fhdr, sizeof(fhdr), "Files: loading...");
    } else {
        snprintf(fhdr, sizeof(fhdr), "Files (%zu):", m->detail_files.count);
    }
    draw_clipped_text(s, dr.x + pad, fy, dr.w - pad * 2, fhdr, c->on_surface, l->scale_pct);
    fy += pkg_dp(20, l->scale_pct);

    int32_t line_h = pkg_dp(18, l->scale_pct);
    for (size_t i = (size_t)(m->detail_scroll > 0 ? m->detail_scroll : 0);
         i < m->detail_files.count && fy + line_h <= dr.y + dr.h - pad;
         i++) {
        const pkg_file_entry_t *fe = &m->detail_files.entries[i];
        char fline[160];
        if (fe->kind == PKG_FILE_SYMLINK) {
            snprintf(fline, sizeof(fline), "@ %s -> %s", fe->path, fe->mode_or_target);
        } else {
            char sz[24];
            pkg_format_size(fe->size, sz, sizeof(sz));
            snprintf(fline, sizeof(fline), "  %s (%s)", fe->path, sz);
        }
        draw_clipped_text(s, dr.x + pad, fy, dr.w - pad * 2, fline,
                          c->on_surface_variant, l->scale_pct);
        fy += line_h;
    }
}

static void draw_log_drawer(gfx_surface_t *s, const gfx_color_scheme_t *c,
                            const pkg_model_t *m, const pkg_layout_t *l) {
    pkg_rect_t bar = l->log_bar_rect;
    gfx_m3_fill_rect(s, bar.x, bar.y, bar.w, bar.h, c->surface_container_high);
    gfx_m3_fill_rect(s, bar.x, bar.y, bar.w, 1, c->outline_variant);

    int32_t pad = pkg_dp(10, l->scale_pct);
    int32_t ty = bar.y + (bar.h - 16) / 2;
    int32_t max_w = l->log_toggle_btn.x - (bar.x + pad) - pkg_dp(6, l->scale_pct);
    draw_clipped_text(s, bar.x + pad, ty, max_w, m->last_status_line,
                      c->on_surface, l->scale_pct);

    draw_button(s, l->log_toggle_btn, m->log_expanded ? "Hide Log" : "Log",
                c->surface_container, c->on_surface, c->outline_variant, l->scale_pct, false);

    if (!l->log_expanded || l->log_body_rect.h <= 0) return;
    pkg_rect_t body = l->log_body_rect;
    gfx_m3_fill_rect(s, body.x, body.y, body.w, body.h, c->surface_container_low);
    gfx_m3_fill_rect(s, body.x, body.y, body.w, 1, c->outline_variant);

    int32_t line_h = pkg_dp(17, l->scale_pct);
    int32_t y = body.y + pkg_dp(4, l->scale_pct);
    uint32_t total = pkg_log_ring_count(&m->log);
    uint32_t start = (m->log_scroll > 0) ? (uint32_t)m->log_scroll : 0u;
    if (start > total) start = total;

    char lbuf[512];
    for (uint32_t i = start; i < total && y + line_h <= body.y + body.h; i++) {
        bool is_err = false;
        if (pkg_log_ring_get(&m->log, i, lbuf, sizeof(lbuf), &is_err)) {
            draw_clipped_text(s, body.x + pad, y, body.w - pad * 2, lbuf,
                              is_err ? c->error : c->on_surface_variant, l->scale_pct);
        }
        y += line_h;
    }
}

static void draw_dialog(gfx_surface_t *s, const gfx_color_scheme_t *c,
                        const pkg_model_t *m, const pkg_layout_t *l) {
    if (m->dialog == PKG_DIALOG_NONE) return;
    /* Scrim */
    gfx_m3_draw_state_layer(s, 0, 0, (int32_t)l->phys_w, (int32_t)l->phys_h,
                            0, 0xFF000000u, 110u);

    pkg_rect_t dr = l->dialog_rect;
    int32_t rad = pkg_dp(16, l->scale_pct);
    gfx_m3_fill_rrect(s, dr.x, dr.y, dr.w, dr.h, rad, c->surface_container_high);
    gfx_m3_stroke_rrect(s, dr.x, dr.y, dr.w, dr.h, rad, 1, c->outline_variant);

    int32_t pad = pkg_dp(16, l->scale_pct);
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

    draw_clipped_text(s, dr.x + pad, dr.y + pad, dr.w - pad * 2, title,
                      c->on_surface, l->scale_pct);
    draw_clipped_text(s, dr.x + pad, dr.y + pad + pkg_dp(28, l->scale_pct),
                      dr.w - pad * 2, body, c->on_surface_variant, l->scale_pct);

    draw_button(s, l->dialog_cancel_btn, "Cancel", c->surface_container,
                c->on_surface, c->outline_variant, l->scale_pct, false);
    draw_button(s, l->dialog_confirm_btn, "Confirm",
                (m->dialog == PKG_DIALOG_CONFIRM_REMOVE) ? c->error : c->primary,
                (m->dialog == PKG_DIALOG_CONFIRM_REMOVE) ? c->on_error : c->on_primary,
                0u, l->scale_pct, false);
}

static void draw_snackbar(gfx_surface_t *s, const gfx_color_scheme_t *c,
                          const pkg_model_t *m, const pkg_layout_t *l) {
    if (!m->snackbar_text[0]) return;
    pkg_rect_t sr = l->snackbar_rect;
    int32_t rad = pkg_dp(8, l->scale_pct);
    uint32_t bg = m->snackbar_is_error ? c->error : c->on_surface;
    uint32_t fg = m->snackbar_is_error ? c->on_error : c->surface;
    gfx_m3_fill_rrect(s, sr.x, sr.y, sr.w, sr.h, rad, bg);
    int32_t pad = pkg_dp(12, l->scale_pct);
    int32_t ty = sr.y + (sr.h - 16) / 2;
    draw_clipped_text(s, sr.x + pad, ty, sr.w - pad * 2, m->snackbar_text, fg, l->scale_pct);
}

void pkg_render_frame(gfx_surface_t *s, const gui_m3_theme_t *theme,
                      const pkg_model_t *m, const pkg_layout_t *l) {
    if (!s || !theme || !m || !l) return;
    const gfx_color_scheme_t *c = &theme->scheme;

    gfx_m3_fill_rect(s, 0, 0, (int32_t)l->phys_w, (int32_t)l->phys_h, c->surface);
    draw_toolbar(s, c, m, l);
    draw_filters_and_search(s, c, m, l);
    draw_progress_bar(s, c, m, l);
    draw_package_list(s, c, m, l);
    draw_detail_pane(s, c, m, l);
    draw_log_drawer(s, c, m, l);
    draw_snackbar(s, c, m, l);
    draw_dialog(s, c, m, l);
}
