/* @os01-test
 * id: test_desktop_wm_e2e
 * layer: host
 * subsystem: gui
 * timing: strict
 * tier: pr
 * link: desktop-wm-e2e
 * framework: none
 * scenarios: [gui.desktop.wm_e2e]
 */
/* GUI-6D Phase 4: Real socketpair + wm_server + shell_wm_bridge host E2E tests. */
#define HOSTTEST_SUITE_ID desktop_wm_e2e
#include "test_framework.h"

#include "shell_cli.h"
#include "shell_wm_bridge.h"
#include "wm_server.h"
#include "wm/wm.h"

#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

typedef struct e2e_srv_ctx {
    wm_server_t *srv;
    pthread_mutex_t mu;
    bool stop;
} e2e_srv_ctx_t;

static void *e2e_srv_thread(void *arg)
{
    e2e_srv_ctx_t *ctx = (e2e_srv_ctx_t *)arg;
    for (;;) {
        pthread_mutex_lock(&ctx->mu);
        bool stop = ctx->stop;
        if (!stop) {
            if (ctx->srv->listen_fd >= 0) {
                struct pollfd pfd = { .fd = ctx->srv->listen_fd, .events = POLLIN };
                if (poll(&pfd, 1, 0) > 0 && (pfd.revents & POLLIN)) {
                    wm_server_accept_pending(ctx->srv);
                }
            }
            for (uint32_t i = 0; i < WM_MAX_CLIENTS; ++i) {
                if (ctx->srv->clients[i].in_use && ctx->srv->clients[i].fd >= 0) {
                    wm_server_handle_client_read(ctx->srv, i);
                }
            }
            wm_server_flush_shell_events(ctx->srv);
            wm_server_flush_all(ctx->srv);
        }
        pthread_mutex_unlock(&ctx->mu);
        if (stop) {
            break;
        }
        usleep(2000);
    }
    return NULL;
}

static void pump_bridge(shell_wm_bridge_t *br, int iters)
{
    for (int i = 0; i < iters; ++i) {
        if (br->client && wm_client_is_connected(br->client)) {
            (void)wm_client_dispatch(br->client);
        }
        (void)shell_wm_bridge_step(br, 1000ull + (uint64_t)i * 10ull);
        usleep(3000);
    }
}

static uint32_t count_server_layer_windows(wm_server_t *srv, uint32_t layer,
                                           wm_window_t *out_last)
{
    uint32_t count = 0u;
    for (uint32_t i = 0; i < WM_MAX_WINDOWS; ++i) {
        const wm_window_t *w = &srv->scene.windows[i];
        if (!w->in_use || !w->mapped) {
            continue;
        }
        if ((uint32_t)w->layer == layer) {
            count++;
            if (out_last) {
                *out_last = *w;
            }
        }
    }
    return count;
}

static void make_default_cfg(shell_cli_config_t *cfg)
{
    char *argv[] = { (char *)"wm_shell", (char *)"--no-wallpaper" };
    assert_eq(0, shell_cli_parse(2, argv, cfg));
}

