#include "shell_wm_bridge.h"
#include "app_cli.h"
#include "app_catalog.h"
#include <ui/theme.h>
#include "sys_service.h"

#include "shell_apps.h"
#include "shell_render.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define SHELL_SURFACE_CONFIRM_TIMEOUT_MS 2000
#define SHELL_APPLICATIONS_DIR "/usr/share/applications"

static uint64_t monotonic_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0ull;
    }
    return (uint64_t)ts.tv_sec * 1000ull + (uint64_t)(ts.tv_nsec / 1000000l);
}

static int find_surface_slot(const shell_wm_bridge_t *br, const wm_surface_t *s)
{
    if (!br || !s) {
        return -1;
    }
    for (int i = 0; i < (int)SHELL_SURFACE_COUNT; i++) {
        if (br->surfaces[i] == s) {
            return i;
        }
    }
    return -1;
}

/* ── libwm callbacks (strictly non-reentrant: state + intents only) ── */

static void cb_on_pointer(wm_surface_t *surface, const wm_evt_pointer_t *ev, void *ud)
{
    shell_wm_bridge_t *br = (shell_wm_bridge_t *)ud;
    if (!br || !ev) {
        return;
    }
    int slot = find_surface_slot(br, surface);
    if (slot < 0) {
        return;
    }
    /* Trigger click on left-button press (bit 0 newly pressed) */
    uint8_t newly_pressed = (uint8_t)(ev->changed_buttons & ev->buttons);
    if ((newly_pressed & 1u) != 0u) {
        shell_state_handle_click(&br->state, (shell_surface_slot_t)slot,
                                 ev->x, ev->y, monotonic_ms());
    }
}

static void cb_on_key(wm_surface_t *surface, const wm_evt_key_t *ev, void *ud)
{
    shell_wm_bridge_t *br = (shell_wm_bridge_t *)ud;
    (void)surface;
    if (!br || !ev) {
        return;
    }
    bool pressed = (ev->action == WM_KEY_DOWN || ev->action == WM_KEY_REPEAT);
    shell_state_handle_key(&br->state, (uint32_t)ev->physical_key,
                           ev->codepoint, pressed, monotonic_ms());
}

static void cb_on_dismiss(wm_surface_t *surface, uint32_t reason, void *ud)
{
    shell_wm_bridge_t *br = (shell_wm_bridge_t *)ud;
    (void)reason;
    if (!br) {
        return;
    }
    if (surface == br->surfaces[SHELL_SURFACE_OVERLAY]) {
        shell_state_handle_dismiss(&br->state);
    }
}

static void cb_on_shell_window_list(wm_client_t *client,
                                    const wm_evt_shell_window_list_t *ev,
                                    const wm_shell_window_info_t *windows,
                                    void *ud)
{
    shell_wm_bridge_t *br = (shell_wm_bridge_t *)ud;
    (void)client;
    if (!br || !ev) {
        return;
    }
    /* Legacy v1 snapshot: converts with empty app IDs (clears stale IDs). */
    shell_state_apply_window_list(&br->state, ev, windows, ev->count);
}

static void cb_on_shell_window_list_v2(wm_client_t *client,
                                       const wm_evt_shell_window_list_v2_t *ev,
                                       const wm_shell_window_info_v2_t *windows,
                                       void *ud)
{
    shell_wm_bridge_t *br = (shell_wm_bridge_t *)ud;
    (void)client;
    if (!br || !ev) {
        return;
    }
    shell_state_apply_window_list_v2(&br->state, ev, windows, ev->count);
}

static void cb_on_shell_hotkey(wm_client_t *client,
                               const wm_evt_shell_hotkey_t *ev,
                               void *ud)
{
    shell_wm_bridge_t *br = (shell_wm_bridge_t *)ud;
    (void)client;
    if (!br || !ev) {
        return;
    }
    shell_state_handle_hotkey(&br->state, ev->hotkey, monotonic_ms());
}

static void cb_on_disconnect(wm_client_t *client, int err, void *ud)
{
    shell_wm_bridge_t *br = (shell_wm_bridge_t *)ud;
    (void)client;
    (void)err;
    if (!br) {
        return;
    }
    br->disconnected = true;
    br->state.connected = false;
}

