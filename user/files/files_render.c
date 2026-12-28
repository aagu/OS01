/*
 * user/files/files_render.c — Material 3 zero-float renderer for /bin/files (GUI-6F)
 */
#include "files_render.h"

#include <stdio.h>
#include <string.h>

static void draw_clipped_text(gfx_surface_t *s, int32_t cx, int32_t cy,
                              int32_t cw, int32_t ch, int32_t tx, int32_t ty,
                              uint32_t scale_pct, uint32_t argb, const char *text)
{
    if (!text || text[0] == '\0' || cw <= 0 || ch <= 0) {
        return;
    }
    gfx_set_clip_rect(s, cx, cy, cw, ch);
    gfx_cjk_draw_text(s, text, tx, ty, scale_pct, argb);
    gfx_clear_clip(s);
}

static void draw_btn_rect(gfx_surface_t *s, const gui_m3_theme_t *t,
                          files_rect_t r, const char *label,
                          gfx_icon_id_t icon, gui_m3_btn_variant_t variant,
                          uint32_t state)
{
    if (r.w <= 0 || r.h <= 0) {
        return;
    }
    if (!label && icon < GFX_ICON_COUNT) {
        gui_m3_icon_button_t ib = {
            .x = r.x, .y = r.y, .w = r.w, .h = r.h,
            .icon = icon,
            .variant = (variant == GUI_M3_BTN_TONAL) ? GUI_M3_ICON_BTN_TONAL : GUI_M3_ICON_BTN_STANDARD,
            .state = state,
        };
        gui_m3_icon_button_draw(s, t, &ib);
        return;
    }
    gui_m3_button_t b = {
        .x = r.x, .y = r.y, .w = r.w, .h = r.h,
        .label = label ? label : "",
        .icon = icon,
        .variant = variant,
        .state = state,
    };
    gui_m3_button_draw(s, t, &b);
}

static void draw_sidebar(gfx_surface_t *s, const gui_m3_theme_t *t,
                         const files_model_t *m, const files_layout_t *lay)
{
    if (lay->sidebar.w <= 0 || lay->sidebar.h <= 0) {
        return;
    }
    const gfx_color_scheme_t *c = &t->scheme;
    int32_t pad = files_dp(8, lay->scale_pct);
    int32_t rad = files_dp(12, lay->scale_pct);
    int32_t ico_sz = files_dp(16, lay->scale_pct);
    int32_t text_h = files_dp(16, lay->scale_pct);

    gfx_m3_fill_rect(s, lay->sidebar.x, lay->sidebar.y,
                     lay->sidebar.w, lay->sidebar.h, c->surface_container);
    gfx_m3_fill_rect(s, lay->sidebar.x + lay->sidebar.w - 1, lay->sidebar.y,
                     1, lay->sidebar.h, c->outline_variant);

    draw_clipped_text(s, lay->sidebar.x + pad, lay->sidebar.y + pad,
                      lay->sidebar.w - pad * 2, text_h,
                      lay->sidebar.x + pad, lay->sidebar.y + pad,
                      lay->scale_pct, c->on_surface_variant, "位置");

    for (size_t i = 0; i < FILES_PLACES_COUNT; i++) {
        files_rect_t r = lay->place_rects[i];
        bool active = (strcmp(m->cwd, g_files_places[i].path) == 0);
        if (active) {
            gfx_m3_fill_rrect(s, r.x, r.y, r.w, r.h, rad, c->secondary_container);
        }
        uint32_t fg = active ? c->on_secondary_container : c->on_surface;
        gfx_draw_icon(s, GFX_ICON_FILES, r.x + pad, r.y + (r.h - ico_sz) / 2, ico_sz, fg);
        draw_clipped_text(s, r.x + pad * 2 + ico_sz, r.y, r.w - pad * 3 - ico_sz, r.h,
                          r.x + pad * 2 + ico_sz, r.y + (r.h - text_h) / 2,
                          lay->scale_pct, fg, g_files_places[i].label);
    }

    if (lay->mount_rect_count > 0u) {
        int32_t my = lay->mount_rects[0].y - files_dp(18, lay->scale_pct);
        draw_clipped_text(s, lay->sidebar.x + pad, my,
                          lay->sidebar.w - pad * 2, text_h,
                          lay->sidebar.x + pad, my,
                          lay->scale_pct, c->on_surface_variant, "挂载点");
        for (size_t i = 0; i < lay->mount_rect_count; i++) {
            files_rect_t r = lay->mount_rects[i];
            bool active = (strcmp(m->cwd, m->mounts[i].mountpoint) == 0);
            if (active) {
                gfx_m3_fill_rrect(s, r.x, r.y, r.w, r.h, rad, c->secondary_container);
            }
            uint32_t fg = active ? c->on_secondary_container : c->on_surface;
            gfx_draw_icon(s, m->mounts[i].external ? GFX_ICON_USB : GFX_ICON_FILES,
                          r.x + pad, r.y + (r.h - ico_sz) / 2, ico_sz, fg);
            draw_clipped_text(s, r.x + pad * 2 + ico_sz, r.y, r.w - pad * 3 - ico_sz, r.h,
                              r.x + pad * 2 + ico_sz, r.y + (r.h - text_h) / 2,
                              lay->scale_pct, fg, m->mounts[i].mountpoint);
            if (lay->unmount_rects[i].w > 0) {
                draw_btn_rect(s, t, lay->unmount_rects[i], "卸载", GFX_ICON_COUNT,
                              GUI_M3_BTN_TONAL, GUI_M3_STATE_NORMAL);
            }
        }
    }
}

