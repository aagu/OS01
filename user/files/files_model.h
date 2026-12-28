/*
 * user/files/files_model.h — Pure state machine for /bin/files (GUI-6F)
 */
#ifndef OS01_FILES_MODEL_H
#define OS01_FILES_MODEL_H

#include "files_fs.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FILES_HISTORY_MAX    32u
#define FILES_INPUT_MAX      128u
#define FILES_SNACKBAR_MAX   160u
#define FILES_PLACES_COUNT   4u

/* Linux evdev physical keycodes (aligned with user/wm_shell/shell_state.h). */
#define FILES_KEY_ESC        1u
#define FILES_KEY_BACKSPACE  14u
#define FILES_KEY_TAB        15u
#define FILES_KEY_ENTER      28u
#define FILES_KEY_T          20u
#define FILES_KEY_H          35u
#define FILES_KEY_X          45u
#define FILES_KEY_C          46u
#define FILES_KEY_V          47u
#define FILES_KEY_N          49u
#define FILES_KEY_F2         60u
#define FILES_KEY_UP         103u
#define FILES_KEY_PAGEUP     104u
#define FILES_KEY_DOWN       108u
#define FILES_KEY_PAGEDOWN   109u
#define FILES_KEY_DELETE     111u

/* Modifier bits (aligned with libgui/include/gui/gui_input.h). */
#define FILES_MOD_SHIFT_MASK ((1u << 0) | (1u << 1))
#define FILES_MOD_CTRL_MASK  ((1u << 2) | (1u << 3))
#define FILES_MOD_ALT_MASK   ((1u << 4) | (1u << 5))

typedef enum {
    FILES_SORT_NAME = 0,
    FILES_SORT_SIZE,
    FILES_SORT_KIND,
} files_sort_mode_t;

typedef enum {
    FILES_CLIP_NONE = 0,
    FILES_CLIP_COPY,
    FILES_CLIP_CUT,
} files_clip_mode_t;

typedef enum {
    FILES_DIALOG_NONE = 0,
    FILES_DIALOG_MKDIR,
    FILES_DIALOG_RENAME,
    FILES_DIALOG_DELETE,
} files_dialog_kind_t;

typedef struct files_place {
    const char *label;
    const char *path;
} files_place_t;

typedef struct files_model {
    char              cwd[FILES_PATH_MAX];
    char              history[FILES_HISTORY_MAX][FILES_PATH_MAX];
    uint32_t          hist_count;
    uint32_t          hist_pos;

    files_entry_t     entries[FILES_MAX_ENTRIES];
    size_t            entry_count;
    uint32_t          visible_idx[FILES_MAX_ENTRIES];
    size_t            visible_count;

    files_mount_t     mounts[FILES_MAX_MOUNTS];
    size_t            mount_count;

    int32_t           selected;
    int32_t           scroll_row;
    int32_t           visible_rows;
    bool              show_hidden;
    files_sort_mode_t sort_mode;
    bool              sort_desc;

    /* Single-line ASCII search input */
    char              search_query[FILES_INPUT_MAX];
    bool              search_focused;

    /* Compact/Mobile collapsible places drawer */
    bool              places_drawer_open;

    /* Internal file copy/cut clipboard */
    files_clip_mode_t clip_mode;
    char              clip_src_path[FILES_PATH_MAX];
    char              clip_src_name[FILES_NAME_MAX];

    /* Modal dialog (mkdir / rename / delete) */
    files_dialog_kind_t dialog_kind;
    char                dialog_input[FILES_INPUT_MAX];
    char                dialog_target[FILES_NAME_MAX];

    /* Read-only preview / metadata panel */
    bool              preview_open;
    files_entry_t     preview_entry;
    files_preview_t   preview;

    /* Snackbar */
    char              snackbar_msg[FILES_SNACKBAR_MAX];
    bool              snackbar_visible;
    uint64_t          snackbar_expire_ms;

    /* Side-effect intents consumed by files_main.c */
    bool              want_wm_clip_copy;
    char              wm_clip_text[FILES_PATH_MAX];
    bool              want_open_terminal;
    bool              dirty;
} files_model_t;

extern const files_place_t g_files_places[FILES_PLACES_COUNT];

void files_model_init(files_model_t *m, const char *start_dir);
int  files_model_open_dir(files_model_t *m, const char *dir_path, bool push_history);
int  files_model_refresh(files_model_t *m);
void files_model_refresh_mounts(files_model_t *m);
void files_model_rebuild_view(files_model_t *m);

bool files_model_go_back(files_model_t *m);
bool files_model_go_up(files_model_t *m);

const files_entry_t *files_model_selected_entry(const files_model_t *m);
void files_model_select(files_model_t *m, int32_t vis_idx);
void files_model_ensure_visible(files_model_t *m);
void files_model_activate_selected(files_model_t *m, uint64_t now_ms);

void files_model_open_dialog(files_model_t *m, files_dialog_kind_t kind);
void files_model_close_dialog(files_model_t *m);
int  files_model_confirm_dialog(files_model_t *m, uint64_t now_ms);

void files_model_stage_clipboard(files_model_t *m, files_clip_mode_t mode, uint64_t now_ms);
int  files_model_paste(files_model_t *m, uint64_t now_ms);
void files_model_request_copy_path(files_model_t *m, uint64_t now_ms);
void files_model_request_open_terminal(files_model_t *m);
bool files_model_cwd_under(const char *cwd, const char *mountpoint);
int  files_model_unmount(files_model_t *m, size_t mount_idx, uint64_t now_ms);

void files_model_show_snackbar(files_model_t *m, const char *msg, uint64_t now_ms);
void files_model_tick(files_model_t *m, uint64_t now_ms);

/* Keyboard dispatcher (returns true if state changed). */
bool files_model_handle_key(files_model_t *m, uint32_t keycode,
                            uint32_t modifiers, uint32_t codepoint,
                            bool pressed, uint64_t now_ms);

#ifdef __cplusplus
}
#endif

#endif /* OS01_FILES_MODEL_H */
