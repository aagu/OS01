#include "pkg_layout.h"

#include <string.h>

int32_t pkg_dp(int32_t dp, uint32_t scale_pct) {
    if (scale_pct < 50u) scale_pct = 100u;
    int64_t v = ((int64_t)dp * (int64_t)scale_pct + 50LL) / 100LL;
    return (int32_t)v;
}

pkg_form_factor_t pkg_classify_form(int32_t logical_w) {
    if (logical_w >= 600) return PKG_FORM_WIDE;
    if (logical_w >= 420) return PKG_FORM_COMPACT;
    return PKG_FORM_MOBILE;
}

static bool rect_contains(pkg_rect_t r, int32_t x, int32_t y) {
    return r.w > 0 && r.h > 0 && x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h;
}

void pkg_layout_compute(pkg_layout_t *out, uint32_t phys_w, uint32_t phys_h,
                        uint32_t scale_pct, bool log_expanded,
                        bool mobile_show_detail) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (scale_pct < 50u) scale_pct = 100u;

    out->phys_w = phys_w;
    out->phys_h = phys_h;
    out->scale_pct = scale_pct;
    out->logical_w = (int32_t)(((uint64_t)phys_w * 100ULL) / scale_pct);
    out->logical_h = (int32_t)(((uint64_t)phys_h * 100ULL) / scale_pct);
    out->form = pkg_classify_form(out->logical_w);
    out->log_expanded = log_expanded;

    int32_t W = (int32_t)phys_w;
    int32_t H = (int32_t)phys_h;
    int32_t pad = pkg_dp(8, scale_pct);
    int32_t gap = pkg_dp(6, scale_pct);

    /* Top toolbar */
    int32_t tb_h = (out->form == PKG_FORM_MOBILE) ? pkg_dp(48, scale_pct) : pkg_dp(44, scale_pct);
    out->toolbar_rect = (pkg_rect_t){0, 0, W, tb_h};

    int32_t btn_h = (out->form == PKG_FORM_MOBILE) ? pkg_dp(44, scale_pct) : pkg_dp(32, scale_pct);
    int32_t btn_y = (tb_h - btn_h) / 2;
    int32_t bx = pad;

    int32_t bw_upd = (out->form == PKG_FORM_MOBILE) ? pkg_dp(76, scale_pct) : pkg_dp(84, scale_pct);
    int32_t bw_upg = (out->form == PKG_FORM_MOBILE) ? pkg_dp(88, scale_pct) : pkg_dp(106, scale_pct);
    int32_t bw_ver = (out->form == PKG_FORM_MOBILE) ? pkg_dp(68, scale_pct) : pkg_dp(76, scale_pct);
    int32_t bw_rb  = (out->form == PKG_FORM_MOBILE) ? pkg_dp(74, scale_pct) : pkg_dp(86, scale_pct);

    int32_t total_bw = bw_upd + bw_upg + bw_ver + bw_rb;
    int32_t avail_bw = W - pad * 2 - gap * 3;
    if (W < 340 && avail_bw > 0 && total_bw > avail_bw) {
        bw_upd = (bw_upd * avail_bw) / total_bw;
        bw_upg = (bw_upg * avail_bw) / total_bw;
        bw_ver = (bw_ver * avail_bw) / total_bw;
        bw_rb  = avail_bw - bw_upd - bw_upg - bw_ver;
    }

    out->btn_update      = (pkg_rect_t){bx, btn_y, bw_upd, btn_h}; bx += bw_upd + gap;
    out->btn_upgrade_all = (pkg_rect_t){bx, btn_y, bw_upg, btn_h}; bx += bw_upg + gap;
    out->btn_verify      = (pkg_rect_t){bx, btn_y, bw_ver, btn_h}; bx += bw_ver + gap;
    out->btn_rollback    = (pkg_rect_t){bx, btn_y, bw_rb,  btn_h};

    /* Search + Filter chip row */
    int32_t bar_y = tb_h;
    int32_t chip_h = (out->form == PKG_FORM_MOBILE) ? pkg_dp(44, scale_pct) : pkg_dp(30, scale_pct);
    int32_t search_h = (out->form == PKG_FORM_MOBILE) ? pkg_dp(44, scale_pct) : pkg_dp(32, scale_pct);

    int32_t content_top;
    if (out->form == PKG_FORM_WIDE) {
        int32_t row_h2 = pkg_dp(42, scale_pct);
        int32_t cy = bar_y + (row_h2 - chip_h) / 2;
        int32_t cx = pad;
        int32_t cw[PKG_FILTER_COUNT] = {
            pkg_dp(58, scale_pct), pkg_dp(88, scale_pct),
            pkg_dp(98, scale_pct), pkg_dp(88, scale_pct)
        };
        for (int i = 0; i < PKG_FILTER_COUNT; i++) {
            out->filter_rects[i] = (pkg_rect_t){cx, cy, cw[i], chip_h};
            cx += cw[i] + gap;
        }
        int32_t sw = W - cx - pad;
        if (sw < pkg_dp(120, scale_pct)) sw = pkg_dp(120, scale_pct);
        out->search_rect = (pkg_rect_t){cx, bar_y + (row_h2 - search_h) / 2, sw, search_h};
        content_top = bar_y + row_h2;
    } else {
        /* Compact & Mobile: stacked search bar then filter chips */
        out->search_rect = (pkg_rect_t){pad, bar_y + gap / 2, W - pad * 2, search_h};
        int32_t cy = out->search_rect.y + out->search_rect.h + gap;
        int32_t avail_w = W - pad * 2 - gap * (PKG_FILTER_COUNT - 1);
        int32_t cw = avail_w / PKG_FILTER_COUNT;
        if (cw < pkg_dp(44, scale_pct)) cw = pkg_dp(44, scale_pct);
        int32_t cx = pad;
        for (int i = 0; i < PKG_FILTER_COUNT; i++) {
            out->filter_rects[i] = (pkg_rect_t){cx, cy, cw, chip_h};
            cx += cw + gap;
        }
        content_top = cy + chip_h + gap;
    }

    /* Linear progress strip (4 dp) */
    int32_t prog_h = pkg_dp(4, scale_pct);
    out->progress_rect = (pkg_rect_t){0, content_top, W, prog_h};
    content_top += prog_h;

    /* Bottom log drawer */
    int32_t log_bar_h = (out->form == PKG_FORM_MOBILE) ? pkg_dp(44, scale_pct) : pkg_dp(30, scale_pct);
    int32_t log_body_h = log_expanded ? pkg_dp(120, scale_pct) : 0;
    if (log_body_h > H / 2) log_body_h = H / 2;

    int32_t content_bottom = H - log_bar_h - log_body_h;
    int32_t min_bottom = content_top + pkg_dp(60, scale_pct);
    if (min_bottom > H - log_bar_h) min_bottom = H - log_bar_h;
    if (min_bottom < content_top) min_bottom = content_top;
    if (content_bottom < min_bottom) {
        content_bottom = min_bottom;
        log_body_h = H - log_bar_h - content_bottom;
        if (log_body_h < 0) log_body_h = 0;
    }
    if (content_bottom + log_bar_h > H) {
        content_bottom = (H > log_bar_h) ? (H - log_bar_h) : 0;
        log_body_h = 0;
    }

    out->log_bar_rect = (pkg_rect_t){0, content_bottom, W, log_bar_h};
    int32_t lt_w = pkg_dp(76, scale_pct);
    out->log_toggle_btn = (pkg_rect_t){W - lt_w - pad, content_bottom + pkg_dp(2, scale_pct),
                                       lt_w, log_bar_h - pkg_dp(4, scale_pct)};
    out->log_body_rect = (pkg_rect_t){0, content_bottom + log_bar_h, W, log_body_h};

    /* Main content area: Wide/Compact = split list + detail; Mobile = single pane */
    int32_t content_h = content_bottom - content_top;
    out->row_h = (out->form == PKG_FORM_MOBILE) ? pkg_dp(48, scale_pct) : pkg_dp(36, scale_pct);

    if (out->form == PKG_FORM_WIDE) {
        int32_t detail_w = pkg_dp(260, scale_pct);
        if (detail_w > (W * 42) / 100) detail_w = (W * 42) / 100;
        out->list_rect = (pkg_rect_t){0, content_top, W - detail_w, content_h};
        out->detail_rect = (pkg_rect_t){W - detail_w, content_top, detail_w, content_h};
        out->show_detail_pane = true;
    } else if (out->form == PKG_FORM_COMPACT) {
        int32_t detail_w = pkg_dp(200, scale_pct);
        if (detail_w > (W * 45) / 100) detail_w = (W * 45) / 100;
        out->list_rect = (pkg_rect_t){0, content_top, W - detail_w, content_h};
        out->detail_rect = (pkg_rect_t){W - detail_w, content_top, detail_w, content_h};
        out->show_detail_pane = true;
    } else {
        /* Mobile */
        if (mobile_show_detail) {
            out->list_rect = (pkg_rect_t){0, 0, 0, 0};
            out->detail_rect = (pkg_rect_t){0, content_top, W, content_h};
            out->show_detail_pane = true;
            out->mobile_back_btn = (pkg_rect_t){pad, content_top + pad,
                                                pkg_dp(72, scale_pct), pkg_dp(44, scale_pct)};
        } else {
            out->list_rect = (pkg_rect_t){0, content_top, W, content_h};
            out->detail_rect = (pkg_rect_t){0, 0, 0, 0};
            out->show_detail_pane = false;
        }
    }

    if (out->show_detail_pane && out->detail_rect.w > 0) {
        int32_t act_h = (out->form == PKG_FORM_MOBILE) ? pkg_dp(44, scale_pct) : pkg_dp(34, scale_pct);
        int32_t act_y = out->detail_rect.y + pkg_dp(80, scale_pct);
        if (out->form == PKG_FORM_MOBILE) act_y += pkg_dp(48, scale_pct);
        int32_t half_w = (out->detail_rect.w - pad * 3) / 2;
        if (half_w < pkg_dp(60, scale_pct)) half_w = pkg_dp(60, scale_pct);
        out->detail_btn_primary = (pkg_rect_t){out->detail_rect.x + pad, act_y, half_w, act_h};
        out->detail_btn_secondary = (pkg_rect_t){out->detail_rect.x + pad * 2 + half_w, act_y, half_w, act_h};
    }

    out->visible_rows = (out->row_h > 0 && out->list_rect.h > 0)
                            ? (out->list_rect.h / out->row_h) : 0;

    /* Centered modal dialog */
    int32_t dw = pkg_dp(320, scale_pct);
    if (dw > W - pad * 4) dw = W - pad * 4;
    int32_t dh = pkg_dp(150, scale_pct);
    out->dialog_rect = (pkg_rect_t){(W - dw) / 2, (H - dh) / 2, dw, dh};
    int32_t db_w = pkg_dp(92, scale_pct);
    int32_t db_h = (out->form == PKG_FORM_MOBILE) ? pkg_dp(44, scale_pct) : pkg_dp(34, scale_pct);
    int32_t db_y = out->dialog_rect.y + dh - db_h - pkg_dp(14, scale_pct);
    out->dialog_confirm_btn = (pkg_rect_t){out->dialog_rect.x + dw - db_w - pkg_dp(14, scale_pct),
                                           db_y, db_w, db_h};
    out->dialog_cancel_btn  = (pkg_rect_t){out->dialog_confirm_btn.x - db_w - pkg_dp(10, scale_pct),
                                           db_y, db_w, db_h};

    /* Snackbar above log bar */
    int32_t sb_w = pkg_dp(340, scale_pct);
    if (sb_w > W - pad * 4) sb_w = W - pad * 4;
    int32_t sb_h = pkg_dp(36, scale_pct);
    out->snackbar_rect = (pkg_rect_t){(W - sb_w) / 2,
                                      out->log_bar_rect.y - sb_h - pkg_dp(8, scale_pct),
                                      sb_w, sb_h};
}