/* ── Surface lifecycle helpers (called ONLY outside libwm callbacks) ── */

static void destroy_slot_confirmed(shell_wm_bridge_t *br, shell_surface_slot_t slot)
{
    if (!br || (uint32_t)slot >= (uint32_t)SHELL_SURFACE_COUNT) {
        return;
    }
    wm_surface_t *s = br->surfaces[slot];
    if (!s) {
        return;
    }
    br->surfaces[slot] = NULL;
    if (br->client && wm_client_is_connected(br->client)) {
        (void)wm_surface_destroy_confirmed(s, SHELL_SURFACE_CONFIRM_TIMEOUT_MS);
    } else {
        wm_surface_destroy(s);
    }
    shell_budget_release(&br->budget, br->surf_w[slot], br->surf_h[slot]);
    br->surf_w[slot] = 0u;
    br->surf_h[slot] = 0u;
}

static int create_slot_surface(shell_wm_bridge_t *br, shell_surface_slot_t slot,
                               const shell_surface_spec_t *spec)
{
    if (!br || !br->client || !spec || !spec->active) {
        return 0;
    }
    if (!shell_budget_try_reserve(&br->budget, spec->width, spec->height)) {
        errno = ENOMEM;
        return -1;
    }
    wm_surface_t *s = wm_surface_create_layer_ex(br->client, spec->width, spec->height,
                                                 &spec->params, spec->title);
    if (!s) {
        shell_budget_release(&br->budget, spec->width, spec->height);
        return -1;
    }
    if (spec->has_input_rect) {
        (void)wm_surface_set_input_rect(s, true, spec->input_x, spec->input_y,
                                        spec->input_w, spec->input_h);
    }
    br->surfaces[slot] = s;
    br->surf_w[slot] = spec->width;
    br->surf_h[slot] = spec->height;
    shell_state_mark_dirty(&br->state, slot);
    return 0;
}

static void sync_mobile_home(shell_wm_bridge_t *br)
{
    bool want_home = (br->state.form_factor == SHELL_FORM_MOBILE) &&
                     (br->state.visible_normal_count == 0u);
    if (want_home && !br->surfaces[SHELL_SURFACE_MOBILE_HOME]) {
        (void)create_slot_surface(br, SHELL_SURFACE_MOBILE_HOME,
                                  &br->state.chrome_layout.chrome[SHELL_SURFACE_MOBILE_HOME]);
    } else if (!want_home && br->surfaces[SHELL_SURFACE_MOBILE_HOME]) {
        destroy_slot_confirmed(br, SHELL_SURFACE_MOBILE_HOME);
    }
}

static int rebuild_chrome_surfaces(shell_wm_bridge_t *br)
{
    destroy_slot_confirmed(br, SHELL_SURFACE_OVERLAY);
    for (int i = (int)SHELL_SURFACE_MOBILE_HOME; i >= 0; i--) {
        destroy_slot_confirmed(br, (shell_surface_slot_t)i);
    }

    for (int i = 0; i <= (int)SHELL_SURFACE_STATUS_PILL; i++) {
        const shell_surface_spec_t *sp = &br->state.chrome_layout.chrome[i];
        if (sp->active) {
            if (create_slot_surface(br, (shell_surface_slot_t)i, sp) != 0) {
                return -1;
            }
        }
    }
    sync_mobile_home(br);
    return 0;
}

static void switch_overlay_surface(shell_wm_bridge_t *br, shell_overlay_kind_t kind,
                                   uint64_t now_ms)
{
    destroy_slot_confirmed(br, SHELL_SURFACE_OVERLAY);
    if (kind == SHELL_OVERLAY_NONE) {
        return;
    }
    shell_layout_compute_overlay(&br->state.chrome_layout, kind, &br->state.overlay_spec);
    if (create_slot_surface(br, SHELL_SURFACE_OVERLAY, &br->state.overlay_spec) != 0) {
        shell_state_notify_overlay_oom(&br->state, now_ms);
    }
}

