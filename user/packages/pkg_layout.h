#ifndef OS01_PACKAGES_LAYOUT_H
#define OS01_PACKAGES_LAYOUT_H

#include "pkg_parse.h"

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    PKG_FORM_MOBILE = 0,  /* < 420 dp */
    PKG_FORM_COMPACT,     /* 420..599 dp */
    PKG_FORM_WIDE,        /* >= 600 dp */
} pkg_form_factor_t;

typedef struct {
    int32_t x;
    int32_t y;
    int32_t w;
    int32_t h;
} pkg_rect_t;

typedef enum {
    PKG_HIT_NONE = 0,
    PKG_HIT_BTN_UPDATE,
    PKG_HIT_BTN_UPGRADE_ALL,
    PKG_HIT_BTN_VERIFY,
    PKG_HIT_BTN_ROLLBACK,
    PKG_HIT_SEARCH_BAR,
    PKG_HIT_FILTER_ALL,
    PKG_HIT_FILTER_INSTALLED,
    PKG_HIT_FILTER_UPGRADABLE,
    PKG_HIT_FILTER_AVAILABLE,
    PKG_HIT_LIST_ROW,
    PKG_HIT_DETAIL_PRIMARY,
    PKG_HIT_DETAIL_SECONDARY,
    PKG_HIT_MOBILE_BACK,
    PKG_HIT_LOG_TOGGLE,
    PKG_HIT_DIALOG_CONFIRM,
    PKG_HIT_DIALOG_CANCEL,
} pkg_hit_kind_t;

typedef struct {
    pkg_hit_kind_t kind;
    int32_t index;
} pkg_hit_result_t;

typedef struct {
    uint32_t phys_w;
    uint32_t phys_h;
    uint32_t scale_pct;
    int32_t logical_w;
    int32_t logical_h;
    pkg_form_factor_t form;

    pkg_rect_t toolbar_rect;
    pkg_rect_t btn_update;
    pkg_rect_t btn_upgrade_all;
    pkg_rect_t btn_verify;
    pkg_rect_t btn_rollback;

    pkg_rect_t search_rect;
    pkg_rect_t filter_rects[PKG_FILTER_COUNT];
    pkg_rect_t progress_rect;

    pkg_rect_t list_rect;
    pkg_rect_t detail_rect;
    pkg_rect_t detail_btn_primary;
    pkg_rect_t detail_btn_secondary;
    pkg_rect_t mobile_back_btn;

    pkg_rect_t log_bar_rect;
    pkg_rect_t log_toggle_btn;
    pkg_rect_t log_body_rect;

    pkg_rect_t dialog_rect;
    pkg_rect_t dialog_confirm_btn;
    pkg_rect_t dialog_cancel_btn;

    pkg_rect_t snackbar_rect;

    int32_t row_h;
    int32_t visible_rows;
    bool show_detail_pane;
    bool log_expanded;
} pkg_layout_t;

int32_t pkg_dp(int32_t dp, uint32_t scale_pct);
pkg_form_factor_t pkg_classify_form(int32_t logical_w);
void pkg_layout_compute(pkg_layout_t *out, uint32_t phys_w, uint32_t phys_h,
                        uint32_t scale_pct, bool log_expanded,
                        bool mobile_show_detail);
pkg_hit_result_t pkg_layout_hit_test(const pkg_layout_t *l, int32_t px, int32_t py,
                                     bool dialog_open, int32_t list_scroll,
                                     int32_t filtered_count);

#endif
