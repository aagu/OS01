/*
 * user/files/files_layout.h — Pure-integer 3-form-factor layout for /bin/files (GUI-6F)
 */
#ifndef OS01_FILES_LAYOUT_H
#define OS01_FILES_LAYOUT_H

#include "files_model.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    FILES_FF_WIDE = 0,    /* win_dp >= 600 */
    FILES_FF_COMPACT = 1, /* 420 <= win_dp < 600 */
    FILES_FF_MOBILE = 2,  /* win_dp < 420 */
} files_form_factor_t;

typedef struct files_rect {
    int32_t x, y, w, h;
} files_rect_t;

typedef struct files_layout {
    files_form_factor_t ff;
    int32_t             win_w;
    int32_t             win_h;
    uint32_t            scale_pct;

    files_rect_t        toolbar;
    files_rect_t        btn_back;
    files_rect_t        btn_up;
    files_rect_t        btn_places; /* Compact/Mobile drawer toggle */
    files_rect_t        btn_refresh;
    files_rect_t        btn_mkdir;
    files_rect_t        btn_terminal;
    files_rect_t        search_bar;

    files_rect_t        sidebar;
    files_rect_t        place_rects[FILES_PLACES_COUNT];
    files_rect_t        mount_rects[FILES_MAX_MOUNTS];
    files_rect_t        unmount_rects[FILES_MAX_MOUNTS];
    size_t              mount_rect_count;

    files_rect_t        list_header;
    files_rect_t        list_body;
    int32_t             row_h;
    int32_t             visible_rows;

    files_rect_t        preview_panel;
    files_rect_t        preview_close;

    files_rect_t        status_bar;
    files_rect_t        btn_copy_path;
    files_rect_t        btn_paste;
    files_rect_t        btn_delete;

    files_rect_t        dialog_box;
    files_rect_t        dialog_input;
    files_rect_t        dialog_cancel;
    files_rect_t        dialog_confirm;

    files_rect_t        snackbar;
} files_layout_t;

static inline int32_t files_dp(int32_t dp, uint32_t scale_pct)
{
    return (dp * (int32_t)scale_pct + 50) / 100;
}

static inline int files_rect_hit(files_rect_t r, int32_t px, int32_t py)
{
    return r.w > 0 && r.h > 0 && px >= r.x && py >= r.y && px < r.x + r.w && py < r.y + r.h;
}

files_form_factor_t files_layout_classify(int32_t win_w_px, uint32_t scale_pct);
void files_layout_compute(const files_model_t *m, int32_t win_w_px, int32_t win_h_px,
                          uint32_t scale_pct, files_layout_t *out);

#ifdef __cplusplus
}
#endif

#endif /* OS01_FILES_LAYOUT_H */
