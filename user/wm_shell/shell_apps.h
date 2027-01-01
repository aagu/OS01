#ifndef OS01_WM_SHELL_APPS_H
#define OS01_WM_SHELL_APPS_H

#include "app_catalog.h"
#include "gfx_icon.h"
#include "gfx_tokens.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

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
