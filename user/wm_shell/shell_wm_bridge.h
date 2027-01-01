#ifndef OS01_WM_SHELL_BRIDGE_H
#define OS01_WM_SHELL_BRIDGE_H

#include "app_catalog.h"
#include "desktop_config.h"
#include "shell_cli.h"
#include "shell_layout.h"
#include "shell_state.h"
#include "wm/wm.h"

#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

typedef struct {
    wm_client_t *client;
    wm_surface_t *surfaces[SHELL_SURFACE_COUNT];
    uint32_t surf_w[SHELL_SURFACE_COUNT];
    uint32_t surf_h[SHELL_SURFACE_COUNT];

    shell_state_t state;
    app_catalog_t *catalog;
    shell_budget_t budget;
    shell_cli_config_t cfg;
    char resolved_socket[SHELL_SOCKET_MAX];

    /* Wallpaper child process management */
    pid_t wallpaper_pid;
    int wallpaper_pipe_w;

    /* Desktop config live sync (GUI-6G) */
    desktop_config_watch_t cfg_watch;
    desktop_config_t last_desktop_cfg;

    /* Probe change tracking */
    uint64_t probe_seq;
    bool disconnected;
} shell_wm_bridge_t;

/* Connects to WM (privileged fd via wm_connect_fd, or degraded wm_connect),
 * initializes shell_state + 16 MiB budget, creates initial chrome surfaces,
 * and optionally starts /bin/wm_wallpaper. Returns 0 on success, -1 on failure. */
int shell_wm_bridge_init(shell_wm_bridge_t *br,
                         const shell_cli_config_t *cfg,
                         int privileged_fd,
                         const char *resolved_socket,
                         uint32_t initial_scale_pct,
                         uint64_t budget_max_bytes);

/* Shuts down all surfaces, wallpaper child, and WM connection cleanly. */
void shell_wm_bridge_shutdown(shell_wm_bridge_t *br);

/* Processes non-reentrant pending intents, renders dirty surfaces, flushes TX,
 * and writes atomic --probe file if configured. Returns 0 or -1 on fatal disconnect. */
int shell_wm_bridge_step(shell_wm_bridge_t *br, uint64_t now_ms);

/* Refreshes wall-clock HH:MM and /proc telemetry on periodic timer ticks. */
void shell_wm_bridge_refresh_system(shell_wm_bridge_t *br, uint64_t now_ms);

/* Writes atomic KV probe file (when cfg.probe_explicit is set). */
void shell_wm_bridge_write_probe(shell_wm_bridge_t *br);

/* Polls /etc/os01-desktop.conf for external changes and pushes WM_REQ_SHELL_SET_CONFIG. */
bool shell_wm_bridge_poll_config(shell_wm_bridge_t *br, uint64_t now_ms);

#endif /* OS01_WM_SHELL_BRIDGE_H */
