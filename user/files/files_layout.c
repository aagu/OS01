/*
 * user/files/files_layout.c — Pure-integer 3-form-factor layout for /bin/files (GUI-6F)
 */
#include "files_layout.h"

#include <string.h>

files_form_factor_t files_layout_classify(int32_t win_w_px, uint32_t scale_pct)
{
    if (scale_pct < 100u) scale_pct = 100u;
    int32_t win_dp = (win_w_px * 100) / (int32_t)scale_pct;
    if (win_dp >= 600) {
        return FILES_FF_WIDE;
    }
    if (win_dp >= 420) {
        return FILES_FF_COMPACT;
    }
    return FILES_FF_MOBILE;
}

void files_layout_compute(const files_model_t *m, int32_t win_w_px, int32_t win_h_px,
                          uint32_t scale_pct, files_layout_t *out)
{
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (scale_pct < 100u) scale_pct = 100u;
    if (scale_pct > 300u) scale_pct = 300u;

    out->win_w = win_w_px;
    out->win_h = win_h_px;
    out->scale_pct = scale_pct;
    out->ff = files_layout_classify(win_w_px, scale_pct);

    int32_t pad     = files_dp(8, scale_pct);
    int32_t gap     = files_dp(6, scale_pct);
    int32_t btn_h   = (out->ff == FILES_FF_MOBILE) ? files_dp(44, scale_pct) : files_dp(30, scale_pct);
    int32_t tb_h    = btn_h + pad * 2;
    int32_t sb_h    = (out->ff == FILES_FF_MOBILE) ? files_dp(44, scale_pct) : files_dp(28, scale_pct);
    int32_t row_h   = (out->ff == FILES_FF_MOBILE) ? files_dp(44, scale_pct) : files_dp(28, scale_pct);
    int32_t hdr_h   = files_dp(24, scale_pct);

    /* Toolbar */
    out->toolbar = (files_rect_t){ 0, 0, win_w_px, tb_h };
    int32_t cx = pad;
    int32_t by = pad;
    int32_t sq = btn_h;

    out->btn_back = (files_rect_t){ cx, by, sq, btn_h };
    cx += sq + gap;
    out->btn_up = (files_rect_t){ cx, by, sq, btn_h };
    cx += sq + gap;

    if (out->ff != FILES_FF_WIDE) {
        out->btn_places = (files_rect_t){ cx, by, sq, btn_h };
        cx += sq + gap;
    }

    int32_t right_x = win_w_px - pad;
    out->btn_terminal = (files_rect_t){ right_x - sq, by, sq, btn_h };
    right_x -= sq + gap;
    out->btn_mkdir = (files_rect_t){ right_x - sq, by, sq, btn_h };
    right_x -= sq + gap;
    out->btn_refresh = (files_rect_t){ right_x - sq, by, sq, btn_h };
    right_x -= sq + gap;

    int32_t sw = right_x - cx;
    if (sw > files_dp(64, scale_pct)) {
        out->search_bar = (files_rect_t){ cx, by, sw, btn_h };
    }

    /* Status bar at bottom */
    out->status_bar = (files_rect_t){ 0, win_h_px - sb_h, win_w_px, sb_h };
    int32_t s_btn_w = files_dp(56, scale_pct);
    int32_t s_btn_h = (out->ff == FILES_FF_MOBILE) ? sb_h : (sb_h - files_dp(4, scale_pct));
    int32_t s_btn_y = out->status_bar.y + (sb_h - s_btn_h) / 2;
    int32_t s_rx = win_w_px - pad;
    out->btn_delete = (files_rect_t){ s_rx - s_btn_w, s_btn_y, s_btn_w, s_btn_h };
    s_rx -= s_btn_w + gap;
    out->btn_paste = (files_rect_t){ s_rx - s_btn_w, s_btn_y, s_btn_w, s_btn_h };
    s_rx -= s_btn_w + gap;
    out->btn_copy_path = (files_rect_t){ s_rx - files_dp(72, scale_pct), s_btn_y, files_dp(72, scale_pct), s_btn_h };

    int32_t body_y = tb_h;
    int32_t body_h = win_h_px - tb_h - sb_h;
    if (body_h < 0) body_h = 0;

    /* Sidebar: fixed on Wide, overlay drawer on Compact/Mobile when open */
    int32_t main_x = 0;
    int32_t main_w = win_w_px;
    bool show_sidebar = (out->ff == FILES_FF_WIDE) || (m && m->places_drawer_open);
    if (show_sidebar) {
        int32_t sb_w = files_dp(188, scale_pct);
        if (sb_w > win_w_px - files_dp(80, scale_pct)) {
            sb_w = win_w_px - files_dp(40, scale_pct);
        }
        out->sidebar = (files_rect_t){ 0, body_y, sb_w, body_h };
        if (out->ff == FILES_FF_WIDE) {
            main_x = sb_w;
            main_w = win_w_px - sb_w;
        }

        int32_t item_h = (out->ff == FILES_FF_MOBILE) ? files_dp(44, scale_pct) : files_dp(30, scale_pct);
        int32_t iy = body_y + pad + files_dp(18, scale_pct);
        for (size_t i = 0; i < FILES_PLACES_COUNT; i++) {
            out->place_rects[i] = (files_rect_t){ pad, iy, sb_w - pad * 2, item_h };
            iy += item_h + files_dp(4, scale_pct);
        }

        iy += files_dp(18, scale_pct);
        size_t mcnt = m ? m->mount_count : 0u;
        if (mcnt > FILES_MAX_MOUNTS) mcnt = FILES_MAX_MOUNTS;
        out->mount_rect_count = mcnt;
        for (size_t i = 0; i < mcnt; i++) {
            if (iy + item_h > body_y + body_h) {
                out->mount_rect_count = i;
                break;
            }
            int32_t um_w = (m && m->mounts[i].external) ? files_dp(44, scale_pct) : 0;
            out->mount_rects[i] = (files_rect_t){
                pad, iy, sb_w - pad * 2 - (um_w > 0 ? um_w + gap : 0), item_h
            };
            if (um_w > 0) {
                out->unmount_rects[i] = (files_rect_t){
                    sb_w - pad - um_w, iy, um_w, item_h
                };
            }
            iy += item_h + files_dp(4, scale_pct);
        }
    }

    /* Optional right-side / overlay preview panel */
    bool preview_open = m && m->preview_open;
    if (preview_open) {
        if (out->ff == FILES_FF_WIDE && main_w >= files_dp(420, scale_pct)) {
            int32_t pw = files_dp(252, scale_pct);
            out->preview_panel = (files_rect_t){ main_x + main_w - pw, body_y, pw, body_h };
            main_w -= pw;
        } else {
            int32_t inset = (out->ff == FILES_FF_MOBILE) ? 0 : pad;
            out->preview_panel = (files_rect_t){
                main_x + inset, body_y + inset,
                main_w - inset * 2, body_h - inset * 2
            };
        }
        int32_t close_sz = (out->ff == FILES_FF_MOBILE) ? files_dp(44, scale_pct) : files_dp(26, scale_pct);
        out->preview_close = (files_rect_t){
            out->preview_panel.x + out->preview_panel.w - close_sz - pad,
            out->preview_panel.y + pad,
            close_sz, close_sz
        };
    }

    /* Main file list */
    out->list_header = (files_rect_t){ main_x, body_y, main_w, hdr_h };
    out->list_body   = (files_rect_t){ main_x, body_y + hdr_h, main_w, body_h - hdr_h };
    if (out->list_body.h < 0) out->list_body.h = 0;
    out->row_h = row_h;
    out->visible_rows = (row_h > 0) ? (out->list_body.h / row_h) : 0;

    /* Modal dialog */
    if (m && m->dialog_kind != FILES_DIALOG_NONE) {
        int32_t dw = files_dp(320, scale_pct);
        int32_t dh = (m->dialog_kind == FILES_DIALOG_DELETE)
                         ? files_dp(140, scale_pct)
                         : files_dp(172, scale_pct);
        if (dw > win_w_px - pad * 2) dw = win_w_px - pad * 2;
        if (dh > win_h_px - pad * 2) dh = win_h_px - pad * 2;
        int32_t dx = (win_w_px - dw) / 2;
        int32_t dy = (win_h_px - dh) / 2;
        out->dialog_box = (files_rect_t){ dx, dy, dw, dh };

        if (m->dialog_kind == FILES_DIALOG_MKDIR || m->dialog_kind == FILES_DIALOG_RENAME) {
            out->dialog_input = (files_rect_t){
                dx + files_dp(18, scale_pct),
                dy + files_dp(64, scale_pct),
                dw - files_dp(36, scale_pct),
                files_dp(34, scale_pct)
            };
        }

        int32_t db_w = files_dp(76, scale_pct);
        int32_t db_h = (out->ff == FILES_FF_MOBILE) ? files_dp(44, scale_pct) : files_dp(32, scale_pct);
        int32_t db_y = dy + dh - db_h - files_dp(14, scale_pct);
        out->dialog_confirm = (files_rect_t){ dx + dw - db_w - files_dp(16, scale_pct), db_y, db_w, db_h };
        out->dialog_cancel  = (files_rect_t){ out->dialog_confirm.x - db_w - gap, db_y, db_w, db_h };
    }

    /* Snackbar */
    if (m && m->snackbar_visible) {
        int32_t sw_px = files_dp(280, scale_pct);
        if (sw_px > win_w_px - pad * 2) sw_px = win_w_px - pad * 2;
        int32_t sh_px = files_dp(36, scale_pct);
        out->snackbar = (files_rect_t){
            (win_w_px - sw_px) / 2,
            out->status_bar.y - sh_px - pad,
            sw_px, sh_px
        };
    }
}
