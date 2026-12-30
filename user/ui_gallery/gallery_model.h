/* user/ui_gallery/gallery_model.h — Pure C11 state model for /bin/ui_gallery. */
#ifndef _UI_GALLERY_MODEL_H
#define _UI_GALLERY_MODEL_H

#include <stdbool.h>
#include <stdint.h>
#include <ui/ui.h>
#include <ui/widgets.h>

#define GALLERY_VLIST_COUNT 10000u
#define GALLERY_TF_CAP      128u

typedef struct gallery_model {
    int32_t              active_tab;      /* 0=Controls, 1=List, 2=Input, 3=Cards */
    int32_t              sub_tab;         /* 0..2 inside Virtual List tab */
    bool                 switch_notify;
    bool                 switch_compact;
    bool                 check_sync;
    bool                 check_telemetry;
    int32_t              radio_choice;    /* 0..2 */
    int32_t              slider_volume;   /* 0..100 */
    bool                 chip_filter_md3;
    bool                 chip_filter_utf8;
    bool                 chip_input_tag;

    char                 name_buf[GALLERY_TF_CAP];
    ui_textfield_state_t tf_name;
    char                 search_buf[GALLERY_TF_CAP];
    ui_textfield_state_t tf_search;
    bool                 tf_error;

    bool                 dialog_open;
    bool                 popover_open;
    int32_t              selected_vlist_row;
    int32_t              action_count;

    ui_seed_t            seed;
    bool                 dark;
    uint32_t             scale_pct;
} gallery_model_t;

void gallery_model_init(gallery_model_t *m);
void gallery_model_parse_args(gallery_model_t *m, int argc, char **argv);
void ui_gallery_build(ui_ctx_t *ctx, gallery_model_t *m);

#endif /* _UI_GALLERY_MODEL_H */