/* 1. Privileged handshake + Desktop 1280x720@100% chrome topology & < 1 MiB budget. */
static void desktop_privileged_handshake_chrome_and_budget(void)
{
    wm_server_t *srv = (wm_server_t *)calloc(1, sizeof(*srv));
    assert_not_null(srv);
    wm_server_init(srv, 1280, 720);

    int sv[2] = {-1, -1};
    assert_eq(0, socketpair(AF_UNIX, SOCK_STREAM, 0, sv));
    assert_eq(0, wm_server_attach_privileged_fd(srv, sv[0]));

    e2e_srv_ctx_t sctx = { .srv = srv, .stop = false };
    pthread_mutex_init(&sctx.mu, NULL);
    pthread_t th;
    assert_eq(0, pthread_create(&th, NULL, e2e_srv_thread, &sctx));

    shell_cli_config_t cfg;
    make_default_cfg(&cfg);

    shell_wm_bridge_t br;
    assert_eq(0, shell_wm_bridge_init(&br, &cfg, sv[1], NULL, 100u, SHELL_BUDGET_MAX_BYTES));
    assert_true(br.state.privileged);
    pump_bridge(&br, 10);

    assert_eq((uint32_t)SHELL_FORM_DESKTOP, (uint32_t)br.state.form_factor);
    assert_null(br.surfaces[SHELL_SURFACE_TOPBAR]);
    assert_not_null(br.surfaces[SHELL_SURFACE_PRIMARY_BAR]);
    assert_not_null(br.surfaces[SHELL_SURFACE_STATUS_PILL]);
    assert_null(br.surfaces[SHELL_SURFACE_MOBILE_HOME]);
    assert_null(br.surfaces[SHELL_SURFACE_OVERLAY]);
    assert_true(br.budget.used_bytes < 1024u * 1024u);

    pthread_mutex_lock(&sctx.mu);
    uint32_t top_cnt = count_server_layer_windows(srv, WM_LAYER_TOP, NULL);
    uint32_t ov_cnt = count_server_layer_windows(srv, WM_LAYER_OVERLAY, NULL);
    bool dock_has_input_rect = false;
    for (uint32_t i = 0; i < WM_MAX_WINDOWS; ++i) {
        const wm_window_t *w = &srv->scene.windows[i];
        if (w->in_use && w->mapped && (uint32_t)w->layer == WM_LAYER_TOP && w->has_input_rect) {
            dock_has_input_rect = true;
        }
    }
    pthread_mutex_unlock(&sctx.mu);

    assert_eq(2u, top_cnt);
    assert_eq(0u, ov_cnt);
    assert_true(dock_has_input_rect);

    shell_wm_bridge_shutdown(&br);
    pthread_mutex_lock(&sctx.mu);
    sctx.stop = true;
    pthread_mutex_unlock(&sctx.mu);
    pthread_join(th, NULL);
    pthread_mutex_destroy(&sctx.mu);
    wm_server_shutdown(srv);
    free(srv);
}

/* 2. Control Center scale 150% -> Compact rail rebuild + Overview strictly inside work area. */
static void compact_scale_change_rebuilds_rail_and_overview_bounds(void)
{
    wm_server_t *srv = (wm_server_t *)calloc(1, sizeof(*srv));
    assert_not_null(srv);
    wm_server_init(srv, 1280, 720);

    int sv[2] = {-1, -1};
    assert_eq(0, socketpair(AF_UNIX, SOCK_STREAM, 0, sv));
    assert_eq(0, wm_server_attach_privileged_fd(srv, sv[0]));

    e2e_srv_ctx_t sctx = { .srv = srv, .stop = false };
    pthread_mutex_init(&sctx.mu, NULL);
    pthread_t th;
    assert_eq(0, pthread_create(&th, NULL, e2e_srv_thread, &sctx));

    shell_cli_config_t cfg;
    make_default_cfg(&cfg);

    shell_wm_bridge_t br;
    assert_eq(0, shell_wm_bridge_init(&br, &cfg, sv[1], NULL, 100u, SHELL_BUDGET_MAX_BYTES));
    pump_bridge(&br, 10);
    assert_eq((uint32_t)SHELL_FORM_DESKTOP, (uint32_t)br.state.form_factor);

    /* Send scale 150% config through real WM protocol -> WM transitions 1280x720 to COMPACT. */
    wm_req_shell_set_config_t scfg = {
        .field_mask = WM_SHELL_CFG_SCALE | WM_SHELL_CFG_THEME_SEED | WM_SHELL_CFG_DARK_MODE,
        .scale_pct = 150u,
        .theme_seed = (uint32_t)br.state.seed,
        .dark_mode = br.state.dark_mode ? 1u : 0u,
        .focus_ring_dp = br.state.high_contrast ? 3u : 2u,
        .reserved = 0u,
    };
    assert_eq(0, wm_shell_set_config(br.client, &scfg));
    pump_bridge(&br, 15);

    /* 1280x720 @ 150% -> 853x480 dp -> COMPACT form factor. */
    assert_eq((uint32_t)SHELL_FORM_COMPACT, (uint32_t)br.state.form_factor);
    assert_eq(150u, br.state.scale_pct);
    assert_not_null(br.surfaces[SHELL_SURFACE_TOPBAR]);
    assert_not_null(br.surfaces[SHELL_SURFACE_PRIMARY_BAR]);
    assert_null(br.surfaces[SHELL_SURFACE_STATUS_PILL]);
    assert_eq(102u, br.surf_w[SHELL_SURFACE_PRIMARY_BAR]); /* 68 dp * 150% = 102 px */

    /* Open Overview via WM Super+Tab hotkey. */
    pthread_mutex_lock(&sctx.mu);
    wm_evt_key_t hk = {
        .physical_key = 0x0Fu, /* Tab */
        .modifiers = WM_MOD_LSUPER_BIT,
        .codepoint = '\t',
        .action = WM_KEY_DOWN,
        .reserved = 0u,
    };
    wm_scene_handle_key(&srv->scene, &hk);
    wm_server_flush_shell_events(srv);
    wm_server_flush_all(srv);
    pthread_mutex_unlock(&sctx.mu);

    pump_bridge(&br, 15);
    assert_eq((int)SHELL_OVERLAY_OVERVIEW, (int)br.state.active_overlay);
    assert_not_null(br.surfaces[SHELL_SURFACE_OVERLAY]);

    wm_window_t ov_win;
    memset(&ov_win, 0, sizeof(ov_win));
    pthread_mutex_lock(&sctx.mu);
    uint32_t ov_cnt = count_server_layer_windows(srv, WM_LAYER_OVERLAY, &ov_win);
    pthread_mutex_unlock(&sctx.mu);

    assert_eq(1u, ov_cnt);
    /* Compact 1280x720@150%: work area is left=102, top=48, 12px margin -> left>=114, top>=60, w<=1154, h<=648 */
    assert_true(ov_win.frame_x >= 114);
    assert_true(ov_win.frame_y >= 60);
    assert_true(ov_win.content_w <= 1154u);
    assert_true(ov_win.content_h <= 648u);
    assert_true(br.budget.used_bytes <= SHELL_BUDGET_MAX_BYTES);

    shell_wm_bridge_shutdown(&br);
    pthread_mutex_lock(&sctx.mu);
    sctx.stop = true;
    pthread_mutex_unlock(&sctx.mu);
    pthread_join(th, NULL);
    pthread_mutex_destroy(&sctx.mu);
    wm_server_shutdown(srv);
    free(srv);
}