pkg_hit_result_t pkg_layout_hit_test(const pkg_layout_t *l, int32_t px, int32_t py,
                                     bool dialog_open, int32_t list_scroll,
                                     int32_t filtered_count) {
    pkg_hit_result_t res = { PKG_HIT_NONE, -1 };
    if (!l) return res;

    if (dialog_open) {
        if (rect_contains(l->dialog_confirm_btn, px, py)) {
            res.kind = PKG_HIT_DIALOG_CONFIRM;
        } else if (rect_contains(l->dialog_cancel_btn, px, py)) {
            res.kind = PKG_HIT_DIALOG_CANCEL;
        }
        return res;
    }

    if (rect_contains(l->btn_update, px, py))      { res.kind = PKG_HIT_BTN_UPDATE; return res; }
    if (rect_contains(l->btn_upgrade_all, px, py)) { res.kind = PKG_HIT_BTN_UPGRADE_ALL; return res; }
    if (rect_contains(l->btn_verify, px, py))      { res.kind = PKG_HIT_BTN_VERIFY; return res; }
    if (rect_contains(l->btn_rollback, px, py))    { res.kind = PKG_HIT_BTN_ROLLBACK; return res; }
    if (rect_contains(l->search_rect, px, py))     { res.kind = PKG_HIT_SEARCH_BAR; return res; }

    for (int i = 0; i < PKG_FILTER_COUNT; i++) {
        if (rect_contains(l->filter_rects[i], px, py)) {
            res.kind = (pkg_hit_kind_t)(PKG_HIT_FILTER_ALL + i);
            res.index = i;
            return res;
        }
    }

    if (rect_contains(l->log_toggle_btn, px, py) || rect_contains(l->log_bar_rect, px, py)) {
        res.kind = PKG_HIT_LOG_TOGGLE;
        return res;
    }

    if (l->show_detail_pane) {
        if (l->form == PKG_FORM_MOBILE && rect_contains(l->mobile_back_btn, px, py)) {
            res.kind = PKG_HIT_MOBILE_BACK;
            return res;
        }
        if (rect_contains(l->detail_btn_primary, px, py)) {
            res.kind = PKG_HIT_DETAIL_PRIMARY;
            return res;
        }
        if (rect_contains(l->detail_btn_secondary, px, py)) {
            res.kind = PKG_HIT_DETAIL_SECONDARY;
            return res;
        }
    }

    if (rect_contains(l->list_rect, px, py) && l->row_h > 0) {
        int32_t row = list_scroll + (py - l->list_rect.y) / l->row_h;
        if (row >= 0 && row < filtered_count) {
            res.kind = PKG_HIT_LIST_ROW;
            res.index = row;
            return res;
        }
    }

    return res;
}
