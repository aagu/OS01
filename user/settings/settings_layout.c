/*
 * user/settings/settings_layout.c — 3-form-factor pure-integer layout for /bin/settings (GUI-6G)
 */
#include "settings_layout.h"

#include "gui/gui_m3_widgets.h"

#include <string.h>

static bool rect_contains(settings_rect_t r, int32_t x, int32_t y)
{
    return r.w > 0 && r.h > 0 &&
           x >= r.x && x < r.x + r.w &&
           y >= r.y && y < r.y + r.h;
}

settings_form_factor_t settings_layout_derive_form(uint32_t width_px, uint32_t scale_pct)
{
    uint32_t sc = gui_clamp_scale_pct(scale_pct);
    uint32_t logical_w = (width_px * 100u) / sc;
    if (logical_w >= 600u) return SETTINGS_FORM_WIDE;
    if (logical_w >= 420u) return SETTINGS_FORM_COMPACT;
    return SETTINGS_FORM_MOBILE;
}

void settings_layout_compute(const settings_model_t *m,
                             uint32_t width_px,
                             uint32_t height_px,
                             uint32_t scale_pct,
                             settings_layout_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    uint32_t s = gui_clamp_scale_pct(scale_pct);
    out->width = width_px;
    out->height = height_px;
    out->scale_pct = s;
    out->form = settings_layout_derive_form(width_px, s);

    int32_t w = (int32_t)width_px;
    int32_t h = (int32_t)height_px;
    int32_t pad = gui_dp_to_px(16, s);
    int32_t gap = gui_dp_to_px(10, s);
    int32_t target_h = gui_dp_to_px(out->form == SETTINGS_FORM_MOBILE ? 46 : 38, s);

    /* Navigation region */
    if (out->form == SETTINGS_FORM_MOBILE) {
        int32_t tab_h = gui_dp_to_px(48, s);
        out->nav_area = (settings_rect_t){ 0, 0, w, tab_h };
        int32_t item_w = w / (int32_t)SETTINGS_SEC_COUNT;
        for (int i = 0; i < (int)SETTINGS_SEC_COUNT; i++) {
            out->nav_items[i] = (settings_rect_t){ i * item_w, 0, item_w, tab_h };
        }
        out->content_area = (settings_rect_t){ 0, tab_h, w, h - tab_h };
    } else {
        int32_t rail_w = gui_dp_to_px(out->form == SETTINGS_FORM_WIDE ? 180 : 120, s);
        out->nav_area = (settings_rect_t){ 0, 0, rail_w, h };
        int32_t ny = gui_dp_to_px(56, s);
        int32_t nh = gui_dp_to_px(44, s);
        for (int i = 0; i < (int)SETTINGS_SEC_COUNT; i++) {
            out->nav_items[i] = (settings_rect_t){
                gui_dp_to_px(10, s),
                ny + i * (nh + gui_dp_to_px(6, s)),
                rail_w - gui_dp_to_px(20, s),
                nh
            };
        }
        out->content_area = (settings_rect_t){ rail_w, 0, w - rail_w, h };
    }

    int32_t cx = out->content_area.x + pad;
    int32_t cw = out->content_area.w - 2 * pad;
    int32_t min_cw = gui_dp_to_px(160, s);
    int32_t max_cw = w - 2 * pad;
    if (max_cw < 0) max_cw = 0;
    if (min_cw > max_cw) min_cw = max_cw;
    if (cw < min_cw) cw = min_cw;
    if (cw > max_cw) cw = max_cw;
    int32_t cy = out->content_area.y + gui_dp_to_px(56, s);

    /* Section 0: Appearance */
    {
        int32_t chip_w = (cw - 3 * gap) / 4;
        for (int i = 0; i < 4; i++) {
            out->seed_chips[i] = (settings_rect_t){ cx + i * (chip_w + gap), cy, chip_w, target_h };
        }
        int32_t y2 = cy + target_h + gui_dp_to_px(18, s);
        out->dark_toggle = (settings_rect_t){ cx, y2, cw, target_h };

        int32_t y3 = y2 + target_h + gui_dp_to_px(28, s);
        int32_t f_w = (cw - 2 * gap) / 3;
        for (int i = 0; i < 3; i++) {
            out->focus_chips[i] = (settings_rect_t){ cx + i * (f_w + gap), y3, f_w, target_h };
        }

        int32_t y4 = y3 + target_h + gui_dp_to_px(28, s);
        size_t wp_n = m ? m->wallpaper_count : 0u;
        if (wp_n > 5u) wp_n = 5u;
        out->wp_row_count = wp_n + 1u; /* +1 for "None" option */
        int32_t row_h = gui_dp_to_px(out->form == SETTINGS_FORM_MOBILE ? 44 : 34, s);
        for (size_t i = 0; i < out->wp_row_count; i++) {
            out->wp_rows[i] = (settings_rect_t){
                cx,
                y4 + (int32_t)i * (row_h + gui_dp_to_px(6, s)),
                cw,
                row_h
            };
        }
    }

    /* Section 1: Display & Scale */
    {
        int32_t chip_w = (cw - 3 * gap) / 4;
        for (int i = 0; i < 4; i++) {
            out->scale_chips[i] = (settings_rect_t){ cx + i * (chip_w + gap), cy, chip_w, target_h };
        }
        int32_t y2 = cy + target_h + gui_dp_to_px(18, s);
        out->tty_sync_toggle = (settings_rect_t){ cx, y2, cw, target_h };

        int32_t y3 = y2 + target_h + gui_dp_to_px(28, s);
        size_t rn = m ? m->display_modes.count : 0u;
        if (rn > 6u) rn = 6u;
        out->res_row_count = rn;
        int32_t row_h = gui_dp_to_px(out->form == SETTINGS_FORM_MOBILE ? 44 : 36, s);
        for (size_t i = 0; i < rn; i++) {
            out->res_rows[i] = (settings_rect_t){
                cx,
                y3 + (int32_t)i * (row_h + gui_dp_to_px(6, s)),
                cw,
                row_h
            };
        }
    }

    /* Section 2: Network & Services */
    {
        int32_t y_ssh = cy + gui_dp_to_px(92, s);
        out->ssh_toggle = (settings_rect_t){ cx, y_ssh, cw, target_h };
        int32_t refresh_w = gui_dp_to_px(150, s);
        if (refresh_w > cw) refresh_w = cw;
        out->refresh_btn = (settings_rect_t){
            cx,
            y_ssh + target_h + gui_dp_to_px(14, s),
            refresh_w,
            target_h
        };
    }

    /* Section 3: System & About */
    {
        int32_t y_act = cy + gui_dp_to_px(150, s);
        out->bugreport_btn = (settings_rect_t){ cx, y_act, cw, target_h };
        int32_t y_pwr = y_act + target_h + gui_dp_to_px(16, s);
        int32_t half_w = (cw - gap) / 2;
        out->reboot_btn = (settings_rect_t){ cx, y_pwr, half_w, target_h };
        out->poweroff_btn = (settings_rect_t){ cx + half_w + gap, y_pwr, half_w, target_h };
    }

    /* Confirmation dialog */
    {
        int32_t dw = gui_dp_to_px(out->form == SETTINGS_FORM_MOBILE ? 300 : 340, s);
        if (dw > w - 2 * pad) dw = w - 2 * pad;
        if (dw < 0) dw = 0;
        int32_t dh = gui_dp_to_px(164, s);
        if (dh > h) dh = h;
        int32_t dx = (w - dw) / 2;
        int32_t dy = (h - dh) / 2;
        out->dialog_box = (settings_rect_t){ dx, dy, dw, dh };
        int32_t bw = gui_dp_to_px(108, s);
        int32_t btn_pad = gui_dp_to_px(26, s);
        if (2 * bw + btn_pad > dw) {
            bw = (dw - btn_pad) / 2;
            if (bw < 0) bw = 0;
        }
        int32_t bh = gui_dp_to_px(out->form == SETTINGS_FORM_MOBILE ? 44 : 38, s);
        int32_t by = dy + dh - bh - gui_dp_to_px(16, s);
        out->dialog_cancel = (settings_rect_t){ dx + dw - 2 * bw - btn_pad, by, bw, bh };
        out->dialog_ok = (settings_rect_t){ dx + dw - bw - gui_dp_to_px(16, s), by, bw, bh };
    }

    /* Snackbar */
    {
        int32_t sb_h = gui_dp_to_px(40, s);
        int32_t sb_w = cw;
        if (sb_w > gui_dp_to_px(420, s)) sb_w = gui_dp_to_px(420, s);
        out->snackbar_rect = (settings_rect_t){
            out->content_area.x + (out->content_area.w - sb_w) / 2,
            h - sb_h - gui_dp_to_px(14, s),
            sb_w,
            sb_h
        };
    }
}