static void render_dirty_surfaces(shell_wm_bridge_t *br)
{
    if (!br || !br->client || !wm_client_is_connected(br->client)) {
        return;
    }
    for (int i = 0; i < (int)SHELL_SURFACE_COUNT; i++) {
        uint32_t bit = (1u << (uint32_t)i);
        if ((br->state.dirty_mask & bit) == 0u) {
            continue;
        }
        wm_surface_t *s = br->surfaces[i];
        if (!s) {
            br->state.dirty_mask &= ~bit;
            continue;
        }
        wm_buffer_t buf;
        if (wm_surface_acquire_buffer(s, &buf) != 0) {
            /* Both double-buffer slots busy (EAGAIN): keep dirty bit for next poll */
            continue;
        }
        gfx_surface_t gs;
        gfx_surface_init(&gs, buf.pixels, (int32_t)buf.width, (int32_t)buf.height,
                         (int32_t)(buf.stride / 4u));
        shell_render_surface(&gs, &br->state, (shell_surface_slot_t)i);

        wm_rect_t dmg = { 0, 0, buf.width, buf.height };
        (void)wm_surface_damage(s, &dmg, 1u);
        (void)wm_surface_commit(s, &buf);
        br->state.dirty_mask &= ~bit;
    }
}

/* ── Wallpaper subprocess lifecycle ── */

static void start_wallpaper(shell_wm_bridge_t *br)
{
    int pfd[2];
    if (!br || !shell_cli_wallpaper_enabled(&br->cfg)) {
        return;
    }
    if (access("/bin/wm_wallpaper", X_OK) != 0) {
        return;
    }
    if (pipe(pfd) != 0) {
        return;
    }
    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return;
    }
    if (pid == 0) {
        sigset_t empty;
        sigemptyset(&empty);
        (void)sigprocmask(SIG_SETMASK, &empty, NULL);
        (void)signal(SIGINT, SIG_DFL);
        (void)signal(SIGTERM, SIG_DFL);
        (void)signal(SIGCHLD, SIG_DFL);
        (void)signal(SIGPIPE, SIG_DFL);

        close(pfd[1]);
        if (pfd[0] != 3) {
            (void)dup2(pfd[0], 3);
            close(pfd[0]);
        }
        for (int fd = 4; fd < 256; fd++) {
            (void)close(fd);
        }
        (void)unsetenv("WM_SHELL_FD");
        if (br->resolved_socket[0] != '\0') {
            (void)setenv("WM_SOCKET", br->resolved_socket, 1);
        }
        char *const argv[] = {
            "/bin/wm_wallpaper",
            "--parent-fd", "3",
            "--wallpaper", br->cfg.wallpaper_path,
            "--wallpaper-mode", br->cfg.wallpaper_mode,
            NULL
        };
        execv("/bin/wm_wallpaper", argv);
        _exit(127);
    }
    close(pfd[0]);
    (void)fcntl(pfd[1], F_SETFD, FD_CLOEXEC);
    br->wallpaper_pid = pid;
    br->wallpaper_pipe_w = pfd[1];
}

static void stop_wallpaper(shell_wm_bridge_t *br)
{
    if (!br) {
        return;
    }
    if (br->wallpaper_pipe_w >= 0) {
        close(br->wallpaper_pipe_w);
        br->wallpaper_pipe_w = -1;
    }
    if (br->wallpaper_pid > 0) {
        int st = 0;
        pid_t wp_pid = br->wallpaper_pid;
        pid_t r = waitpid(wp_pid, &st, WNOHANG);
        if (r == 0) {
            (void)kill(wp_pid, SIGTERM);
            bool exited = false;
            for (int i = 0; i < 20; i++) {
                r = waitpid(wp_pid, &st, WNOHANG);
                if (r == wp_pid || (r < 0 && errno != EINTR)) {
                    exited = true;
                    break;
                }
                struct timespec ts = { 0, 10000000l }; /* 10 ms */
                (void)nanosleep(&ts, NULL);
            }
            if (!exited) {
                (void)kill(wp_pid, SIGKILL);
                while (waitpid(wp_pid, &st, 0) < 0 && errno == EINTR) {
                    /* retry */
                }
            }
        }
        br->wallpaper_pid = -1;
    }
}

