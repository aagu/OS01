/*
 * user/settings/settings_layout.h — 3-form-factor pure-integer layout for /bin/settings (GUI-6G)
 */
#ifndef OS01_SETTINGS_LAYOUT_H
#define OS01_SETTINGS_LAYOUT_H

#include "settings_model.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum settings_form_factor {
    SETTINGS_FORM_WIDE    = 0, /* logical_w >= 600 dp */
    SETTINGS_FORM_COMPACT = 1, /* 420 <= logical_w < 600 dp */
    SETTINGS_FORM_MOBILE  = 2  /* logical_w < 420 dp (>=44 dp touch targets) */
} settings_form_factor_t;

typedef struct settings_rect {
    int32_t x;
    int32_t y;
    int32_t w;
    int32_t h;
} settings_rect_t;

typedef enum settings_hit_kind {
    SETTINGS_HIT_NONE = 0,
    SETTINGS_HIT_NAV,
    SETTINGS_HIT_SEED,
    SETTINGS_HIT_DARK_TOGGLE,
    SETTINGS_HIT_FOCUS_RING,
    SETTINGS_HIT_WALLPAPER,
    SETTINGS_HIT_SCALE,
    SETTINGS_HIT_TTY_SYNC,
    SETTINGS_HIT_RES_MODE,
    SETTINGS_HIT_SSH_TOGGLE,
    SETTINGS_HIT_REFRESH,
    SETTINGS_HIT_BUGREPORT,
    SETTINGS_HIT_REBOOT,
    SETTINGS_HIT_POWEROFF,
    SETTINGS_HIT_CONFIRM_OK,
    SETTINGS_HIT_CONFIRM_CANCEL
} settings_hit_kind_t;

typedef struct settings_hit_result {
    settings_hit_kind_t kind;
    int32_t             index;
} settings_hit_result_t;

typedef struct settings_layout {
    uint32_t               width;
    uint32_t               height;
    uint32_t               scale_pct;
    settings_form_factor_t form;

    settings_rect_t        nav_area;
    settings_rect_t        nav_items[SETTINGS_SEC_COUNT];
    settings_rect_t        content_area;

    /* Section 0: Appearance */
    settings_rect_t        seed_chips[4];
    settings_rect_t        dark_toggle;
    settings_rect_t        focus_chips[3];
    settings_rect_t        wp_rows[6];
    size_t                 wp_row_count;

    /* Section 1: Display & Scale */
    settings_rect_t        scale_chips[4];
    settings_rect_t        tty_sync_toggle;
    settings_rect_t        res_rows[6];
    size_t                 res_row_count;

    /* Section 2: Network & Services */
    settings_rect_t        ssh_toggle;
    settings_rect_t        refresh_btn;

    /* Section 3: System & About */
    settings_rect_t        bugreport_btn;
    settings_rect_t        reboot_btn;
    settings_rect_t        poweroff_btn;

    /* Confirmation dialog */
    settings_rect_t        dialog_box;
    settings_rect_t        dialog_ok;
    settings_rect_t        dialog_cancel;

    /* Snackbar */
    settings_rect_t        snackbar_rect;
} settings_layout_t;

settings_form_factor_t settings_layout_derive_form(uint32_t width_px, uint32_t scale_pct);
void settings_layout_compute(const settings_model_t *m,
                             uint32_t width_px,
                             uint32_t height_px,
                             uint32_t scale_pct,
                             settings_layout_t *out);
settings_hit_result_t settings_layout_hit_test(const settings_model_t *m,
                                               const settings_layout_t *lay,
                                               int32_t x,
                                               int32_t y);

#ifdef __cplusplus
}
#endif

#endif /* OS01_SETTINGS_LAYOUT_H */