settings_hit_result_t settings_layout_hit_test(const settings_model_t *m,
                                               const settings_layout_t *lay,
                                               int32_t x,
                                               int32_t y)
{
    settings_hit_result_t none = { SETTINGS_HIT_NONE, -1 };
    if (!m || !lay) return none;

    if (m->confirm != SETTINGS_CONFIRM_NONE) {
        if (rect_contains(lay->dialog_ok, x, y)) {
            return (settings_hit_result_t){ SETTINGS_HIT_CONFIRM_OK, 0 };
        }
        if (rect_contains(lay->dialog_cancel, x, y)) {
            return (settings_hit_result_t){ SETTINGS_HIT_CONFIRM_CANCEL, 0 };
        }
        return none;
    }

    for (int i = 0; i < (int)SETTINGS_SEC_COUNT; i++) {
        if (rect_contains(lay->nav_items[i], x, y)) {
            return (settings_hit_result_t){ SETTINGS_HIT_NAV, i };
        }
    }

    switch (m->section) {
    case SETTINGS_SEC_APPEARANCE:
        for (int i = 0; i < 4; i++) {
            if (rect_contains(lay->seed_chips[i], x, y)) {
                return (settings_hit_result_t){ SETTINGS_HIT_SEED, i };
            }
        }
        if (rect_contains(lay->dark_toggle, x, y)) {
            return (settings_hit_result_t){ SETTINGS_HIT_DARK_TOGGLE, 0 };
        }
        for (int i = 0; i < 3; i++) {
            if (rect_contains(lay->focus_chips[i], x, y)) {
                return (settings_hit_result_t){ SETTINGS_HIT_FOCUS_RING, i };
            }
        }
        for (size_t i = 0; i < lay->wp_row_count; i++) {
            if (rect_contains(lay->wp_rows[i], x, y)) {
                return (settings_hit_result_t){ SETTINGS_HIT_WALLPAPER, (int32_t)i };
            }
        }
        break;
    case SETTINGS_SEC_DISPLAY:
        for (int i = 0; i < 4; i++) {
            if (rect_contains(lay->scale_chips[i], x, y)) {
                return (settings_hit_result_t){ SETTINGS_HIT_SCALE, i };
            }
        }
        if (rect_contains(lay->tty_sync_toggle, x, y)) {
            return (settings_hit_result_t){ SETTINGS_HIT_TTY_SYNC, 0 };
        }
        for (size_t i = 0; i < lay->res_row_count; i++) {
            if (rect_contains(lay->res_rows[i], x, y)) {
                return (settings_hit_result_t){ SETTINGS_HIT_RES_MODE, (int32_t)i };
            }
        }
        break;
    case SETTINGS_SEC_SERVICES:
        if (rect_contains(lay->ssh_toggle, x, y)) {
            return (settings_hit_result_t){ SETTINGS_HIT_SSH_TOGGLE, 0 };
        }
        if (rect_contains(lay->refresh_btn, x, y)) {
            return (settings_hit_result_t){ SETTINGS_HIT_REFRESH, 0 };
        }
        break;
    case SETTINGS_SEC_SYSTEM:
        if (rect_contains(lay->bugreport_btn, x, y)) {
            return (settings_hit_result_t){ SETTINGS_HIT_BUGREPORT, 0 };
        }
        if (rect_contains(lay->reboot_btn, x, y)) {
            return (settings_hit_result_t){ SETTINGS_HIT_REBOOT, 0 };
        }
        if (rect_contains(lay->poweroff_btn, x, y)) {
            return (settings_hit_result_t){ SETTINGS_HIT_POWEROFF, 0 };
        }
        break;
    default:
        break;
    }

    return none;
}