/* 3. Overlay mutual exclusion (Super+Space -> Super+Tab) + outside click dismiss. */
static void overlay_mutual_exclusion_and_outside_click_dismiss(void)
{
    wm_server_t *srv = (wm_server_t *)calloc(1, sizeof(*srv));
    assert_not_null(srv);
    wm_server_init(srv, 1280, 720);

    int sv[2] = {-1, -1};
    assert_eq(0, socketpair(AF_UNIX, SOCK_STREAM, 0, sv));
    assert_eq(0, wm_server_attach_privileged_fd(srv, sv[0]));

    e2e_srv_ctx_t sctx = { .srv = srv, .stop = false };
    pthread_mutex_init(&sctx.mu, NULL);
    pthread_t th;
    assert_eq(0, pthread_create(&th, NULL, e2e_srv_thread, &sctx));

    shell_cli_config_t cfg;
    make_default_cfg(&cfg);

    shell_wm_bridge_t br;
    assert_eq(0, shell_wm_bridge_init(&br, &cfg, sv[1], NULL, 100u, SHELL_BUDGET_MAX_BYTES));
    pump_bridge(&br, 10);
    uint64_t chrome_bytes = br.budget.used_bytes;

    /* Super+Space -> Launcher */
    pthread_mutex_lock(&sctx.mu);
    wm_evt_key_t hk_launch = {
        .physical_key = 0x39u,
        .modifiers = WM_MOD_LSUPER_BIT,
        .codepoint = ' ',
        .action = WM_KEY_DOWN,
        .reserved = 0u,
    };
    wm_scene_handle_key(&srv->scene, &hk_launch);
    wm_server_flush_shell_events(srv);
    wm_server_flush_all(srv);
    pthread_mutex_unlock(&sctx.mu);

    pump_bridge(&br, 12);
    assert_eq((int)SHELL_OVERLAY_LAUNCHER, (int)br.state.active_overlay);
    assert_not_null(br.surfaces[SHELL_SURFACE_OVERLAY]);

    pthread_mutex_lock(&sctx.mu);
    assert_eq(1u, count_server_layer_windows(srv, WM_LAYER_OVERLAY, NULL));
    /* Super+Tab -> switches to Overview (still <= 1 overlay on server) */
    wm_evt_key_t hk_ov = {
        .physical_key = 0x0Fu,
        .modifiers = WM_MOD_LSUPER_BIT,
        .codepoint = '\t',
        .action = WM_KEY_DOWN,
        .reserved = 0u,
    };
    wm_scene_handle_key(&srv->scene, &hk_ov);
    wm_server_flush_shell_events(srv);
    wm_server_flush_all(srv);
    pthread_mutex_unlock(&sctx.mu);

    pump_bridge(&br, 12);
    assert_eq((int)SHELL_OVERLAY_OVERVIEW, (int)br.state.active_overlay);
    assert_not_null(br.surfaces[SHELL_SURFACE_OVERLAY]);
    pthread_mutex_lock(&sctx.mu);
    assert_eq(1u, count_server_layer_windows(srv, WM_LAYER_OVERLAY, NULL));

    /* Outside click at (5, 5) triggers WM_EVT_DISMISS(WM_DISMISS_OUTSIDE_CLICK). */
    wm_scene_handle_pointer_at(&srv->scene, 5, 5, 0x01u, 0x01u, 0, 0u);
    wm_scene_handle_pointer_at(&srv->scene, 5, 5, 0x00u, 0x01u, 0, 0u);
    wm_server_flush_all(srv);
    pthread_mutex_unlock(&sctx.mu);

    pump_bridge(&br, 12);
    assert_eq((int)SHELL_OVERLAY_NONE, (int)br.state.active_overlay);
    assert_null(br.surfaces[SHELL_SURFACE_OVERLAY]);
    assert_eq(chrome_bytes, br.budget.used_bytes);
    pthread_mutex_lock(&sctx.mu);
    assert_eq(0u, count_server_layer_windows(srv, WM_LAYER_OVERLAY, NULL));
    pthread_mutex_unlock(&sctx.mu);

    shell_wm_bridge_shutdown(&br);
    pthread_mutex_lock(&sctx.mu);
    sctx.stop = true;
    pthread_mutex_unlock(&sctx.mu);
    pthread_join(th, NULL);
    pthread_mutex_destroy(&sctx.mu);
    wm_server_shutdown(srv);
    free(srv);
}

