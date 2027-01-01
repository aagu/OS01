#ifndef OS01_WM_SHELL_APPS_H
#define OS01_WM_SHELL_APPS_H

#include "app_catalog.h"
#include "gfx_icon.h"
#include "gfx_tokens.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

typedef enum {
    SHELL_APP_TERMINAL = 0,
    SHELL_APP_MONITOR  = 1,
    SHELL_APP_FILES    = 2,
    SHELL_APP_PACKAGES = 3,
    SHELL_APP_SETTINGS = 4,
    SHELL_APP_EDITOR   = 5,
    SHELL_APP_COUNT    = 6,
    SHELL_APP_UNKNOWN  = 255
} shell_app_id_t;

#define SHELL_PIN_DESKTOP (1u << 0)
#define SHELL_PIN_COMPACT (1u << 1)
#define SHELL_PIN_MOBILE  (1u << 2)

typedef struct {
    shell_app_id_t id;
    const char *label;
    const char *alias1;
    const char *alias2;
    const char *exec_path;
    gfx_icon_id_t icon;
    uint32_t pin_mask;
} shell_app_desc_t;

extern const shell_app_desc_t g_shell_apps[SHELL_APP_COUNT];

/* Returns app descriptor or NULL if id is out of range. */
const shell_app_desc_t *shell_app_get(shell_app_id_t id);

/* Maps a WM window title to a known app id (case-insensitive substring match).
 * Returns SHELL_APP_UNKNOWN if no catalog entry matches. */
shell_app_id_t shell_app_match_title(const char *title);

/* Filters catalog entries by case-insensitive substring match on label/aliases.
 * Empty query returns all SHELL_APP_COUNT apps in catalog order. */
size_t shell_app_filter(const char *query, shell_app_id_t *out_ids, size_t max_ids);

/* Collects pinned apps for a given SHELL_PIN_* mask. */
size_t shell_app_pinned(uint32_t pin_bit, shell_app_id_t *out_ids, size_t max_ids);

/* Checks whether the app's binary exists and is executable (X_OK). */
bool shell_app_exists(shell_app_id_t id);

/* Spawns an independent app process cleanly (closes fd >= 3, unsets WM_SHELL_FD,
 * passes WM_SOCKET and OS01_SCALE). Returns 0 on success, -1 on error (ENOENT if
 * binary is missing). */
int shell_app_launch(shell_app_id_t id, const char *wm_socket, uint32_t scale_pct,
                     pid_t *out_pid);

/* Same as shell_app_launch(), additionally propagating M3 theme env vars
 * (OS01_THEME_SEED / OS01_THEME_DARK) to the child process. */
int shell_app_launch_themed(shell_app_id_t id, const char *wm_socket,
                            uint32_t scale_pct, gfx_seed_t seed, int dark,
                            pid_t *out_pid);

/* Launches an installed catalog entry by ID with its descriptor argv.
 * Revalidates the executable at launch time (ENOENT when missing, EACCES
 * when non-regular or lacking execute bits). Returns 0 on successful fork. */
int shell_launch_entry(const app_catalog_t *catalog, const char *id,
                       const char *wm_socket, uint32_t scale_pct,
                       gfx_seed_t seed, int dark, pid_t *out_pid);

/* Spawns /bin/poweroff cleanly (no privileged fd leakage). */
int shell_app_poweroff(void);

/* Non-blocking waitpid(-1, ..., WNOHANG) loop; returns count of reaped children.
 * Sets *app_exit_127 when a tracked application child exited with status 127. */
int shell_apps_reap_children(bool *app_exit_127);

#endif /* OS01_WM_SHELL_APPS_H */
