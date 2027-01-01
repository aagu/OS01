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

#include <ui/wm_bridge.h>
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
#include <sys/un.h>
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


/* ── GUI app catalog Task 2: libui application ID forwarding ── */

typedef struct ui_app_id_obs {
    int calls;
    wm_evt_shell_window_list_v2_t last;
    wm_shell_window_info_v2_t wins[WM_SHELL_MAX_WINDOWS];
} ui_app_id_obs_t;

static void ui_app_id_on_list_v2(wm_client_t *client,
                                 const wm_evt_shell_window_list_v2_t *ev,
                                 const wm_shell_window_info_v2_t *windows,
                                 void *user_data)
{
    (void)client;
    ui_app_id_obs_t *obs = (ui_app_id_obs_t *)user_data;
    if (!obs || !ev) return;
    obs->calls++;
    obs->last = *ev;
    if (ev->count > 0u && ev->count <= WM_SHELL_MAX_WINDOWS && windows) {
        memcpy(obs->wins, windows, (size_t)ev->count * sizeof(wm_shell_window_info_v2_t));
    }
}

static void ui_app_id_noop_build(ui_ctx_t *ctx, void *user_data)
{
    (void)ctx;
    (void)user_data;
}

typedef struct ui_old_wm_srv {
    int listen_fd;
    char sock_path[110];
    pthread_t thread;
} ui_old_wm_srv_t;

static void *ui_old_wm_srv_main(void *arg)
{
    ui_old_wm_srv_t *s = (ui_old_wm_srv_t *)arg;
    int cfd = accept(s->listen_fd, NULL, NULL);
    if (cfd < 0) return NULL;
    uint8_t rbuf[256];
    ssize_t n = recv(cfd, rbuf, sizeof(rbuf), 0);
    if (n > 0) {
        wm_evt_welcome_t wel;
        memset(&wel, 0, sizeof(wel));
        wel.server_version = WM_PROTO_VERSION;
        wel.capabilities = WM_CAP_CLIPBOARD | WM_CAP_LAYERS; /* old WM: no APP_ID */
        wel.screen_width = 1024u;
        wel.screen_height = 768u;
        wel.format = WM_FORMAT_XRGB8888;
        uint8_t wbuf[64];
        size_t wlen = 0u;
        if (wm_proto_encode_evt_welcome(wbuf, sizeof(wbuf), WM_PROTO_VERSION, 0u,
                                        &wel, &wlen) == 0) {
            (void)send(cfd, wbuf, wlen, MSG_NOSIGNAL);
        }
    }
    for (int i = 0; i < 200; ++i) {
        struct pollfd pfd = { .fd = cfd, .events = POLLIN };
        int pr = poll(&pfd, 1, 5);
        if (pr > 0) {
            ssize_t rn = recv(cfd, rbuf, sizeof(rbuf), 0);
            if (rn <= 0) break;
        }
    }
    close(cfd);
    return NULL;
}