/* 4. Mobile 390x844 on-demand mobile_home + SHOW_DESKTOP guard on second Home tap. */
static void mobile_on_demand_home_and_show_desktop_guard(void)
{
    wm_server_t *srv = (wm_server_t *)calloc(1, sizeof(*srv));
    assert_not_null(srv);
    wm_server_init(srv, 390, 844);

    char sock_path[96];
    snprintf(sock_path, sizeof(sock_path), "/tmp/wm_e2e_6d_mob_%d.sock", (int)getpid());
    unlink(sock_path);
    assert_eq(0, wm_server_listen(srv, sock_path));

    int sv[2] = {-1, -1};
    assert_eq(0, socketpair(AF_UNIX, SOCK_STREAM, 0, sv));
    assert_eq(0, wm_server_attach_privileged_fd(srv, sv[0]));

    e2e_srv_ctx_t sctx = { .srv = srv, .stop = false };
    pthread_mutex_init(&sctx.mu, NULL);
    pthread_t th;
    assert_eq(0, pthread_create(&th, NULL, e2e_srv_thread, &sctx));

    shell_cli_config_t cfg;
    make_default_cfg(&cfg);

    shell_wm_bridge_t br;
    assert_eq(0, shell_wm_bridge_init(&br, &cfg, sv[1], sock_path, 100u, SHELL_BUDGET_MAX_BYTES));
    pump_bridge(&br, 10);

    /* Initially 0 NORMAL windows -> mobile_home is mapped on-demand. */
    assert_eq((uint32_t)SHELL_FORM_MOBILE, (uint32_t)br.state.form_factor);
    assert_not_null(br.surfaces[SHELL_SURFACE_MOBILE_HOME]);

    /* Ordinary client maps a NORMAL window -> mobile_home must be destroyed. */
    wm_client_t *app = wm_connect(sock_path, NULL, NULL);
    assert_not_null(app);
    wm_surface_t *app_surf = wm_surface_create(app, 200u, 200u, 0u, "MobileApp");
    assert_not_null(app_surf);
    wm_buffer_t abuf;
    assert_eq(0, wm_surface_acquire_buffer(app_surf, &abuf));
    assert_eq(0, wm_surface_commit(app_surf, &abuf));
    assert_eq(0, wm_client_roundtrip(app, 1000));

    pump_bridge(&br, 15);
    assert_eq(1u, br.state.visible_normal_count);
    assert_null(br.surfaces[SHELL_SURFACE_MOBILE_HOME]);

    /* First Home tap (center of Mobile NavBar) -> visible_normal_count > 0 -> emits SHOW_DESKTOP. */
    int32_t home_x = (int32_t)(br.surf_w[SHELL_SURFACE_PRIMARY_BAR] / 2u);
    int32_t home_y = (int32_t)(br.surf_h[SHELL_SURFACE_PRIMARY_BAR] / 2u);
    shell_state_handle_click(&br.state, SHELL_SURFACE_PRIMARY_BAR, home_x, home_y, 2000ull);
    bool saw_show_desktop = false;
    for (uint32_t i = 0; i < br.state.intents.count; ++i) {
        if (br.state.intents.items[i].kind == SHELL_INTENT_WM_WINDOW_ACTION &&
            br.state.intents.items[i].wm_action == WM_SHELL_ACT_SHOW_DESKTOP) {
            saw_show_desktop = true;
        }
    }
    assert_true(saw_show_desktop);

    pump_bridge(&br, 15);
    assert_eq(0u, br.state.visible_normal_count);
    assert_not_null(br.surfaces[SHELL_SURFACE_MOBILE_HOME]);

    /* Second Home tap while visible_normal_count == 0 -> NO SHOW_DESKTOP emitted! */
    shell_state_handle_click(&br.state, SHELL_SURFACE_PRIMARY_BAR, home_x, home_y, 2100ull);
    bool saw_second_show_desktop = false;
    for (uint32_t i = 0; i < br.state.intents.count; ++i) {
        if (br.state.intents.items[i].kind == SHELL_INTENT_WM_WINDOW_ACTION &&
            br.state.intents.items[i].wm_action == WM_SHELL_ACT_SHOW_DESKTOP) {
            saw_second_show_desktop = true;
        }
    }
    assert_false(saw_second_show_desktop);
    pump_bridge(&br, 10);
    assert_eq(0u, br.state.visible_normal_count);
    assert_not_null(br.surfaces[SHELL_SURFACE_MOBILE_HOME]);

    wm_surface_destroy(app_surf);
    wm_disconnect(app);
    shell_wm_bridge_shutdown(&br);
    pthread_mutex_lock(&sctx.mu);
    sctx.stop = true;
    pthread_mutex_unlock(&sctx.mu);
    pthread_join(th, NULL);
    pthread_mutex_destroy(&sctx.mu);
    wm_server_shutdown(srv);
    unlink(sock_path);
    free(srv);
}