static void push_wm_theme(shell_wm_bridge_t *br)
{
    if (!br || !br->client || !br->state.privileged) {
        return;
    }
    uint32_t focus_ring_dp = br->state.high_contrast
                                 ? 2u
                                 : (uint32_t)br->last_desktop_cfg.focus_ring_dp;
    if (focus_ring_dp > UI_FOCUS_RING_DP_MAX) {
        focus_ring_dp = UI_FOCUS_RING_DP_MAX;
    }
    ui_ssd_style_t st;
    ui_theme_resolve_ssd_style((ui_seed_t)br->state.seed,
                               br->state.dark_mode ? 1 : 0,
                               focus_ring_dp,
                               &st);
    wm_req_shell_set_theme_t req;
    memset(&req, 0, sizeof(req));
    req.theme_seed           = (uint32_t)br->state.seed;
    req.dark_mode            = br->state.dark_mode ? 1u : 0u;
    req.focus_ring_dp        = st.focus_ring_dp;
    req.flags                = 0u;
    req.bg_surface           = st.bg_surface;
    req.frame_bg             = st.frame_bg;
    req.titlebar_active_bg   = st.titlebar_active_bg;
    req.titlebar_inactive_bg = st.titlebar_inactive_bg;
    req.titlebar_active_fg   = st.titlebar_active_fg;
    req.titlebar_inactive_fg = st.titlebar_inactive_fg;
    req.border_color         = st.border_color;
    req.resize_grip_color    = st.resize_grip_color;
    req.focus_ring_color     = st.focus_ring_color;
    req.btn_bg               = st.btn_bg;
    req.btn_fg               = st.btn_fg;
    req.btn_hover_bg         = st.btn_hover_bg;
    req.btn_hover_fg         = st.btn_hover_fg;
    req.btn_active_bg        = st.btn_active_bg;
    req.btn_active_fg        = st.btn_active_fg;
    req.btn_close_hover_bg   = st.btn_close_hover_bg;
    req.btn_close_hover_fg   = st.btn_close_hover_fg;
    req.corner_radius_dp     = st.corner_radius_dp;
    req.titlebar_h_dp        = st.titlebar_h_dp;
    req.btn_size_dp          = st.btn_size_dp;
    req.btn_size_compact_dp  = st.btn_size_compact_dp;
    req.pressed_alpha        = st.pressed_alpha;
    req.dark_shadow          = st.dark_shadow;
    req.reserved             = 0u;
    (void)wm_shell_set_theme(br->client, &req);
}

static void shell_user_applications_path(char *buf, size_t cap)
{
    if (!buf || cap == 0u) {
        return;
    }
    buf[0] = '\0';
    const char *home = getenv("HOME");
    if (!home || home[0] != '/') {
        return;
    }
    int n = snprintf(buf, cap, "%s/.config/applications.conf", home);
    if (n <= 0 || (size_t)n >= cap) {
        buf[0] = '\0';
    }
}

static void refresh_application_catalog(shell_wm_bridge_t *br)
{
    if (!br || !br->catalog) {
        return;
    }
    char user_conf[512];
    shell_user_applications_path(user_conf, sizeof(user_conf));
    (void)app_catalog_refresh(br->catalog, SHELL_APPLICATIONS_DIR,
                              user_conf[0] ? user_conf : NULL);
    shell_state_set_catalog(&br->state, br->catalog);
}

/* ── Public API ── */