static void test_ui_wm_app_id(void)
{
    TEST_SUITE("libui ui_wm_app_set_app_id forwards to v2 snapshots and tolerates old WM");
    wm_server_t *srv = (wm_server_t *)calloc(1, sizeof(*srv));
    assert_not_null(srv);
    wm_server_init(srv, 1024, 768);

    char sock_path[96];
    snprintf(sock_path, sizeof(sock_path), "/tmp/wm_e2e_appid_%d.sock", (int)getpid());
    unlink(sock_path);
    assert_eq(0, wm_server_listen(srv, sock_path));

    int sv[2] = { -1, -1 };
    assert_eq(0, socketpair(AF_UNIX, SOCK_STREAM, 0, sv));
    assert_eq(0, wm_server_attach_privileged_fd(srv, sv[0]));

    e2e_srv_ctx_t sctx = { .srv = srv, .stop = false };
    pthread_mutex_init(&sctx.mu, NULL);
    pthread_t th;
    assert_eq(0, pthread_create(&th, NULL, e2e_srv_thread, &sctx));

    wm_client_t *shell = wm_connect_fd(sv[1], NULL, NULL);
    assert_not_null(shell);
    assert_true(wm_client_has_capability(shell, WM_CAP_APP_ID));
    assert_true(wm_client_has_capability(shell, WM_CAP_SHELL_MGMT));
    ui_app_id_obs_t obs;
    memset(&obs, 0, sizeof(obs));
    assert_eq(0, wm_shell_set_window_list_v2_callback(shell, ui_app_id_on_list_v2, &obs));

    ui_wm_app_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.title = "PulseProbe";
    cfg.width = 320u;
    cfg.height = 200u;
    cfg.flags = WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE;
    cfg.socket_path = sock_path;
    cfg.extra_fd = -1;

    ui_wm_app_t *app = ui_wm_app_create(&cfg);
    assert_not_null(app);
    wm_client_t *app_cli = ui_wm_app_wm_client(app);
    assert_not_null(app_cli);
    assert_true(wm_client_has_capability(app_cli, WM_CAP_APP_ID));

    errno = 0;
    assert_eq(-1, ui_wm_app_set_app_id(NULL, "pulse"));
    assert_eq(EINVAL, errno);
    errno = 0;
    assert_eq(-1, ui_wm_app_set_app_id(app, "Bad!"));
    assert_eq(EINVAL, errno);

    assert_eq(0, ui_wm_app_set_app_id(app, "pulse"));

    for (int i = 0; i < 100; ++i) {
        int step = ui_wm_app_step_once(app, 0, ui_app_id_noop_build, NULL);
        assert_true(step >= 0);
        (void)wm_client_dispatch(shell);
        bool found = false;
        for (uint32_t j = 0; j < obs.last.count && j < WM_SHELL_MAX_WINDOWS; ++j) {
            if (strcmp(obs.wins[j].app_id, "pulse") == 0) {
                found = true;
                break;
            }
        }
        if (found) break;
        usleep(3000);
    }
    assert_true(obs.calls >= 1);
    const wm_shell_window_info_v2_t *found_win = NULL;
    for (uint32_t j = 0; j < obs.last.count && j < WM_SHELL_MAX_WINDOWS; ++j) {
        if (strcmp(obs.wins[j].app_id, "pulse") == 0) {
            found_win = &obs.wins[j];
            break;
        }
    }
    assert_not_null(found_win);
    assert_eq(1u, obs.last.count);
    assert_eq(0, strcmp(found_win->title, "PulseProbe"));

    ui_wm_app_destroy(app);
    wm_disconnect(shell);
    pthread_mutex_lock(&sctx.mu);
    sctx.stop = true;
    pthread_mutex_unlock(&sctx.mu);
    pthread_join(th, NULL);
    pthread_mutex_destroy(&sctx.mu);
    wm_server_shutdown(srv);
    unlink(sock_path);
    free(srv);

    /* Old WM without APP_ID capability: set_app_id returns ENOTSUP, window stays usable. */
    ui_old_wm_srv_t old;
    memset(&old, 0, sizeof(old));
    snprintf(old.sock_path, sizeof(old.sock_path), "/tmp/wm_old_appid_%d.sock", (int)getpid());
    unlink(old.sock_path);
    old.listen_fd = socket(AF_UNIX, SOCK_STREAM, 0);
    assert_true(old.listen_fd >= 0);
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", old.sock_path);
    assert_eq(0, bind(old.listen_fd, (struct sockaddr *)&addr, sizeof(addr)));
    assert_eq(0, listen(old.listen_fd, 1));
    assert_eq(0, pthread_create(&old.thread, NULL, ui_old_wm_srv_main, &old));

    ui_wm_app_config_t ocfg;
    memset(&ocfg, 0, sizeof(ocfg));
    ocfg.title = "OldWM";
    ocfg.width = 200u;
    ocfg.height = 150u;
    ocfg.socket_path = old.sock_path;
    ocfg.extra_fd = -1;
    ui_wm_app_t *oapp = ui_wm_app_create(&ocfg);
    assert_not_null(oapp);
    wm_client_t *ocli = ui_wm_app_wm_client(oapp);
    assert_not_null(ocli);
    assert_false(wm_client_has_capability(ocli, WM_CAP_APP_ID));
    errno = 0;
    assert_eq(-1, ui_wm_app_set_app_id(oapp, "pulse"));
    assert_eq(ENOTSUP, errno);
    assert_true(wm_client_is_connected(ocli));
    assert_eq(1, ui_wm_app_step_once(oapp, 0, ui_app_id_noop_build, NULL));
    assert_true(wm_client_is_connected(ocli));
    ui_wm_app_destroy(oapp);
    pthread_join(old.thread, NULL);
    close(old.listen_fd);
    unlink(old.sock_path);
}

HOST_CASE(HOSTTEST_SUITE_ID, test_ui_wm_app_id, NULL, test_ui_wm_app_id, NULL);

HOST_CASE(HOSTTEST_SUITE_ID, desktop_config_watch_sync_and_self_write_suppression, NULL, desktop_config_watch_sync_and_self_write_suppression, NULL);
HOST_CASE_MAIN(HOSTTEST_SUITE_ID)