/* 5. Degraded non-privileged connection: WM_CAP_SHELL_MGMT == false, stays connected. */
static void degraded_non_privileged_client_blocks_shell_mgmt(void)
{
    wm_server_t *srv = (wm_server_t *)calloc(1, sizeof(*srv));
    assert_not_null(srv);
    wm_server_init(srv, 1280, 720);

    char sock_path[96];
    snprintf(sock_path, sizeof(sock_path), "/tmp/wm_e2e_6d_deg_%d.sock", (int)getpid());
    unlink(sock_path);
    assert_eq(0, wm_server_listen(srv, sock_path));

    e2e_srv_ctx_t sctx = { .srv = srv, .stop = false };
    pthread_mutex_init(&sctx.mu, NULL);
    pthread_t th;
    assert_eq(0, pthread_create(&th, NULL, e2e_srv_thread, &sctx));

    shell_cli_config_t cfg;
    make_default_cfg(&cfg);

    shell_wm_bridge_t br;
    assert_eq(0, shell_wm_bridge_init(&br, &cfg, -1, sock_path, 100u, SHELL_BUDGET_MAX_BYTES));
    assert_false(br.state.privileged);
    pump_bridge(&br, 10);

    assert_true(wm_client_is_connected(br.client));
    assert_null(br.surfaces[SHELL_SURFACE_TOPBAR]);
    assert_not_null(br.surfaces[SHELL_SURFACE_PRIMARY_BAR]);

    /* Non-privileged client calling wm_shell_set_config fails locally with ENOTSUP, stays alive. */
    errno = 0;
    wm_req_shell_set_config_t dcfg = {
        .field_mask = WM_SHELL_CFG_SCALE,
        .scale_pct = 150u,
        .theme_seed = 0u,
        .dark_mode = 0u,
        .focus_ring_dp = 0u,
        .reserved = 0u,
    };
    assert_eq(-1, wm_shell_set_config(br.client, &dcfg));
    assert_eq(ENOTSUP, errno);
    assert_true(wm_client_is_connected(br.client));

    shell_wm_bridge_shutdown(&br);
    pthread_mutex_lock(&sctx.mu);
    sctx.stop = true;
    pthread_mutex_unlock(&sctx.mu);
    pthread_join(th, NULL);
    pthread_mutex_destroy(&sctx.mu);
    wm_server_shutdown(srv);
    unlink(sock_path);
    free(srv);
}