static void draw_preview_panel(gfx_surface_t *s, const gui_m3_theme_t *t,
                               const files_model_t *m, const files_layout_t *lay)
{
    if (!m->preview_open || lay->preview_panel.w <= 0 || lay->preview_panel.h <= 0) {
        return;
    }
    const gfx_color_scheme_t *c = &t->scheme;
    files_rect_t p = lay->preview_panel;
    int32_t pad = files_dp(10, lay->scale_pct);
    int32_t lh  = files_dp(18, lay->scale_pct);

    gfx_m3_fill_rect(s, p.x, p.y, p.w, p.h, c->surface_container_high);
    gfx_m3_fill_rect(s, p.x, p.y, 1, p.h, c->outline_variant);

    draw_clipped_text(s, p.x + pad, p.y + pad,
                      lay->preview_close.x - p.x - pad * 2, lh,
                      p.x + pad, p.y + pad,
                      lay->scale_pct, c->on_surface, m->preview_entry.name);
    draw_btn_rect(s, t, lay->preview_close, NULL, GFX_ICON_CLOSE,
                  GUI_M3_BTN_TEXT, GUI_M3_STATE_NORMAL);

    char meta[96];
    char sz_buf[32];
    files_fmt_size(m->preview.total_size, sz_buf, sizeof(sz_buf));
    snprintf(meta, sizeof(meta), "%s · %s · %04o%s",
             files_kind_label(m->preview_entry.kind), sz_buf,
             (unsigned)(m->preview_entry.mode & 07777u),
             m->preview.truncated ? " (已截断 32 KiB)" : "");

    int32_t y = p.y + pad + lh + files_dp(6, lay->scale_pct);
    draw_clipped_text(s, p.x + pad, y, p.w - pad * 2, lh,
                      p.x + pad, y, lay->scale_pct, c->on_surface_variant, meta);
    y += lh + files_dp(8, lay->scale_pct);
    gfx_m3_fill_rect(s, p.x + pad, y - 4, p.w - pad * 2, 1, c->outline_variant);

    if (m->preview.is_binary) {
        draw_clipped_text(s, p.x + pad, y, p.w - pad * 2, lh,
                          p.x + pad, y, lay->scale_pct, c->on_surface_variant,
                          "二进制或特殊文件（仅显示属性）");
        return;
    }

    /* Render read-only text preview lines */
    const char *cur = m->preview.text;
    char line_buf[128];
    while (*cur != '\0' && y + lh <= p.y + p.h - pad) {
        size_t l = 0u;
        while (cur[l] != '\0' && cur[l] != '\n' && cur[l] != '\r' && l + 1u < sizeof(line_buf)) {
            line_buf[l] = (cur[l] == '\t') ? ' ' : cur[l];
            l++;
        }
        /* Avoid splitting a multi-byte UTF-8 sequence across wrapped lines. */
        if (l + 1u == sizeof(line_buf) && ((unsigned char)cur[l] & 0xC0u) == 0x80u) {
            while (l > 0u && ((unsigned char)cur[l] & 0xC0u) == 0x80u) {
                l--;
            }
            if (l == 0u) {
                l = sizeof(line_buf) - 1u;
            }
        }
        line_buf[l] = '\0';
        draw_clipped_text(s, p.x + pad, y, p.w - pad * 2, lh,
                          p.x + pad, y, lay->scale_pct, c->on_surface, line_buf);
        y += lh;
        cur += l;
        if (*cur == '\r') cur++;
        if (*cur == '\n') cur++;
    }
}

