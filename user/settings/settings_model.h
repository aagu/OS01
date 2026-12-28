/*
 * user/settings/settings_model.h — State machine & async job runner for /bin/settings (GUI-6G)
 */
#ifndef OS01_SETTINGS_MODEL_H
#define OS01_SETTINGS_MODEL_H

#include "desktop_config.h"
#include "settings_cli.h"
#include "sys_service.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SETTINGS_SNACKBAR_MAX   128u
#define SETTINGS_JOB_OUT_MAX    1024u
#define SETTINGS_SNACKBAR_MS    3000ull

typedef enum settings_confirm_kind {
    SETTINGS_CONFIRM_NONE     = 0,
    SETTINGS_CONFIRM_REBOOT   = 1,
    SETTINGS_CONFIRM_POWEROFF = 2
} settings_confirm_kind_t;

typedef enum settings_job_kind {
    SETTINGS_JOB_NONE = 0,
    SETTINGS_JOB_SETSCALE,
    SETTINGS_JOB_SETRES_LIST,
    SETTINGS_JOB_SETRES_APPLY,
    SETTINGS_JOB_BUGREPORT,
    SETTINGS_JOB_CUSTOM
} settings_job_kind_t;

typedef struct settings_async_job {
    bool                active;
    settings_job_kind_t kind;
    pid_t               pid;
    int                 pipe_fd;
    char                label[64];
    char                output[SETTINGS_JOB_OUT_MAX];
    size_t              output_len;
    int                 last_exit_code;
    bool                last_failed;
} settings_async_job_t;

typedef struct settings_model {
    settings_section_t      section;
    desktop_config_t        cfg;
    char                    config_path[SETTINGS_PATH_MAX];

    /* System & service snapshots */
    sys_info_snapshot_t     sysinfo;
    sys_ssh_status_t        ssh;
    sys_mount_entry_t       mounts[SYS_SVC_MAX_MOUNTS];
    size_t                  mount_count;
    char                    wallpapers[SYS_SVC_MAX_WALLPAPERS][SYS_SVC_PATH_MAX];
    size_t                  wallpaper_count;
    sys_display_modes_t     display_modes;

    /* Pending WM scale push (consumed by settings_main.c) */
    bool                    pending_wm_scale;
    uint32_t                pending_wm_scale_pct;

    /* Confirmation dialog (reboot / poweroff) */
    settings_confirm_kind_t confirm;

    /* Async subprocess runner */
    settings_async_job_t    job;

    /* Snackbar notification */
    char                    snackbar[SETTINGS_SNACKBAR_MAX];
    bool                    snackbar_visible;
    uint64_t                snackbar_expire_ms;

    bool                    dirty;
} settings_model_t;

void settings_model_init(settings_model_t *m, const settings_cli_config_t *cli);
void settings_model_shutdown(settings_model_t *m);

void settings_model_refresh_system(settings_model_t *m,
                                   const char *proc_root,
                                   const char *wallpaper_dir);

void settings_model_set_section(settings_model_t *m, settings_section_t sec);
void settings_model_show_snackbar(settings_model_t *m, const char *text, uint64_t now_ms);
void settings_model_tick(settings_model_t *m, uint64_t now_ms);

/* Appearance actions */
int settings_model_set_seed(settings_model_t *m, uint32_t seed, uint64_t now_ms);
int settings_model_toggle_dark(settings_model_t *m, uint64_t now_ms);
int settings_model_set_focus_ring(settings_model_t *m, uint8_t dp, uint64_t now_ms);
int settings_model_select_wallpaper(settings_model_t *m, const char *path, uint64_t now_ms);

/* Display & Scale actions */
int settings_model_set_scale(settings_model_t *m, uint32_t scale_pct, uint64_t now_ms);
int settings_model_toggle_tty_sync(settings_model_t *m, uint64_t now_ms);
int settings_model_apply_resolution(settings_model_t *m, uint32_t w, uint32_t h, uint64_t now_ms);
int settings_model_probe_resolutions(settings_model_t *m, uint64_t now_ms);

/* Services & System actions */
int settings_model_toggle_ssh(settings_model_t *m, const char *dropbear_bin, uint64_t now_ms);
int settings_model_run_bugreport(settings_model_t *m, uint64_t now_ms);
void settings_model_request_confirm(settings_model_t *m, settings_confirm_kind_t kind);
void settings_model_cancel_confirm(settings_model_t *m);
int settings_model_accept_confirm(settings_model_t *m, uint64_t now_ms);

/* Generic async command runner (also directly testable in hosttests) */
int settings_model_start_job(settings_model_t *m,
                             settings_job_kind_t kind,
                             const char *label,
                             char *const argv[],
                             uint64_t now_ms);
bool settings_model_poll_job(settings_model_t *m, uint64_t now_ms);

#ifdef __cplusplus
}
#endif

#endif /* OS01_SETTINGS_MODEL_H */
