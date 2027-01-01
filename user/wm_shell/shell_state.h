#ifndef OS01_WM_SHELL_STATE_H
#define OS01_WM_SHELL_STATE_H

#include "app_catalog.h"
#include "gfx_tokens.h"
#include <ui/theme.h>
#include "shell_layout.h"
#include "wm/wm_proto_wire_gen.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SHELL_MAX_INTENTS        16u
#define SHELL_MAX_NOTIFICATIONS  4u
#define SHELL_SEARCH_MAX         48u
#define SHELL_SNACKBAR_MAX       96u
#define SHELL_POWER_CONFIRM_MS   3000ull
#define SHELL_SNACKBAR_TTL_MS    3000ull
#define SHELL_LAUNCHER_MAX_ITEMS 128u
#define SHELL_ROLE_FILTER_MAX    32u

/* Key constants matching OS01 / Linux input-event-codes (subset used by shell). */
#define SHELL_KEY_ESC        1u
#define SHELL_KEY_BACKSPACE  14u
#define SHELL_KEY_TAB        15u
#define SHELL_KEY_ENTER      28u
#define SHELL_KEY_UP         103u
#define SHELL_KEY_LEFT       105u
#define SHELL_KEY_RIGHT      106u
#define SHELL_KEY_DOWN       108u

typedef enum {
    SHELL_INTENT_NONE = 0,
    SHELL_INTENT_REBUILD_CHROME,
    SHELL_INTENT_SYNC_MOBILE_HOME,
    SHELL_INTENT_SWITCH_OVERLAY,
    SHELL_INTENT_WM_WINDOW_ACTION,
    SHELL_INTENT_WM_SET_CONFIG,
    SHELL_INTENT_LAUNCH_APP,
    SHELL_INTENT_POWEROFF,
    SHELL_INTENT_TOGGLE_SSH,
    SHELL_INTENT_REFRESH_SERVICES
} shell_intent_kind_t;

typedef struct {
    shell_intent_kind_t kind;
    shell_overlay_kind_t overlay_kind;
    uint32_t target_handle;
    wm_shell_action_t wm_action;
    wm_req_shell_set_config_t wm_cfg;
    char app_id[WM_APP_ID_MAX];
} shell_intent_t;

typedef struct {
    shell_intent_t items[SHELL_MAX_INTENTS];
    uint32_t count;
} shell_intent_queue_t;

typedef struct {
    char title[48];
    char body[80];
} shell_notif_t;

typedef struct {
    /* Connection & authority */
    bool connected;
    bool privileged;

    /* Screen, form factor & theme */
    uint32_t screen_w;
    uint32_t screen_h;
    uint32_t scale_pct;
    shell_form_factor_t form_factor;
    gfx_seed_t seed;
    bool dark_mode;
    bool high_contrast;
    shell_chrome_layout_t chrome_layout;

    /* Single source of truth mirrored from WM_EVT_SHELL_WINDOW_LIST */
    uint32_t list_generation;
    uint32_t window_count;
    uint32_t visible_normal_count;
    uint32_t focused_handle;
    bool compact_split;
    bool show_desktop_hidden;
    wm_shell_window_info_v2_t windows[WM_SHELL_MAX_WINDOWS];

    /* Application catalog (borrowed from bridge; not owned) */
    app_catalog_t *catalog;
    const app_entry_t *launcher_items[SHELL_LAUNCHER_MAX_ITEMS];
    size_t launcher_item_count;

    /* Active overlay & sub-state */
    shell_overlay_kind_t active_overlay;
    shell_surface_spec_t overlay_spec;
    char search_query[SHELL_SEARCH_MAX];
    char launcher_role_filter[SHELL_ROLE_FILTER_MAX];
    uint32_t launcher_page;
    int32_t launcher_focus_idx;
    bool power_confirm_pending;
    uint64_t power_confirm_deadline_ms;

    /* Control Center session state */
    bool wifi_enabled;
    bool ssh_enabled;
    bool usb_mounted;
    int32_t brightness_pct; /* 20..100, default 88 */
    int32_t volume_pct;     /* 0..100, default 65 */
    shell_notif_t notifs[SHELL_MAX_NOTIFICATIONS];
    uint32_t notif_count;

    /* Mobile widget telemetry (updated from /proc or deterministic 0 on host) */
    int32_t cpu_permille;
    int32_t mem_permille;
    char clock_hhmm[8];

    /* Transient snackbar (zero extra surface) */
    char snackbar_text[SHELL_SNACKBAR_MAX];
    bool snackbar_visible;
    uint64_t snackbar_expire_ms;

    /* Dirty surface bitmask (bit = shell_surface_slot_t) */
    uint32_t dirty_mask;

    /* Non-reentrant intent queue */
    shell_intent_queue_t intents;
} shell_state_t;