static void draw_modal_dialog(gfx_surface_t *s, const gui_m3_theme_t *t,
                              const files_model_t *m, const files_layout_t *lay)
{
    if (m->dialog_kind == FILES_DIALOG_NONE || lay->dialog_box.w <= 0) {
        return;
    }
    const gfx_color_scheme_t *c = &t->scheme;
    /* Dim scrim over window */
    gfx_m3_fill_rect(s, 0, 0, lay->win_w, lay->win_h, 0x66000000u);

    const char *title = "";
    const char *body = "";
    const char *confirm_lbl = "确定";
    char del_body[160];

    if (m->dialog_kind == FILES_DIALOG_MKDIR) {
        title = "新建目录";
        body = "输入新目录名称:";
        confirm_lbl = "创建";
    } else if (m->dialog_kind == FILES_DIALOG_RENAME) {
        title = "重命名";
        body = "输入新名称:";
        confirm_lbl = "重命名";
    } else {
        title = "确认删除";
        snprintf(del_body, sizeof(del_body), "删除 \"%s\"?", m->dialog_target);
        body = del_body;
        confirm_lbl = "删除";
    }

    gui_m3_dialog_t dlg = {
        .x = lay->dialog_box.x, .y = lay->dialog_box.y,
        .w = lay->dialog_box.w, .h = lay->dialog_box.h,
        .title = title,
        .body = body,
        .cancel_label = NULL,
        .confirm_label = NULL,
        .visible = 1,
    };
    gui_m3_dialog_draw(s, t, &dlg);

    /* Custom single-line ASCII input field for mkdir / rename */
    if (lay->dialog_input.w > 0 && lay->dialog_input.h > 0) {
        files_rect_t inr = lay->dialog_input;
        int32_t rad = files_dp(8, lay->scale_pct);
        int32_t pad = files_dp(8, lay->scale_pct);
        int32_t th  = files_dp(16, lay->scale_pct);
        gfx_m3_fill_rrect(s, inr.x, inr.y, inr.w, inr.h, rad, c->surface_container_low);
        gfx_m3_stroke_rrect(s, inr.x, inr.y, inr.w, inr.h, rad, 2, c->primary);
        int32_t ty = inr.y + (inr.h - th) / 2;
        draw_clipped_text(s, inr.x + pad, inr.y, inr.w - pad * 2, inr.h,
                          inr.x + pad, ty, lay->scale_pct, c->on_surface, m->dialog_input);
        int32_t tw = gfx_cjk_measure_text(m->dialog_input, lay->scale_pct);
        int32_t cx = inr.x + pad + tw + 1;
        if (cx < inr.x + inr.w - pad) {
            gfx_m3_fill_rect(s, cx, ty, 2, th, c->primary);
        }
    }

    draw_btn_rect(s, t, lay->dialog_cancel, "取消", GFX_ICON_COUNT,
                  GUI_M3_BTN_TEXT, GUI_M3_STATE_NORMAL);
    draw_btn_rect(s, t, lay->dialog_confirm, confirm_lbl, GFX_ICON_COUNT,
                  GUI_M3_BTN_FILLED, GUI_M3_STATE_NORMAL);
}