/* 6. Tight budget OOM rejection rolls back overlay cleanly without harming chrome. */
static void tight_budget_oom_rejects_overlay_without_harming_chrome(void)
{
    wm_server_t *srv = (wm_server_t *)calloc(1, sizeof(*srv));
    assert_not_null(srv);
    wm_server_init(srv, 1280, 720);

    int sv[2] = {-1, -1};
    assert_eq(0, socketpair(AF_UNIX, SOCK_STREAM, 0, sv));
    assert_eq(0, wm_server_attach_privileged_fd(srv, sv[0]));

    e2e_srv_ctx_t sctx = { .srv = srv, .stop = false };
    pthread_mutex_init(&sctx.mu, NULL);
    pthread_t th;
    assert_eq(0, pthread_create(&th, NULL, e2e_srv_thread, &sctx));

    shell_cli_config_t cfg;
    make_default_cfg(&cfg);

    /* 700 KiB fits Desktop chrome (~470 KiB) but cannot fit Desktop Launcher (~2.4 MiB). */
    shell_wm_bridge_t br;
    assert_eq(0, shell_wm_bridge_init(&br, &cfg, sv[1], NULL, 100u, 700u * 1024u));
    pump_bridge(&br, 10);

    assert_null(br.surfaces[SHELL_SURFACE_TOPBAR]);
    assert_not_null(br.surfaces[SHELL_SURFACE_PRIMARY_BAR]);
    assert_not_null(br.surfaces[SHELL_SURFACE_STATUS_PILL]);
    uint64_t chrome_bytes = br.budget.used_bytes;

    /* Trigger Launcher via hotkey -> budget rejects overlay cleanly, chrome stays alive. */
    pthread_mutex_lock(&sctx.mu);
    wm_evt_key_t hk_launch = {
        .physical_key = 0x39u,
        .modifiers = WM_MOD_LSUPER_BIT,
        .codepoint = ' ',
        .action = WM_KEY_DOWN,
        .reserved = 0u,
    };
    wm_scene_handle_key(&srv->scene, &hk_launch);
    wm_server_flush_shell_events(srv);
    wm_server_flush_all(srv);
    pthread_mutex_unlock(&sctx.mu);

    pump_bridge(&br, 10);
    assert_null(br.surfaces[SHELL_SURFACE_OVERLAY]);
    assert_eq((int)SHELL_OVERLAY_NONE, (int)br.state.active_overlay);
    assert_eq(chrome_bytes, br.budget.used_bytes);
    assert_null(br.surfaces[SHELL_SURFACE_TOPBAR]);
    assert_not_null(br.surfaces[SHELL_SURFACE_PRIMARY_BAR]);
    assert_true(wm_client_is_connected(br.client));

    shell_wm_bridge_shutdown(&br);
    pthread_mutex_lock(&sctx.mu);
    sctx.stop = true;
    pthread_mutex_unlock(&sctx.mu);
    pthread_join(th, NULL);
    pthread_mutex_destroy(&sctx.mu);
    wm_server_shutdown(srv);
    free(srv);
}

HOST_CASE(HOSTTEST_SUITE_ID, desktop_privileged_handshake_chrome_and_budget, NULL, desktop_privileged_handshake_chrome_and_budget, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, compact_scale_change_rebuilds_rail_and_overview_bounds, NULL, compact_scale_change_rebuilds_rail_and_overview_bounds, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, overlay_mutual_exclusion_and_outside_click_dismiss, NULL, overlay_mutual_exclusion_and_outside_click_dismiss, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, mobile_on_demand_home_and_show_desktop_guard, NULL, mobile_on_demand_home_and_show_desktop_guard, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, degraded_non_privileged_client_blocks_shell_mgmt, NULL, degraded_non_privileged_client_blocks_shell_mgmt, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, tight_budget_oom_rejects_overlay_without_harming_chrome, NULL, tight_budget_oom_rejects_overlay_without_harming_chrome, NULL);