/* Initializes shell state with screen geometry, theme options, and privilege flag. */
void shell_state_init(shell_state_t *st, uint32_t screen_w, uint32_t screen_h,
                      uint32_t scale_pct, gfx_seed_t seed, bool dark_mode,
                      bool high_contrast, bool privileged);

/* Marks one or all surfaces dirty. */
void shell_state_mark_dirty(shell_state_t *st, shell_surface_slot_t slot);
void shell_state_mark_all_dirty(shell_state_t *st);

/* Updates clock string ("HH:MM") and telemetry; marks affected surfaces dirty if changed. */
void shell_state_set_clock(shell_state_t *st, const char *hhmm);
void shell_state_set_telemetry(shell_state_t *st, int32_t cpu_permille,
                               int32_t mem_permille, bool ssh_up, bool usb_up);

/* Shows a transient snackbar (and appends to Control Center 4-item notification ring). */
void shell_state_show_snackbar(shell_state_t *st, const char *msg, uint64_t now_ms);

/* Advances timers (snackbar expiry, 3s power confirm timeout). */
void shell_state_tick(shell_state_t *st, uint64_t now_ms);

/* Binds the borrowed application catalog and rebuilds Launcher results/layout. */
void shell_state_set_catalog(shell_state_t *st, app_catalog_t *catalog);

/* Recomputes Launcher results and clamps focus/page indices. */
void shell_state_rebuild_launcher(shell_state_t *st);

/* Applies a WM_EVT_SHELL_WINDOW_LIST_V2 snapshot as single source of truth. */
void shell_state_apply_window_list_v2(shell_state_t *st,
                                      const wm_evt_shell_window_list_v2_t *hdr,
                                      const wm_shell_window_info_v2_t *wins,
                                      uint32_t count);

/* Legacy v1 snapshot conversion: clears all application IDs. */
void shell_state_apply_window_list(shell_state_t *st,
                                   const wm_evt_shell_window_list_t *hdr,
                                   const wm_shell_window_info_t *wins,
                                   uint32_t count);

/* Handles WM_EVT_SHELL_HOTKEY (Super+Space / Super+Tab). */
void shell_state_handle_hotkey(shell_state_t *st, uint32_t hotkey_id, uint64_t now_ms);

/* Handles WM_EVT_DISMISS on the active overlay. */
void shell_state_handle_dismiss(shell_state_t *st);

/* Handles OOM / budget rejection when opening an overlay. */
void shell_state_notify_overlay_oom(shell_state_t *st, uint64_t now_ms);

/* Handles pointer click (button down) inside a specific shell surface slot. */
void shell_state_handle_click(shell_state_t *st, shell_surface_slot_t slot,
                              int32_t px, int32_t py, uint64_t now_ms);

/* Handles key press while an overlay or bar has keyboard focus. */
void shell_state_handle_key(shell_state_t *st, uint32_t keycode, uint32_t ascii,
                            bool pressed, uint64_t now_ms);

/* Consumes all pending intents into caller buffer and clears the queue. */
uint32_t shell_state_drain_intents(shell_state_t *st, shell_intent_t *out, uint32_t max_out);

/* Helper: counts running NORMAL windows matching an app id. */
uint32_t shell_state_count_app_windows(const shell_state_t *st, const char *id);

/* Shared geometry helpers (used identically by state hit-testing and render). */
shell_launcher_grid_t shell_geom_launcher_grid(const shell_state_t *st, size_t item_count);
shell_rect_t shell_geom_launcher_cell(const shell_launcher_grid_t *g, size_t idx);
shell_rect_t shell_geom_mobile_settings_btn(const shell_state_t *st);
shell_rect_t shell_geom_control_slider_brightness(const shell_state_t *st);
shell_rect_t shell_geom_control_slider_volume(const shell_state_t *st);
shell_rect_t shell_geom_control_scale_segmented(const shell_state_t *st);

/* Applies external desktop configuration (scale/seed/dark) into shell state. */
void shell_state_apply_external_config(shell_state_t *st,
                                       uint32_t scale_pct,
                                       gfx_seed_t seed,
                                       bool dark_mode);

#endif /* OS01_WM_SHELL_STATE_H */