void files_render(gfx_surface_t *s, const gui_m3_theme_t *theme,
                  const files_model_t *m, const files_layout_t *lay)
{
    if (!s || !s->pixels || !theme || !m || !lay) {
        return;
    }
    const gfx_color_scheme_t *c = &theme->scheme;
    int32_t pad = files_dp(8, lay->scale_pct);
    int32_t text_h = files_dp(16, lay->scale_pct);
    int32_t ico_sz = files_dp(16, lay->scale_pct);

    /* Background */
    gfx_m3_fill_rect(s, 0, 0, s->width, s->height, c->surface);

    /* Toolbar */
    gfx_m3_fill_rect(s, lay->toolbar.x, lay->toolbar.y,
                     lay->toolbar.w, lay->toolbar.h, c->surface_container);
    gfx_m3_fill_rect(s, 0, lay->toolbar.y + lay->toolbar.h - 1,
                     lay->win_w, 1, c->outline_variant);

    draw_btn_rect(s, theme, lay->btn_back, "<", GFX_ICON_COUNT, GUI_M3_BTN_TONAL,
                  (m->hist_pos == 0u) ? GUI_M3_STATE_DISABLED : GUI_M3_STATE_NORMAL);
    draw_btn_rect(s, theme, lay->btn_up, "^", GFX_ICON_COUNT, GUI_M3_BTN_TONAL,
                  (strcmp(m->cwd, "/") == 0) ? GUI_M3_STATE_DISABLED : GUI_M3_STATE_NORMAL);
    if (lay->btn_places.w > 0) {
        draw_btn_rect(s, theme, lay->btn_places, NULL, GFX_ICON_FILES, GUI_M3_BTN_TONAL,
                      m->places_drawer_open ? GUI_M3_STATE_SELECTED : GUI_M3_STATE_NORMAL);
    }
    draw_btn_rect(s, theme, lay->btn_refresh, "R", GFX_ICON_COUNT, GUI_M3_BTN_TEXT, GUI_M3_STATE_NORMAL);
    draw_btn_rect(s, theme, lay->btn_mkdir, "+", GFX_ICON_COUNT, GUI_M3_BTN_TONAL, GUI_M3_STATE_NORMAL);
    draw_btn_rect(s, theme, lay->btn_terminal, NULL, GFX_ICON_TERMINAL, GUI_M3_BTN_TONAL, GUI_M3_STATE_NORMAL);

    if (lay->search_bar.w > 0) {
        gui_m3_search_bar_t sb = {
            .x = lay->search_bar.x, .y = lay->search_bar.y,
            .w = lay->search_bar.w, .h = lay->search_bar.h,
            .placeholder = m->cwd,
            .query = m->search_query[0] ? m->search_query : NULL,
            .state = m->search_focused ? GUI_M3_STATE_FOCUSED : GUI_M3_STATE_NORMAL,
        };
        gui_m3_search_bar_draw(s, theme, &sb);
    }

    /* Main file list header & rows */
    files_rect_t hdr = lay->list_header;
    gfx_m3_fill_rect(s, hdr.x, hdr.y, hdr.w, hdr.h, c->surface_container_low);
    gfx_m3_fill_rect(s, hdr.x, hdr.y + hdr.h - 1, hdr.w, 1, c->outline_variant);

    int32_t col_name = hdr.x + pad;
    int32_t col_size = hdr.x + (hdr.w * 60) / 100;
    int32_t col_kind = hdr.x + (hdr.w * 82) / 100;
    int32_t hy = hdr.y + (hdr.h - text_h) / 2;

    draw_clipped_text(s, col_name, hdr.y, col_size - col_name - pad, hdr.h,
                      col_name, hy, lay->scale_pct, c->on_surface_variant, "名称");
    if (lay->ff != FILES_FF_MOBILE) {
        draw_clipped_text(s, col_size, hdr.y, col_kind - col_size - pad, hdr.h,
                          col_size, hy, lay->scale_pct, c->on_surface_variant, "大小");
        draw_clipped_text(s, col_kind, hdr.y, hdr.x + hdr.w - col_kind - pad, hdr.h,
                          col_kind, hy, lay->scale_pct, c->on_surface_variant, "类型");
    }

    files_rect_t body = lay->list_body;
    if (m->visible_count == 0u) {
        draw_clipped_text(s, body.x + pad, body.y + pad * 2, body.w - pad * 2, text_h,
                          body.x + pad, body.y + pad * 2, lay->scale_pct,
                          c->on_surface_variant, "空目录或无匹配项");
    } else {
        int32_t start = m->scroll_row;
        if (start < 0) start = 0;
        for (int32_t r = 0; r < lay->visible_rows; r++) {
            size_t idx = (size_t)(start + r);
            if (idx >= m->visible_count) {
                break;
            }
            const files_entry_t *ent = &m->entries[m->visible_idx[idx]];
            int32_t ry = body.y + r * lay->row_h;
            bool sel = ((int32_t)idx == m->selected);
            if (sel) {
                gfx_m3_fill_rect(s, body.x, ry, body.w, lay->row_h, c->secondary_container);
            } else if ((r & 1) != 0) {
                gfx_m3_fill_rect(s, body.x, ry, body.w, lay->row_h, c->surface_container_low);
            }

            uint32_t fg = sel ? c->on_secondary_container : c->on_surface;
            uint32_t fg2 = sel ? c->on_secondary_container : c->on_surface_variant;
            int32_t ty = ry + (lay->row_h - text_h) / 2;

            gfx_icon_id_t icon = (ent->kind == FILES_KIND_DIR) ? GFX_ICON_FILES : GFX_ICON_EDITOR;
            gfx_draw_icon(s, icon, col_name, ry + (lay->row_h - ico_sz) / 2, ico_sz, fg);

            int32_t name_x = col_name + ico_sz + files_dp(6, lay->scale_pct);
            int32_t name_w = (lay->ff == FILES_FF_MOBILE)
                                 ? (body.x + body.w - name_x - files_dp(70, lay->scale_pct))
                                 : (col_size - name_x - pad);
            draw_clipped_text(s, name_x, ry, name_w, lay->row_h,
                              name_x, ty, lay->scale_pct, fg, ent->name);

            char sz_buf[32];
            if (ent->kind == FILES_KIND_DIR) {
                snprintf(sz_buf, sizeof(sz_buf), "-");
            } else {
                files_fmt_size(ent->size, sz_buf, sizeof(sz_buf));
            }

            if (lay->ff == FILES_FF_MOBILE) {
                int32_t sx = body.x + body.w - files_dp(66, lay->scale_pct);
                draw_clipped_text(s, sx, ry, files_dp(60, lay->scale_pct), lay->row_h,
                                  sx, ty, lay->scale_pct, fg2, sz_buf);
            } else {
                draw_clipped_text(s, col_size, ry, col_kind - col_size - pad, lay->row_h,
                                  col_size, ty, lay->scale_pct, fg2, sz_buf);
                draw_clipped_text(s, col_kind, ry, body.x + body.w - col_kind - pad, lay->row_h,
                                  col_kind, ty, lay->scale_pct, fg2, files_kind_label(ent->kind));
            }
        }
    }

    /* Preview panel (Wide side pane or Compact/Mobile overlay) */
    draw_preview_panel(s, theme, m, lay);

    /* Sidebar (drawn after list so Compact/Mobile drawer overlays cleanly) */
    draw_sidebar(s, theme, m, lay);

    /* Status bar */
    files_rect_t st = lay->status_bar;
    gfx_m3_fill_rect(s, st.x, st.y, st.w, st.h, c->surface_container);
    gfx_m3_fill_rect(s, st.x, st.y, st.w, 1, c->outline_variant);
    char status_txt[96];
    snprintf(status_txt, sizeof(status_txt), "%zu 项 · %s",
             m->visible_count, m->cwd);
    draw_clipped_text(s, st.x + pad, st.y,
                      lay->btn_copy_path.x - st.x - pad * 2, st.h,
                      st.x + pad, st.y + (st.h - text_h) / 2,
                      lay->scale_pct, c->on_surface_variant, status_txt);

    draw_btn_rect(s, theme, lay->btn_copy_path, "复制路径", GFX_ICON_COUNT,
                  GUI_M3_BTN_TEXT, GUI_M3_STATE_NORMAL);
    draw_btn_rect(s, theme, lay->btn_paste, "粘贴", GFX_ICON_COUNT,
                  GUI_M3_BTN_TEXT,
                  (m->clip_mode == FILES_CLIP_NONE) ? GUI_M3_STATE_DISABLED : GUI_M3_STATE_NORMAL);
    draw_btn_rect(s, theme, lay->btn_delete, "删除", GFX_ICON_COUNT,
                  GUI_M3_BTN_TEXT,
                  (m->selected < 0) ? GUI_M3_STATE_DISABLED : GUI_M3_STATE_NORMAL);

    /* Snackbar */
    if (m->snackbar_visible && lay->snackbar.w > 0) {
        gui_m3_snackbar_t sn = {
            .x = lay->snackbar.x, .y = lay->snackbar.y,
            .w = lay->snackbar.w, .h = lay->snackbar.h,
            .message = m->snackbar_msg,
            .action_label = NULL,
            .visible = 1,
        };
        gui_m3_snackbar_draw(s, theme, &sn);
    }

    /* Modal Dialog (topmost) */
    draw_modal_dialog(s, theme, m, lay);
}