int shell_wm_bridge_init(shell_wm_bridge_t *br,
                         const shell_cli_config_t *cfg,
                         int privileged_fd,
                         const char *resolved_socket,
                         uint32_t initial_scale_pct,
                         uint64_t budget_max_bytes)
{
    wm_callbacks_t cbs;
    wm_screen_info_t info;

    if (!br || !cfg) {
        return -1;
    }
    memset(br, 0, sizeof(*br));
    br->cfg = *cfg;
    br->wallpaper_pid = -1;
    br->wallpaper_pipe_w = -1;
    if (resolved_socket) {
        size_t len = strlen(resolved_socket);
        if (len >= sizeof(br->resolved_socket)) {
            len = sizeof(br->resolved_socket) - 1u;
        }
        memcpy(br->resolved_socket, resolved_socket, len);
        br->resolved_socket[len] = '\0';
    }

    memset(&cbs, 0, sizeof(cbs));
    cbs.on_pointer = cb_on_pointer;
    cbs.on_key = cb_on_key;
    cbs.on_dismiss = cb_on_dismiss;
    cbs.on_shell_window_list = cb_on_shell_window_list;
    cbs.on_shell_hotkey = cb_on_shell_hotkey;
    cbs.on_disconnect = cb_on_disconnect;

    if (privileged_fd >= 3) {
#ifdef SO_TYPE
        int stype = 0;
        socklen_t slen = (socklen_t)sizeof(stype);
        if (getsockopt(privileged_fd, SOL_SOCKET, SO_TYPE, &stype, &slen) != 0 ||
            stype != SOCK_STREAM) {
            errno = EBADF;
            return -1;
        }
#else
        struct stat st;
        if (fstat(privileged_fd, &st) != 0 || !S_ISSOCK(st.st_mode)) {
            errno = EBADF;
            return -1;
        }
#endif
        br->client = wm_connect_fd(privileged_fd, &cbs, br);
    } else {
        const char *sock = (br->resolved_socket[0] != '\0') ? br->resolved_socket : app_cli_default_socket();
        br->client = wm_connect(sock, &cbs, br);
    }
    if (!br->client) {
        return -1;
    }
    if (wm_shell_set_window_list_v2_callback(br->client,
                                             cb_on_shell_window_list_v2, br) != 0) {
        wm_disconnect(br->client);
        br->client = NULL;
        return -1;
    }

    int cfd = wm_client_get_fd(br->client);
    if (cfd >= 0) {
        (void)fcntl(cfd, F_SETFD, FD_CLOEXEC);
    }

    memset(&info, 0, sizeof(info));
    if (wm_client_get_screen_info(br->client, &info) != 0) {
        wm_disconnect(br->client);
        br->client = NULL;
        return -1;
    }

    desktop_config_t dcfg;
    bool have_dcfg = (desktop_config_load(NULL, &dcfg) == 0);
    uint32_t eff_scale = have_dcfg ? dcfg.scale_pct : initial_scale_pct;
    gfx_seed_t eff_seed = cfg->seed;
    bool eff_dark = cfg->dark_mode;
    if (have_dcfg) {
        if (!cfg->dark_explicit) {
            eff_dark = dcfg.dark_mode;
        }
        if (cfg->seed == GFX_SEED_SAGE && dcfg.theme_seed <= 3u) {
            eff_seed = (gfx_seed_t)dcfg.theme_seed;
        }
        if (!cfg->no_wallpaper && !cfg->wallpaper_explicit) {
            if (strcmp(dcfg.wallpaper, "none") == 0) {
                br->cfg.wallpaper_path[0] = '\0';
            } else if (dcfg.wallpaper[0] == '/') {
                snprintf(br->cfg.wallpaper_path, sizeof(br->cfg.wallpaper_path), "%s", dcfg.wallpaper);
            }
        }
    }

    bool privileged = wm_client_has_capability(br->client, WM_CAP_SHELL_MGMT);
    shell_budget_init(&br->budget, budget_max_bytes > 0ull ? budget_max_bytes : SHELL_BUDGET_MAX_BYTES);
    shell_state_init(&br->state, info.width, info.height, eff_scale,
                     eff_seed, eff_dark, cfg->high_contrast, privileged);
    br->state.wifi_enabled = false;
    br->catalog = app_catalog_create();
    if (!br->catalog) {
        wm_disconnect(br->client);
        br->client = NULL;
        return -1;
    }
    refresh_application_catalog(br);

    desktop_config_defaults(&br->last_desktop_cfg);
    if (have_dcfg) {
        br->last_desktop_cfg = dcfg;
    }
    br->last_desktop_cfg.scale_pct = br->state.scale_pct;
    br->last_desktop_cfg.theme_seed = (uint32_t)br->state.seed;
    br->last_desktop_cfg.dark_mode = br->state.dark_mode;
    if (br->cfg.wallpaper_path[0] == '/') {
        snprintf(br->last_desktop_cfg.wallpaper, sizeof(br->last_desktop_cfg.wallpaper),
                 "%s", br->cfg.wallpaper_path);
    }
    desktop_config_watch_init(&br->cfg_watch, NULL, &br->last_desktop_cfg);
    push_wm_theme(br);

    start_wallpaper(br);

    if (rebuild_chrome_surfaces(br) != 0) {
        shell_wm_bridge_shutdown(br);
        return -1;
    }
    render_dirty_surfaces(br);
    (void)wm_client_flush(br->client);
    shell_wm_bridge_write_probe(br);
    return 0;
}