/* 7. GUI-6G: desktop_config live watcher -> WM_REQ_SHELL_SET_CONFIG + self-write suppression. */
static void desktop_config_watch_sync_and_self_write_suppression(void)
{
    char dir[] = "/tmp/os01-wm-e2e-cfg.XXXXXX";
    assert_true(mkdtemp(dir) != NULL);
    char conf_path[256];
    snprintf(conf_path, sizeof(conf_path), "%s/os01-desktop.conf", dir);
    assert_eq(0, setenv("OS01_DESKTOP_CONF", conf_path, 1));

    wm_server_t *srv = (wm_server_t *)calloc(1, sizeof(*srv));
    assert_not_null(srv);
    wm_server_init(srv, 1280, 720);

    int sv[2] = {-1, -1};
    assert_eq(0, socketpair(AF_UNIX, SOCK_STREAM, 0, sv));
    assert_eq(0, wm_server_attach_privileged_fd(srv, sv[0]));

    e2e_srv_ctx_t sctx = { .srv = srv, .stop = false };
    pthread_mutex_init(&sctx.mu, NULL);
    pthread_t th;
    assert_eq(0, pthread_create(&th, NULL, e2e_srv_thread, &sctx));

    shell_cli_config_t cfg;
    make_default_cfg(&cfg);

    shell_wm_bridge_t br;
    assert_eq(0, shell_wm_bridge_init(&br, &cfg, sv[1], NULL, 100u, SHELL_BUDGET_MAX_BYTES));
    pump_bridge(&br, 10);
    assert_true(!br.state.dark_mode);
    assert_eq((uint32_t)GFX_SEED_SAGE, (uint32_t)br.state.seed);

    /* External write by /bin/settings -> wm_shell watcher picks it up and pushes WM_REQ_SHELL_SET_CONFIG. */
    desktop_config_t ext_cfg;
    desktop_config_defaults(&ext_cfg);
    ext_cfg.scale_pct = 150u;
    ext_cfg.theme_seed = 3u; /* clay */
    ext_cfg.dark_mode = true;
    ext_cfg.focus_ring_dp = 1u;
    assert_eq(0, desktop_config_save(conf_path, &ext_cfg));

    pump_bridge(&br, 15);
    assert_true(br.state.dark_mode);
    assert_eq((uint32_t)GFX_SEED_CLAY, (uint32_t)br.state.seed);
    assert_eq(150u, br.state.scale_pct);
    assert_eq((uint32_t)SHELL_FORM_COMPACT, (uint32_t)br.state.form_factor);

    /* Self-write suppression: queue SHELL_INTENT_WM_SET_CONFIG -> bridge saves & calls mark_saved(). */
    shell_intent_t si;
    memset(&si, 0, sizeof(si));
    si.kind = SHELL_INTENT_WM_SET_CONFIG;
    si.wm_cfg.field_mask = WM_SHELL_CFG_THEME_SEED | WM_SHELL_CFG_DARK_MODE;
    si.wm_cfg.theme_seed = (uint32_t)GFX_SEED_ORCHID;
    si.wm_cfg.dark_mode = 0u;
    assert_true(br.state.intents.count < SHELL_MAX_INTENTS);
    br.state.intents.items[br.state.intents.count++] = si;
    assert_eq(0, shell_wm_bridge_step(&br, 1000ull));
    assert_true(!shell_wm_bridge_poll_config(&br, 1010ull));

    desktop_config_t saved;
    assert_eq(0, desktop_config_load(conf_path, &saved));
    assert_eq((uint32_t)GFX_SEED_ORCHID, saved.theme_seed);
    assert_true(!saved.dark_mode);

    shell_wm_bridge_shutdown(&br);
    pthread_mutex_lock(&sctx.mu);
    sctx.stop = true;
    pthread_mutex_unlock(&sctx.mu);
    pthread_join(th, NULL);
    pthread_mutex_destroy(&sctx.mu);
    wm_server_shutdown(srv);
    free(srv);

    (void)unsetenv("OS01_DESKTOP_CONF");
    (void)unlink(conf_path);
    (void)rmdir(dir);
}

HOST_CASE(HOSTTEST_SUITE_ID, desktop_config_watch_sync_and_self_write_suppression, NULL, desktop_config_watch_sync_and_self_write_suppression, NULL);
HOST_CASE_MAIN(HOSTTEST_SUITE_ID)

