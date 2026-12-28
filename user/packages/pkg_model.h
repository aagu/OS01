#ifndef OS01_PACKAGES_MODEL_H
#define OS01_PACKAGES_MODEL_H

#include "pkg_parse.h"
#include "pkg_proc.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PKG_LOG_MAX_LINES     512u
#define PKG_LOG_BUF_BYTES     (64u * 1024u)
#define PKG_SEARCH_MAX        64u
#define PKG_SNACKBAR_MAX      160u
#define PKG_SNACKBAR_TTL_MS   4000ULL

typedef enum {
    PKG_DIALOG_NONE = 0,
    PKG_DIALOG_CONFIRM_REMOVE,
    PKG_DIALOG_CONFIRM_ROLLBACK,
    PKG_DIALOG_CONFIRM_UPGRADE_ALL,
} pkg_dialog_kind_t;

typedef struct {
    uint32_t offset;
    uint16_t len;
    uint8_t is_stderr;
    uint8_t reserved;
} pkg_log_line_t;

typedef struct {
    char buf[PKG_LOG_BUF_BYTES];
    uint32_t write_pos;
    pkg_log_line_t lines[PKG_LOG_MAX_LINES];
    uint32_t head;
    uint32_t count;
} pkg_log_ring_t;

typedef struct {
    pkg_list_t list;
    uint16_t filtered[PKG_MAX_ITEMS];
    size_t filtered_count;

    pkg_filter_t filter;
    char search_text[PKG_SEARCH_MAX];
    bool search_focused;

    int32_t selected_idx;        /* Index into filtered[], -1 if none */
    int32_t list_scroll;
    char detail_pkg_name[PKG_NAME_MAX];
    pkg_file_list_t detail_files;
    int32_t detail_scroll;
    bool detail_loading;

    /* Running job state (mirrored from pkg_proc_t) */
    bool job_running;
    pkg_job_kind_t running_kind;
    char running_label[128];
    uint32_t anim_tick;

    /* Intent queued by model for main loop to spawn */
    bool has_pending_job;
    pkg_job_kind_t pending_kind;
    char pending_pkg[PKG_NAME_MAX];

    /* Confirmation dialog */
    pkg_dialog_kind_t dialog;
    char dialog_target[PKG_NAME_MAX];

    /* Log drawer */
    pkg_log_ring_t log;
    bool log_expanded;
    int32_t log_scroll;
    char last_status_line[128];

    /* Mobile view state: show detail sheet or log sheet */
    bool mobile_show_detail;

    /* Snackbar */
    char snackbar_text[PKG_SNACKBAR_MAX];
    uint64_t snackbar_until_ms;
    bool snackbar_is_error;

    /* Verify summary */
    pkg_verify_summary_t last_verify;
    bool has_verify_summary;

    bool dirty;
} pkg_model_t;

void pkg_log_ring_init(pkg_log_ring_t *r);
void pkg_log_ring_append(pkg_log_ring_t *r, const char *line, bool is_stderr);
uint32_t pkg_log_ring_count(const pkg_log_ring_t *r);
/* Copies line idx (0 = oldest retained, count-1 = newest) into dst. */
bool pkg_log_ring_get(const pkg_log_ring_t *r, uint32_t idx,
                      char *dst, size_t cap, bool *out_is_stderr);

void pkg_model_init(pkg_model_t *m);
void pkg_model_rebuild_filter(pkg_model_t *m);
const pkg_item_t *pkg_model_selected_item(const pkg_model_t *m);

void pkg_model_set_filter(pkg_model_t *m, pkg_filter_t f);
void pkg_model_search_key(pkg_model_t *m, uint32_t keycode, char ascii);
void pkg_model_select_row(pkg_model_t *m, int32_t row);

void pkg_model_request_job(pkg_model_t *m, pkg_job_kind_t kind, const char *pkg_name);
void pkg_model_open_dialog(pkg_model_t *m, pkg_dialog_kind_t dlg, const char *pkg_name);
void pkg_model_dialog_confirm(pkg_model_t *m);
void pkg_model_dialog_cancel(pkg_model_t *m);

void pkg_model_on_proc_started(pkg_model_t *m, pkg_job_kind_t kind, const char *label);
void pkg_model_on_proc_line(pkg_model_t *m, const char *line, bool is_stderr);
void pkg_model_on_proc_done(pkg_model_t *m, pkg_job_kind_t kind,
                            const char *target_pkg, int exit_code,
                            const char *stdout_buf, uint64_t now_ms);

void pkg_model_show_snackbar(pkg_model_t *m, const char *msg, bool is_error, uint64_t now_ms);
void pkg_model_tick_snackbar(pkg_model_t *m, uint64_t now_ms);

#endif