void shell_wm_bridge_shutdown(shell_wm_bridge_t *br)
{
    if (!br) {
        return;
    }
    for (int i = (int)SHELL_SURFACE_COUNT - 1; i >= 0; i--) {
        destroy_slot_confirmed(br, (shell_surface_slot_t)i);
    }
    stop_wallpaper(br);
    if (br->client) {
        wm_disconnect(br->client);
        br->client = NULL;
    }
    if (br->catalog) {
        shell_state_set_catalog(&br->state, NULL);
        app_catalog_destroy(br->catalog);
        br->catalog = NULL;
    }
    br->state.connected = false;
}

int shell_wm_bridge_step(shell_wm_bridge_t *br, uint64_t now_ms)
{
    shell_intent_t intents[SHELL_MAX_INTENTS];
    uint32_t count;

    if (!br || !br->client || br->disconnected || !wm_client_is_connected(br->client)) {
        return -1;
    }

    bool had_dirty = (br->state.dirty_mask != 0u);
    (void)shell_wm_bridge_poll_config(br, now_ms);
    shell_state_tick(&br->state, now_ms);

    count = shell_state_drain_intents(&br->state, intents, SHELL_MAX_INTENTS);
    for (uint32_t i = 0; i < count; i++) {
        const shell_intent_t *it = &intents[i];
        switch (it->kind) {
        case SHELL_INTENT_REBUILD_CHROME:
            (void)rebuild_chrome_surfaces(br);
            break;
        case SHELL_INTENT_SYNC_MOBILE_HOME:
            sync_mobile_home(br);
            break;
        case SHELL_INTENT_SWITCH_OVERLAY:
            if (it->overlay_kind == SHELL_OVERLAY_LAUNCHER) {
                refresh_application_catalog(br);
            }
            switch_overlay_surface(br, it->overlay_kind, now_ms);
            break;
        case SHELL_INTENT_WM_WINDOW_ACTION:
            if (br->state.privileged) {
                (void)wm_shell_window_action(br->client, it->target_handle, it->wm_action);
            }
            break;
        case SHELL_INTENT_WM_SET_CONFIG:
            if (br->state.privileged) {
                bool has_theme = ((it->wm_cfg.field_mask &
                                   (WM_SHELL_CFG_THEME_SEED | WM_SHELL_CFG_DARK_MODE |
                                    WM_SHELL_CFG_FOCUS_RING)) != 0u);
                if (it->wm_cfg.field_mask & WM_SHELL_CFG_SCALE) {
                    wm_req_shell_set_config_t scale_cfg = {
                        .field_mask = WM_SHELL_CFG_SCALE,
                        .scale_pct  = it->wm_cfg.scale_pct,
                    };
                    (void)wm_shell_set_config(br->client, &scale_cfg);
                    br->last_desktop_cfg.scale_pct = it->wm_cfg.scale_pct;
                }
                if (it->wm_cfg.field_mask & WM_SHELL_CFG_THEME_SEED) {
                    br->last_desktop_cfg.theme_seed = it->wm_cfg.theme_seed;
                }
                if (it->wm_cfg.field_mask & WM_SHELL_CFG_DARK_MODE) {
                    br->last_desktop_cfg.dark_mode = (it->wm_cfg.dark_mode != 0u);
                }
                if (it->wm_cfg.field_mask & WM_SHELL_CFG_FOCUS_RING) {
                    br->last_desktop_cfg.focus_ring_dp = (uint8_t)it->wm_cfg.focus_ring_dp;
                }
                if (has_theme) {
                    push_wm_theme(br);
                }
                if (desktop_config_save(NULL, &br->last_desktop_cfg) == 0) {
                    desktop_config_watch_mark_saved(&br->cfg_watch, &br->last_desktop_cfg);
                }
            }
            break;
        case SHELL_INTENT_TOGGLE_SSH: {
            sys_ssh_status_t ssh = sys_service_probe_ssh();
            if (ssh.running) {
                if (sys_service_stop_ssh(ssh.pid) == 0) {
                    br->state.ssh_enabled = false;
                    shell_state_show_snackbar(&br->state, "已停止 SSH 服务 (dropbear)", now_ms);
                } else {
                    shell_state_show_snackbar(&br->state, "无法停止 SSH 服务", now_ms);
                }
            } else {
                if (access("/bin/dropbear", X_OK) != 0) {
                    br->state.ssh_enabled = false;
                    shell_state_show_snackbar(&br->state, "SSH 未安装 (/bin/dropbear)", now_ms);
                } else if (sys_service_start_ssh("/bin/dropbear") == 0) {
                    br->state.ssh_enabled = true;
                    shell_state_show_snackbar(&br->state, "已启动 SSH 服务 (dropbear)", now_ms);
                } else {
                    shell_state_show_snackbar(&br->state, "启动 SSH 服务失败", now_ms);
                }
            }
            shell_state_mark_dirty(&br->state, SHELL_SURFACE_OVERLAY);
            break;
        }
        case SHELL_INTENT_REFRESH_SERVICES: {
            sys_mount_entry_t mounts[4];
            size_t mc = sys_service_list_external_mounts(mounts, 4u);
            br->state.usb_mounted = (mc > 0u);
            if (mc > 0u) {
                char msg[SHELL_SNACKBAR_MAX];
                snprintf(msg, sizeof(msg), "外部存储已挂载: %s", mounts[0].mountpoint);
                shell_state_show_snackbar(&br->state, msg, now_ms);
            } else {
                shell_state_show_snackbar(&br->state, "未检测到 USB 存储设备", now_ms);
            }
            shell_state_mark_dirty(&br->state, SHELL_SURFACE_OVERLAY);
            break;
        }
        case SHELL_INTENT_LAUNCH_APP:
            if (shell_launch_entry(br->catalog, it->app_id,
                                   br->resolved_socket[0] ? br->resolved_socket : app_cli_default_socket(),
                                   br->state.scale_pct, br->state.seed,
                                   br->state.dark_mode ? 1 : 0, NULL) != 0) {
                char msg[SHELL_SNACKBAR_MAX];
                snprintf(msg, sizeof(msg), "%s 暂未安装",
                         it->app_id[0] ? it->app_id : "应用");
                shell_state_show_snackbar(&br->state, msg, now_ms);
            }
            break;
        case SHELL_INTENT_POWEROFF:
            if (shell_app_poweroff() != 0) {
                shell_state_show_snackbar(&br->state, "无法执行关机 (/bin/poweroff)", now_ms);
            }
            break;
        default:
            break;
        }
    }

    render_dirty_surfaces(br);
    #ifdef EWOULDBLOCK
    if (wm_client_flush(br->client) != 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
#else
    if (wm_client_flush(br->client) != 0 && errno != EAGAIN) {
#endif
        br->disconnected = true;
        return -1;
    }
    if (count > 0u || had_dirty) {
        shell_wm_bridge_write_probe(br);
    }
    return 0;
}

void shell_wm_bridge_refresh_system(shell_wm_bridge_t *br, uint64_t now_ms)
{
    (void)now_ms;
    if (!br) {
        return;
    }
    time_t now = time(NULL);
    struct tm tmv;
    if (localtime_r(&now, &tmv) != NULL) {
        char buf[8];
        snprintf(buf, sizeof(buf), "%02d:%02d", tmv.tm_hour, tmv.tm_min);
        shell_state_set_clock(&br->state, buf);
    }

    bool ssh_up = sys_service_probe_ssh().running;
    bool usb_up = (sys_service_list_external_mounts(NULL, 0u) > 0u);
    br->state.wifi_enabled = false;
    int32_t mem_pm = 0;

    FILE *fp = fopen("/proc/meminfo", "r");
    if (fp) {
        unsigned long mem_total = 0, mem_avail = 0;
        char line[128];
        while (fgets(line, sizeof(line), fp)) {
            if (strncmp(line, "MemTotal:", 9) == 0) {
                mem_total = strtoul(line + 9, NULL, 10);
            } else if (strncmp(line, "MemAvailable:", 13) == 0) {
                mem_avail = strtoul(line + 13, NULL, 10);
            }
        }
        fclose(fp);
        if (mem_total > 0ul && mem_avail <= mem_total) {
            mem_pm = (int32_t)(((uint64_t)(mem_total - mem_avail) * 1000ull) / (uint64_t)mem_total);
        }
    }
    shell_state_set_telemetry(&br->state, br->state.cpu_permille, mem_pm, ssh_up, usb_up);
}

void shell_wm_bridge_write_probe(shell_wm_bridge_t *br)
{
    if (!br || !br->cfg.probe_explicit || br->cfg.probe_path[0] == '\0') {
        return;
    }
    char tmp_path[SHELL_PROBE_PATH_MAX + 16];
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", br->cfg.probe_path);
    FILE *fp = fopen(tmp_path, "wb");
    if (!fp) {
        return;
    }
    uint32_t chrome_cnt = 0u;
    for (int i = 0; i <= (int)SHELL_SURFACE_MOBILE_HOME; i++) {
        if (br->surfaces[i]) chrome_cnt++;
    }
    const char *launcher_first_id =
        (br->state.launcher_item_count > 0u && br->state.launcher_items[0])
            ? br->state.launcher_items[0]->id
            : "";
    fprintf(fp,
            "connected=%d\n"
            "privileged=%d\n"
            "form_factor=%u\n"
            "scale_pct=%u\n"
            "seed=%u\n"
            "dark_mode=%d\n"
            "win_count=%u\n"
            "focused_handle=%u\n"
            "active_overlay=%u\n"
            "chrome_surfaces=%u\n"
            "budget_used_bytes=%llu\n"
            "budget_max_bytes=%llu\n"
            "snackbar_text=%s\n"
            "launcher_count=%u\n"
            "launcher_first_id=%s\n",
            br->state.connected ? 1 : 0,
            br->state.privileged ? 1 : 0,
            (unsigned)br->state.form_factor,
            (unsigned)br->state.scale_pct,
            (unsigned)br->state.seed,
            br->state.dark_mode ? 1 : 0,
            (unsigned)br->state.window_count,
            (unsigned)br->state.focused_handle,
            (unsigned)br->state.active_overlay,
            (unsigned)chrome_cnt,
            (unsigned long long)br->budget.used_bytes,
            (unsigned long long)br->budget.max_bytes,
            br->state.snackbar_visible ? br->state.snackbar_text : "",
            (unsigned)br->state.launcher_item_count,
            launcher_first_id);
    fclose(fp);
    (void)rename(tmp_path, br->cfg.probe_path);
    br->probe_seq++;
}

bool shell_wm_bridge_poll_config(shell_wm_bridge_t *br, uint64_t now_ms)
{
    (void)now_ms;
    if (!br || !br->client) {
        return false;
    }
    desktop_config_t next;
    if (!desktop_config_watch_poll(&br->cfg_watch, &next)) {
        return false;
    }

    bool scale_changed = (next.scale_pct != br->state.scale_pct);
    bool wp_changed = (strcmp(next.wallpaper, br->last_desktop_cfg.wallpaper) != 0);

    shell_state_apply_external_config(&br->state,
                                      next.scale_pct,
                                      (gfx_seed_t)next.theme_seed,
                                      next.dark_mode);

    if (br->state.privileged) {
        if (scale_changed) {
            wm_req_shell_set_config_t wm_cfg;
            memset(&wm_cfg, 0, sizeof(wm_cfg));
            wm_cfg.field_mask = WM_SHELL_CFG_SCALE;
            wm_cfg.scale_pct = next.scale_pct;
            (void)wm_shell_set_config(br->client, &wm_cfg);
        }
        br->last_desktop_cfg.focus_ring_dp = next.focus_ring_dp;
        push_wm_theme(br);
    }

    if (wp_changed && !br->cfg.no_wallpaper) {
        stop_wallpaper(br);
        if (strcmp(next.wallpaper, "none") == 0) {
            br->cfg.wallpaper_path[0] = '\0';
        } else if (next.wallpaper[0] == '/') {
            snprintf(br->cfg.wallpaper_path, sizeof(br->cfg.wallpaper_path), "%s", next.wallpaper);
            start_wallpaper(br);
        }
    }

    br->last_desktop_cfg = next;
    return true;
}
