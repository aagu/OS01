/* @os01-test
 * id: test_wm_shell_protocol
 * layer: host
 * subsystem: gui
 * timing: strict
 * tier: pr
 * link: wm-suite
 * framework: none
 * scenarios: [gui.wm.shell_protocol]
 */
/* GUI-6C Phase 3: Privileged Shell FD injection, anti-escalation & Shell management protocol tests. */
#define HOSTTEST_SUITE_ID wm_shell_protocol
#include "test_framework.h"

#include "wm_server.h"
#include "wm/wm.h"
#include "wm/wm_proto_client_gen.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

static int send_all(int fd, const uint8_t *buf, size_t len)
{
    size_t off = 0;
    while (off < len) {
        ssize_t n = send(fd, buf + off, len - off, MSG_NOSIGNAL);
        if (n <= 0) {
            return -1;
        }
        off += (size_t)n;
    }
    return 0;
}

static int recv_frame(int fd, wm_msg_hdr_t *out_hdr, uint8_t *payload, size_t cap)
{
    uint8_t *hp = (uint8_t *)out_hdr;
    size_t got = 0;
    while (got < sizeof(*out_hdr)) {
        ssize_t n = recv(fd, hp + got, sizeof(*out_hdr) - got, 0);
        if (n <= 0) {
            return -1;
        }
        got += (size_t)n;
    }
    if (out_hdr->length > cap) {
        return -1;
    }
    got = 0;
    while (got < out_hdr->length) {
        ssize_t n = recv(fd, payload + got, out_hdr->length - got, 0);
        if (n <= 0) {
            return -1;
        }
        got += (size_t)n;
    }
    return 0;
}

static void pump_server(wm_server_t *srv, uint32_t client_idx)
{
    wm_server_handle_client_read(srv, client_idx);
    wm_server_flush_shell_events(srv);
    wm_server_flush_all(srv);
}

static void send_hello_and_pump(wm_server_t *srv, uint32_t client_idx, int cli_fd,
                                uint32_t caps, wm_evt_welcome_t *out_welcome)
{
    wm_req_hello_t req = {
        .client_version = WM_PROTO_VERSION,
        .capabilities = caps,
        .reserved0 = 0u,
        .reserved1 = 0u,
    };
    uint8_t buf[128];
    size_t len = 0;
    assert_eq(0, wm_proto_encode_req_hello(buf, sizeof(buf), WM_PROTO_VERSION, 0u, &req, &len));
    assert_eq(0, send_all(cli_fd, buf, len));
    pump_server(srv, client_idx);

    wm_msg_hdr_t hdr;
    uint8_t pl[256];
    assert_eq(0, recv_frame(cli_fd, &hdr, pl, sizeof(pl)));
    assert_eq((uint16_t)WM_EVT_WELCOME, hdr.type);
    assert_eq(0, wm_proto_decode_evt_welcome(pl, hdr.length, out_welcome));
}

static void test_privileged_fd_injection_and_anti_escalation(void)
{
    TEST_SUITE("Privileged FD single-slot, EBUSY, drop reset & UNIX anti-escalation");
    wm_server_t *srv = (wm_server_t *)calloc(1, sizeof(*srv));
    assert_not_null(srv);
    wm_server_init(srv, 1280, 720);
    assert_eq((uint32_t)WM_MAX_CLIENTS, srv->shell_client_idx);

    int sv1[2], sv2[2];
    assert_eq(0, socketpair(AF_UNIX, SOCK_STREAM, 0, sv1));
    assert_eq(0, socketpair(AF_UNIX, SOCK_STREAM, 0, sv2));

    /* First privileged attach succeeds on slot 0 */
    assert_eq(0, wm_server_attach_privileged_fd(srv, sv1[0]));
    assert_eq(0u, srv->shell_client_idx);
    assert_true(srv->clients[0].is_privileged_shell);

    /* Second privileged attach fails with EBUSY and does NOT close caller fd */
    errno = 0;
    assert_eq(-1, wm_server_attach_privileged_fd(srv, sv2[0]));
    assert_eq(EBUSY, errno);

    /* Handshake grants WM_CAP_SHELL_MGMT and immediately pushes initial snapshot */
    wm_evt_welcome_t w1;
    send_hello_and_pump(srv, 0u, sv1[1],
                        WM_CAP_SHM_FD | WM_CAP_LAYERS | WM_CAP_LAYER_V2 | WM_CAP_SHELL_MGMT, &w1);
    assert_true((w1.capabilities & WM_CAP_SHELL_MGMT) != 0u);
    assert_true((srv->clients[0].chan.negotiated_caps & WM_CAP_SHELL_MGMT) != 0u);

    wm_msg_hdr_t hdr;
    uint8_t pl[4096];
    assert_eq(0, recv_frame(sv1[1], &hdr, pl, sizeof(pl)));
    assert_eq((uint16_t)WM_EVT_SHELL_WINDOW_LIST, hdr.type);
    wm_evt_shell_window_list_view_t view;
    assert_eq(0, wm_proto_decode_evt_shell_window_list(pl, hdr.length, &view));
    assert_eq(1u, view.hdr.generation);
    assert_eq(0u, view.hdr.count);

    /* Ordinary non-privileged UNIX client requesting WM_CAP_SHELL_MGMT gets it stripped */
    char sock_path[128];
    snprintf(sock_path, sizeof(sock_path), "/tmp/wm-test-shell-priv-%d.sock", (int)getpid());
    unlink(sock_path);
    assert_eq(0, wm_server_listen(srv, sock_path));
    int ufd = socket(AF_UNIX, SOCK_STREAM, 0);
    assert_true(ufd >= 0);
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", sock_path);
    assert_eq(0, connect(ufd, (struct sockaddr *)&addr, sizeof(addr)));
    wm_server_accept_pending(srv);
    assert_true(srv->clients[1].in_use);
    assert_false(srv->clients[1].is_privileged_shell);

    wm_evt_welcome_t w2;
    send_hello_and_pump(srv, 1u, ufd,
                        WM_CAP_SHM_FD | WM_CAP_SHELL_MGMT, &w2);
    assert_eq(0u, (w2.capabilities & WM_CAP_SHELL_MGMT));
    assert_eq(0u, (srv->clients[1].chan.negotiated_caps & WM_CAP_SHELL_MGMT));

    /* Sending WM_REQ_SHELL_LIST_WINDOWS from unprivileged client -> WM_ERR_PROTOCOL */
    wm_req_shell_list_windows_t lreq = { .serial = 7u, .reserved = 0u };
    uint8_t fbuf[64];
    size_t flen = 0;
    assert_eq(0, wm_proto_encode_req_shell_list_windows(fbuf, sizeof(fbuf), WM_PROTO_VERSION, 0u, &lreq, &flen));
    assert_eq(0, send_all(ufd, fbuf, flen));
    pump_server(srv, 1u);
    assert_eq(0, recv_frame(ufd, &hdr, pl, sizeof(pl)));
    assert_eq((uint16_t)WM_EVT_ERROR, hdr.type);
    wm_evt_error_t eev;
    assert_eq(0, wm_proto_decode_evt_error(pl, hdr.length, &eev));
    assert_eq((uint32_t)WM_ERR_PROTOCOL, eev.code);

    /* Dropping privileged shell resets shell_client_idx and allows re-attach */
    wm_server_drop_client(srv, 0u);
    assert_eq((uint32_t)WM_MAX_CLIENTS, srv->shell_client_idx);
    assert_eq(0, wm_server_attach_privileged_fd(srv, sv2[0]));
    assert_eq(0u, srv->shell_client_idx);

    close(ufd);
    close(sv1[1]);
    close(sv2[1]);
    wm_server_shutdown(srv);
    unlink(sock_path);
    free(srv);
}

static void test_shell_actions_config_hotkeys_and_snapshots(void)
{
    TEST_SUITE("Shell snapshots, all 11 actions, atomic set_config & shell_hotkey");
    wm_server_t *srv = (wm_server_t *)calloc(1, sizeof(*srv));
    assert_not_null(srv);
    wm_server_init(srv, 1280, 720);

    int sv[2];
    assert_eq(0, socketpair(AF_UNIX, SOCK_STREAM, 0, sv));
    assert_eq(0, wm_server_attach_privileged_fd(srv, sv[0]));

    wm_evt_welcome_t wel;
    send_hello_and_pump(srv, 0u, sv[1], WM_CAP_SHELL_MGMT | WM_CAP_LAYERS | WM_CAP_LAYER_V2, &wel);

    wm_msg_hdr_t hdr;
    uint8_t pl[4096];
    /* Drain initial empty snapshot */
    assert_eq(0, recv_frame(sv[1], &hdr, pl, sizeof(pl)));
    assert_eq((uint16_t)WM_EVT_SHELL_WINDOW_LIST, hdr.type);

    /* Create two NORMAL windows + one TOP panel (TOP must NOT appear in snapshot) */
    wm_window_t *w1 = wm_scene_create_window(&srv->scene, 1u, 10u, 400u, 300u,
                                             WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE,
                                             "Alpha");
    wm_window_t *w2 = wm_scene_create_window(&srv->scene, 1u, 11u, 400u, 300u,
                                             WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE,
                                             "Beta");
    wm_req_create_layer_surface_v2_t top_req;
    memset(&top_req, 0, sizeof(top_req));
    top_req.surface_id = 12u; top_req.width = 1280u; top_req.height = 36u;
    top_req.layer = WM_LAYER_TOP; top_req.anchor = WM_LAYER_ANCHOR_TOP | WM_LAYER_ANCHOR_LEFT;
    wm_window_t *top = wm_scene_create_layer_window_v2(&srv->scene, 0u, &top_req);
    assert_not_null(w1);
    assert_not_null(w2);
    assert_not_null(top);
    wm_scene_mark_mapped(&srv->scene, w1->handle);
    wm_scene_mark_mapped(&srv->scene, w2->handle);
    wm_scene_mark_mapped(&srv->scene, top->handle);
    /* Coalesced single flush after multiple scene mutations */
    wm_server_flush_shell_events(srv);
    wm_server_flush_all(srv);

    assert_eq(0, recv_frame(sv[1], &hdr, pl, sizeof(pl)));
    assert_eq((uint16_t)WM_EVT_SHELL_WINDOW_LIST, hdr.type);
    wm_evt_shell_window_list_view_t view;
    assert_eq(0, wm_proto_decode_evt_shell_window_list(pl, hdr.length, &view));
    assert_eq(2u, view.hdr.generation);
    assert_eq(2u, view.hdr.count);
    /* MRU order: w2 on top of w1 */
    assert_eq(w2->handle, view.windows[0].handle);
    assert_eq(w1->handle, view.windows[1].handle);
    assert_eq(w2->handle, view.hdr.focused_handle);

    /* Action: ACTIVATE w1 -> w1 moves to index 0 */
    uint8_t fbuf[128];
    size_t flen = 0;
    wm_req_shell_window_action_t act = { .target_handle = w1->handle, .action = WM_SHELL_ACT_ACTIVATE };
    assert_eq(0, wm_proto_encode_req_shell_window_action(fbuf, sizeof(fbuf), WM_PROTO_VERSION, 0u, &act, &flen));
    assert_eq(0, send_all(sv[1], fbuf, flen));
    pump_server(srv, 0u);
    assert_eq(0, recv_frame(sv[1], &hdr, pl, sizeof(pl)));
    assert_eq((uint16_t)WM_EVT_SHELL_WINDOW_LIST, hdr.type);
    assert_eq(0, wm_proto_decode_evt_shell_window_list(pl, hdr.length, &view));
    assert_eq(w1->handle, view.hdr.focused_handle);
    assert_eq(w1->handle, view.windows[0].handle);

    /* Action: MINIMIZE w1, then RESTORE w1 */
    act.action = WM_SHELL_ACT_MINIMIZE;
    assert_eq(0, wm_proto_encode_req_shell_window_action(fbuf, sizeof(fbuf), WM_PROTO_VERSION, 0u, &act, &flen));
    assert_eq(0, send_all(sv[1], fbuf, flen));
    pump_server(srv, 0u);
    assert_true(w1->minimized);
    assert_eq(0, recv_frame(sv[1], &hdr, pl, sizeof(pl))); /* snapshot */

    act.action = WM_SHELL_ACT_RESTORE;
    assert_eq(0, wm_proto_encode_req_shell_window_action(fbuf, sizeof(fbuf), WM_PROTO_VERSION, 0u, &act, &flen));
    assert_eq(0, send_all(sv[1], fbuf, flen));
    pump_server(srv, 0u);
    assert_false(w1->minimized);
    assert_eq(0, recv_frame(sv[1], &hdr, pl, sizeof(pl)));

    /* Actions: TOGGLE_MAXIMIZE, TILE_LEFT, TILE_RIGHT, TOGGLE_FULLSCREEN */
    act.action = WM_SHELL_ACT_TOGGLE_MAXIMIZE;
    assert_eq(0, wm_proto_encode_req_shell_window_action(fbuf, sizeof(fbuf), WM_PROTO_VERSION, 0u, &act, &flen));
    assert_eq(0, send_all(sv[1], fbuf, flen));
    pump_server(srv, 0u);
    assert_eq((int)WM_WIN_MODE_MAXIMIZED, (int)w1->mode);
    assert_eq(0, recv_frame(sv[1], &hdr, pl, sizeof(pl)));

    act.action = WM_SHELL_ACT_TILE_LEFT;
    assert_eq(0, wm_proto_encode_req_shell_window_action(fbuf, sizeof(fbuf), WM_PROTO_VERSION, 0u, &act, &flen));
    assert_eq(0, send_all(sv[1], fbuf, flen));
    pump_server(srv, 0u);
    assert_eq((int)WM_WIN_MODE_TILED_LEFT, (int)w1->mode);
    assert_eq(0, recv_frame(sv[1], &hdr, pl, sizeof(pl)));

    act.action = WM_SHELL_ACT_TILE_RIGHT;
    assert_eq(0, wm_proto_encode_req_shell_window_action(fbuf, sizeof(fbuf), WM_PROTO_VERSION, 0u, &act, &flen));
    assert_eq(0, send_all(sv[1], fbuf, flen));
    pump_server(srv, 0u);
    assert_eq((int)WM_WIN_MODE_TILED_RIGHT, (int)w1->mode);
    assert_eq(0, recv_frame(sv[1], &hdr, pl, sizeof(pl)));

    act.action = WM_SHELL_ACT_TOGGLE_FULLSCREEN;
    assert_eq(0, wm_proto_encode_req_shell_window_action(fbuf, sizeof(fbuf), WM_PROTO_VERSION, 0u, &act, &flen));
    assert_eq(0, send_all(sv[1], fbuf, flen));
    pump_server(srv, 0u);
    assert_eq((int)WM_WIN_MODE_FULLSCREEN, (int)w1->mode);
    assert_eq(0, recv_frame(sv[1], &hdr, pl, sizeof(pl)));

    /* TOGGLE_COMPACT_SPLIT in Desktop form factor -> strict no-op */
    assert_eq((int)WM_FORM_DESKTOP, (int)srv->scene.form_factor);
    assert_false(srv->scene.compact_split);
    act.target_handle = 0u;
    act.action = WM_SHELL_ACT_TOGGLE_COMPACT_SPLIT;
    assert_eq(0, wm_proto_encode_req_shell_window_action(fbuf, sizeof(fbuf), WM_PROTO_VERSION, 0u, &act, &flen));
    assert_eq(0, send_all(sv[1], fbuf, flen));
    pump_server(srv, 0u);
    assert_false(srv->scene.compact_split);

    /* Action error cases: non-NORMAL layer -> WM_ERR_INVALID_ARG; missing handle -> WM_ERR_INVALID_OBJECT */
    act.target_handle = top->handle;
    act.action = WM_SHELL_ACT_CLOSE;
    assert_eq(0, wm_proto_encode_req_shell_window_action(fbuf, sizeof(fbuf), WM_PROTO_VERSION, 0u, &act, &flen));
    assert_eq(0, send_all(sv[1], fbuf, flen));
    pump_server(srv, 0u);
    assert_eq(0, recv_frame(sv[1], &hdr, pl, sizeof(pl)));
    assert_eq((uint16_t)WM_EVT_ERROR, hdr.type);
    wm_evt_error_t eev;
    assert_eq(0, wm_proto_decode_evt_error(pl, hdr.length, &eev));
    assert_eq((uint32_t)WM_ERR_INVALID_ARG, eev.code);

    act.target_handle = 999u;
    assert_eq(0, wm_proto_encode_req_shell_window_action(fbuf, sizeof(fbuf), WM_PROTO_VERSION, 0u, &act, &flen));
    assert_eq(0, send_all(sv[1], fbuf, flen));
    pump_server(srv, 0u);
    assert_eq(0, recv_frame(sv[1], &hdr, pl, sizeof(pl)));
    assert_eq((uint16_t)WM_EVT_ERROR, hdr.type);
    assert_eq(0, wm_proto_decode_evt_error(pl, hdr.length, &eev));
    assert_eq((uint32_t)WM_ERR_INVALID_OBJECT, eev.code);

    /* SHOW_DESKTOP & CLOSE_ALL */
    act.target_handle = 0u;
    act.action = WM_SHELL_ACT_SHOW_DESKTOP;
    assert_eq(0, wm_proto_encode_req_shell_window_action(fbuf, sizeof(fbuf), WM_PROTO_VERSION, 0u, &act, &flen));
    assert_eq(0, send_all(sv[1], fbuf, flen));
    pump_server(srv, 0u);
    assert_true(w1->minimized && w2->minimized);
    assert_eq(0, recv_frame(sv[1], &hdr, pl, sizeof(pl)));
    assert_eq(0, wm_proto_decode_evt_shell_window_list(pl, hdr.length, &view));
    assert_true((view.hdr.flags & WM_SHELL_STATE_SHOW_DESKTOP) != 0u);

    /* Atomic set_config: invalid theme_seed rejects whole request without changing scale_pct */
    wm_req_shell_set_config_t cfg = {
        .field_mask = WM_SHELL_CFG_SCALE | WM_SHELL_CFG_THEME_SEED,
        .scale_pct = 150u,
        .theme_seed = 99u,
        .dark_mode = 0u,
        .focus_ring_dp = 0u,
        .reserved = 0u,
    };
    assert_eq(0, wm_proto_encode_req_shell_set_config(fbuf, sizeof(fbuf), WM_PROTO_VERSION, 0u, &cfg, &flen));
    assert_eq(0, send_all(sv[1], fbuf, flen));
    pump_server(srv, 0u);
    assert_eq(100u, srv->scene.scale_pct);
    assert_eq(0, recv_frame(sv[1], &hdr, pl, sizeof(pl)));
    assert_eq((uint16_t)WM_EVT_ERROR, hdr.type);

    /* Valid set_config: scale 150% -> COMPACT + dark_mode=1 + seed=CLAY + focus_ring=2 */
    cfg.field_mask = WM_SHELL_CFG_SCALE | WM_SHELL_CFG_THEME_SEED |
                     WM_SHELL_CFG_DARK_MODE | WM_SHELL_CFG_FOCUS_RING;
    cfg.scale_pct = 150u;
    cfg.theme_seed = (uint32_t)GFX_SEED_CLAY;
    cfg.dark_mode = 1u;
    cfg.focus_ring_dp = 2u;
    assert_eq(0, wm_proto_encode_req_shell_set_config(fbuf, sizeof(fbuf), WM_PROTO_VERSION, 0u, &cfg, &flen));
    assert_eq(0, send_all(sv[1], fbuf, flen));
    pump_server(srv, 0u);
    assert_eq(150u, srv->scene.scale_pct);
    assert_eq((int)WM_FORM_COMPACT, (int)srv->scene.form_factor);
    assert_true(srv->scene.dark_mode);
    assert_eq((int)GFX_SEED_CLAY, (int)srv->scene.theme_seed);
    assert_eq(2u, srv->scene.focus_ring_dp);
    assert_eq(0, recv_frame(sv[1], &hdr, pl, sizeof(pl)));
    assert_eq((uint16_t)WM_EVT_SHELL_WINDOW_LIST, hdr.type);
    assert_eq(0, wm_proto_decode_evt_shell_window_list(pl, hdr.length, &view));
    assert_eq(150u, view.hdr.scale_pct);
    assert_eq((uint32_t)WM_FORM_COMPACT, view.hdr.form_factor);
    assert_true((view.hdr.flags & WM_SHELL_STATE_DARK_MODE) != 0u);

    /* Now in COMPACT: TOGGLE_COMPACT_SPLIT succeeds */
    act.target_handle = 0u;
    act.action = WM_SHELL_ACT_TOGGLE_COMPACT_SPLIT;
    assert_eq(0, wm_proto_encode_req_shell_window_action(fbuf, sizeof(fbuf), WM_PROTO_VERSION, 0u, &act, &flen));
    assert_eq(0, send_all(sv[1], fbuf, flen));
    pump_server(srv, 0u);
    assert_true(srv->scene.compact_split);
    assert_eq(0, recv_frame(sv[1], &hdr, pl, sizeof(pl)));

    /* Global hotkeys Super+Space & Super+Tab emit WM_EVT_SHELL_HOTKEY */
    wm_evt_key_t k_space = {
        .physical_key = 0x39u,
        .modifiers = WM_MOD_LSUPER_BIT,
        .codepoint = ' ',
        .action = WM_KEY_DOWN,
        .reserved = 0u,
    };
    wm_scene_handle_key(&srv->scene, &k_space);
    wm_server_flush_all(srv);
    assert_eq(0, recv_frame(sv[1], &hdr, pl, sizeof(pl)));
    assert_eq((uint16_t)WM_EVT_SHELL_HOTKEY, hdr.type);
    wm_evt_shell_hotkey_t hkev;
    assert_eq(0, wm_proto_decode_evt_shell_hotkey(pl, hdr.length, &hkev));
    assert_eq((uint32_t)WM_SHELL_HK_LAUNCHER, hkev.hotkey);

    wm_evt_key_t k_tab = {
        .physical_key = 0x0Fu,
        .modifiers = WM_MOD_LSUPER_BIT,
        .codepoint = '\t',
        .action = WM_KEY_DOWN,
        .reserved = 0u,
    };
    wm_scene_handle_key(&srv->scene, &k_tab);
    wm_server_flush_all(srv);
    assert_eq(0, recv_frame(sv[1], &hdr, pl, sizeof(pl)));
    assert_eq((uint16_t)WM_EVT_SHELL_HOTKEY, hdr.type);
    assert_eq(0, wm_proto_decode_evt_shell_hotkey(pl, hdr.length, &hkev));
    assert_eq((uint32_t)WM_SHELL_HK_OVERVIEW, hkev.hotkey);

    close(sv[1]);
    wm_server_shutdown(srv);
    free(srv);
}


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

typedef struct e2e_shell_cb_state {
    int list_calls;
    wm_evt_shell_window_list_t last_list;
    wm_shell_window_info_t last_wins[WM_SHELL_MAX_WINDOWS];
    int hotkey_calls;
    uint32_t last_hotkey;
    int dismiss_calls;
    uint32_t last_dismiss_reason;
    int pointer_calls;
} e2e_shell_cb_state_t;

static void e2e_on_list(wm_client_t *client,
                        const wm_evt_shell_window_list_t *ev,
                        const wm_shell_window_info_t *windows,
                        void *user_data)
{
    (void)client;
    e2e_shell_cb_state_t *st = (e2e_shell_cb_state_t *)user_data;
    st->list_calls++;
    st->last_list = *ev;
    if (ev->count > 0u && ev->count <= WM_SHELL_MAX_WINDOWS && windows) {
        memcpy(st->last_wins, windows, (size_t)ev->count * sizeof(wm_shell_window_info_t));
    }
}

static void e2e_on_hotkey(wm_client_t *client,
                          const wm_evt_shell_hotkey_t *ev,
                          void *user_data)
{
    (void)client;
    e2e_shell_cb_state_t *st = (e2e_shell_cb_state_t *)user_data;
    st->hotkey_calls++;
    st->last_hotkey = ev->hotkey;
}

static void e2e_on_dismiss(wm_surface_t *surface,
                           uint32_t reason,
                           void *user_data)
{
    (void)surface;
    e2e_shell_cb_state_t *st = (e2e_shell_cb_state_t *)user_data;
    st->dismiss_calls++;
    st->last_dismiss_reason = reason;
}

static void e2e_on_pointer(wm_surface_t *surface,
                           const wm_evt_pointer_t *ev,
                           void *user_data)
{
    (void)surface;
    (void)ev;
    e2e_shell_cb_state_t *st = (e2e_shell_cb_state_t *)user_data;
    st->pointer_calls++;
}

static void test_libwm_client_e2e_shell_and_input_rect(void)
{
    wm_server_t *srv = (wm_server_t *)calloc(1, sizeof(*srv));
    assert_not_null(srv);
    wm_server_init(srv, 1024u, 768u);

    char sock_path[96];
    snprintf(sock_path, sizeof(sock_path), "/tmp/wm_e2e_6c_%d.sock", (int)getpid());
    assert_eq(0, wm_server_listen(srv, sock_path));

    int sv[2] = {-1, -1};
    assert_eq(0, socketpair(AF_UNIX, SOCK_STREAM, 0, sv));
    assert_eq(0, wm_server_attach_privileged_fd(srv, sv[0]));

    e2e_srv_ctx_t sctx;
    memset(&sctx, 0, sizeof(sctx));
    sctx.srv = srv;
    pthread_mutex_init(&sctx.mu, NULL);
    pthread_t th;
    assert_eq(0, pthread_create(&th, NULL, e2e_srv_thread, &sctx));

    /* 1. Privileged shell connects via wm_connect_fd() and negotiates WM_CAP_SHELL_MGMT. */
    e2e_shell_cb_state_t sh_st;
    memset(&sh_st, 0, sizeof(sh_st));
    wm_callbacks_t sh_cb;
    memset(&sh_cb, 0, sizeof(sh_cb));
    sh_cb.on_shell_window_list = e2e_on_list;
    sh_cb.on_shell_hotkey = e2e_on_hotkey;
    sh_cb.on_dismiss = e2e_on_dismiss;
    sh_cb.on_pointer = e2e_on_pointer;

    wm_client_t *shell = wm_connect_fd(sv[1], &sh_cb, &sh_st);
    assert_not_null(shell);
    assert_true(wm_client_has_capability(shell, WM_CAP_SHELL_MGMT));
    assert_true(wm_client_has_capability(shell, WM_CAP_LAYER_V2));

    /* Initial window list snapshot arrives on dispatch. */
    for (int i = 0; i < 50 && sh_st.list_calls == 0; ++i) {
        assert_eq(0, wm_client_dispatch(shell));
        if (sh_st.list_calls == 0) usleep(5000);
    }
    assert_true(sh_st.list_calls >= 1);
    assert_eq(0u, sh_st.last_list.count);
    assert_eq(1u, sh_st.last_list.generation);

    /* 2. Ordinary client via wm_connect() does NOT get WM_CAP_SHELL_MGMT and
     *    local wm_shell_* calls return -1 with errno=ENOTSUP. */
    wm_client_t *app = wm_connect(sock_path, NULL, NULL);
    assert_not_null(app);
    assert_false(wm_client_has_capability(app, WM_CAP_SHELL_MGMT));
    errno = 0;
    assert_eq(-1, wm_shell_list_windows(app, 1u));
    assert_eq(ENOTSUP, errno);
    errno = 0;
    assert_eq(-1, wm_shell_window_action(app, 0u, WM_SHELL_ACT_SHOW_DESKTOP));
    assert_eq(ENOTSUP, errno);
    wm_req_shell_set_config_t cfg_tmp;
    memset(&cfg_tmp, 0, sizeof(cfg_tmp));
    cfg_tmp.field_mask = WM_SHELL_CFG_DARK_MODE;
    cfg_tmp.dark_mode = 1u;
    errno = 0;
    assert_eq(-1, wm_shell_set_config(app, &cfg_tmp));
    assert_eq(ENOTSUP, errno);

    /* App creates & commits a NORMAL window -> shell receives updated list. */
    wm_surface_t *app_surf = wm_surface_create(app, 300u, 200u,
                                               WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE,
                                               "Browser");
    assert_not_null(app_surf);
    wm_buffer_t buf;
    assert_eq(0, wm_surface_acquire_buffer(app_surf, &buf));
    assert_eq(0, wm_surface_commit(app_surf, &buf));
    assert_eq(0, wm_client_roundtrip(app, 1000));

    for (int i = 0; i < 50 && sh_st.last_list.count != 1u; ++i) {
        assert_eq(0, wm_client_dispatch(shell));
        if (sh_st.last_list.count != 1u) usleep(5000);
    }
    assert_eq(1u, sh_st.last_list.count);
    assert_str_eq("Browser", sh_st.last_wins[0].title);
    uint32_t win_h = sh_st.last_wins[0].handle;

    /* 3. Shell invokes wm_shell_window_action(MINIMIZE) & wm_shell_set_config(). */
    int prev_lists = sh_st.list_calls;
    assert_eq(0, wm_shell_window_action(shell, win_h, WM_SHELL_ACT_MINIMIZE));
    assert_eq(0, wm_client_roundtrip(shell, 1000));
    for (int i = 0; i < 50 && sh_st.list_calls == prev_lists; ++i) {
        assert_eq(0, wm_client_dispatch(shell));
        if (sh_st.list_calls == prev_lists) usleep(5000);
    }
    assert_true((sh_st.last_wins[0].flags & WM_SHELL_WIN_MINIMIZED) != 0u);

    prev_lists = sh_st.list_calls;
    assert_eq(0, wm_shell_set_config(shell, &cfg_tmp));
    assert_eq(0, wm_client_roundtrip(shell, 1000));
    for (int i = 0; i < 50 && sh_st.list_calls == prev_lists; ++i) {
        assert_eq(0, wm_client_dispatch(shell));
        if (sh_st.list_calls == prev_lists) usleep(5000);
    }
    assert_true((sh_st.last_list.flags & WM_SHELL_STATE_DARK_MODE) != 0u);

    /* Explicit wm_shell_list_windows() forces a fresh snapshot. */
    prev_lists = sh_st.list_calls;
    assert_eq(0, wm_shell_list_windows(shell, 99u));
    assert_eq(0, wm_client_roundtrip(shell, 1000));
    for (int i = 0; i < 50 && sh_st.list_calls == prev_lists; ++i) {
        assert_eq(0, wm_client_dispatch(shell));
        if (sh_st.list_calls == prev_lists) usleep(5000);
    }
    assert_true(sh_st.list_calls > prev_lists);

    /* 4. Shell creates AUTO_DISMISS Overlay + sets custom input_rect via libwm. */
    wm_layer_params_t ov_params;
    memset(&ov_params, 0, sizeof(ov_params));
    ov_params.layer = WM_LAYER_OVERLAY;
    ov_params.flags = WM_SURFACE_FLAG_AUTO_DISMISS;
    ov_params.anchor = WM_LAYER_ANCHOR_TOP | WM_LAYER_ANCHOR_LEFT;
    ov_params.margin_top = 50u;
    ov_params.margin_left = 50u;
    ov_params.keyboard_interactivity = WM_KEYBOARD_ON_DEMAND;
    wm_surface_t *ov = wm_surface_create_layer_ex(shell, 200u, 200u, &ov_params, "Menu");
    assert_not_null(ov);
    assert_eq(0, wm_surface_acquire_buffer(ov, &buf));
    assert_eq(0, wm_surface_commit(ov, &buf));
    assert_eq(0, wm_surface_set_input_rect(ov, true, 10u, 10u, 80u, 80u));
    assert_eq(0, wm_client_roundtrip(shell, 1000));

    /* Outside click (at 10,10 screen coords, outside overlay frame 50..250) triggers on_dismiss. */
    pthread_mutex_lock(&sctx.mu);
    wm_scene_handle_pointer_at(&srv->scene, 10, 10, 0x01u, 0x01u, 0, 0u);
    wm_scene_handle_pointer_at(&srv->scene, 10, 10, 0x00u, 0x01u, 0, 0u);
    wm_evt_key_t hk = {
        .physical_key = 0x39u,
        .modifiers = WM_MOD_LSUPER_BIT,
        .codepoint = ' ',
        .action = WM_KEY_DOWN,
        .reserved = 0u,
    };
    wm_scene_handle_key(&srv->scene, &hk);
    wm_server_flush_all(srv);
    pthread_mutex_unlock(&sctx.mu);

    for (int i = 0; i < 50 && (sh_st.dismiss_calls == 0 || sh_st.hotkey_calls == 0); ++i) {
        assert_eq(0, wm_client_dispatch(shell));
        if (sh_st.dismiss_calls == 0 || sh_st.hotkey_calls == 0) usleep(5000);
    }
    assert_eq(1, sh_st.dismiss_calls);
    assert_eq((uint32_t)WM_DISMISS_OUTSIDE_CLICK, sh_st.last_dismiss_reason);
    assert_eq(1, sh_st.hotkey_calls);
    assert_eq((uint32_t)WM_SHELL_HK_LAUNCHER, sh_st.last_hotkey);

    wm_surface_destroy(ov);
    wm_surface_destroy(app_surf);
    wm_disconnect(app);
    wm_disconnect(shell);

    pthread_mutex_lock(&sctx.mu);
    sctx.stop = true;
    pthread_mutex_unlock(&sctx.mu);
    pthread_join(th, NULL);
    pthread_mutex_destroy(&sctx.mu);

    wm_server_shutdown(srv);
    free(srv);
    unlink(sock_path);
}

/* ── GUI app catalog Task 1: WM_CAP_APP_ID negotiation & v2 snapshots ── */

static int appid_proto_connect_unix(const char *path)
{
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    assert_true(fd >= 0);
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
    assert_eq(0, connect(fd, (struct sockaddr *)&addr, sizeof(addr)));
    return fd;
}

static void appid_proto_send(int fd, uint16_t version, uint16_t type, uint32_t obj,
                             const void *payload, uint32_t len)
{
    uint8_t buf[sizeof(wm_msg_hdr_t) + 512u];
    size_t out = 0;
    assert_eq(0, wm_proto_encode_frame_ex(buf, sizeof(buf), version, type, obj,
                                          payload, len, &out));
    if (type == 0x001Au) {
    }
    int sr = send_all(fd, buf, out);
    if (type == 0x001Au) {
    }
    assert_eq(0, sr);
}

static void appid_proto_expect_error(int fd, uint32_t code, uint16_t req_type)
{
    wm_msg_hdr_t hdr;
    uint8_t pl[256];
    for (int attempt = 0; attempt < 8; ++attempt) {
        assert_eq(0, recv_frame(fd, &hdr, pl, sizeof(pl)));
        if (hdr.type == WM_EVT_FOCUS || hdr.type == WM_EVT_CONFIGURE) {
            continue;
        }
        assert_eq((uint16_t)WM_EVT_ERROR, hdr.type);
        wm_evt_error_t ev;
        assert_eq(0, wm_proto_decode_evt_error(pl, hdr.length, &ev));
        assert_eq(code, ev.code);
        assert_eq(req_type, ev.req_type);
        return;
    }
    assert_true(false);
}

static void appid_proto_recv_v2(int fd, wm_evt_shell_window_list_v2_t *out_hdr,
                                wm_shell_window_info_v2_t *out_wins, uint32_t cap)
{
    wm_msg_hdr_t hdr;
    static uint8_t pl[4096];
    assert_eq(0, recv_frame(fd, &hdr, pl, sizeof(pl)));
    assert_eq((uint16_t)WM_EVT_SHELL_WINDOW_LIST_V2, hdr.type);
    wm_evt_shell_window_list_v2_view_t view;
    assert_eq(0, wm_proto_decode_evt_shell_window_list_v2(pl, hdr.length, &view));
    *out_hdr = view.hdr;
    uint32_t n = view.hdr.count;
    if (n > cap) {
        n = cap;
    }
    if (n > 0u && out_wins) {
        memcpy(out_wins, view.windows, (size_t)n * sizeof(*out_wins));
    }
}

static const wm_shell_window_info_v2_t *appid_find_win_ext(
    const wm_shell_window_info_v2_t *wins, uint32_t count, uint32_t handle)
{
    for (uint32_t i = 0; i < count; ++i) {
        if (wins[i].handle == handle) {
            return &wins[i];
        }
    }
    return NULL;
}

typedef struct appid_v2_cb_state {
    int calls;
    wm_evt_shell_window_list_v2_t last;
    wm_shell_window_info_v2_t wins[WM_SHELL_MAX_WINDOWS];
    void *last_user_data;
} appid_v2_cb_state_t;

static void appid_cb_v2(wm_client_t *client,
                        const wm_evt_shell_window_list_v2_t *ev,
                        const wm_shell_window_info_v2_t *windows,
                        void *user_data)
{
    (void)client;
    appid_v2_cb_state_t *st = (appid_v2_cb_state_t *)user_data;
    st->calls++;
    st->last = *ev;
    st->last_user_data = user_data;
    if (ev->count > 0u && ev->count <= WM_SHELL_MAX_WINDOWS && windows) {
        memcpy(st->wins, windows, (size_t)ev->count * sizeof(wm_shell_window_info_v2_t));
    }
}

static void test_app_id_negotiation(void)
{
    TEST_SUITE("WM_CAP_APP_ID negotiation, v2 snapshots & legacy compatibility");
    wm_server_t *srv = (wm_server_t *)calloc(1, sizeof(*srv));
    assert_not_null(srv);
    wm_server_init(srv, 1280, 720);

    char sock_path[128];
    snprintf(sock_path, sizeof(sock_path), "/tmp/wm-test-appid-%d.sock", (int)getpid());
    unlink(sock_path);
    assert_eq(0, wm_server_listen(srv, sock_path));
    assert_eq(0, wm_server_listen_tcp(srv, "127.0.0.1:0"));
    uint16_t tcp_port = srv->tcp_listen_port;
    assert_true(tcp_port > 0u);

    /* 1. Legacy privileged shell: old HELLO without APP_ID */
    int sv1[2];
    assert_eq(0, socketpair(AF_UNIX, SOCK_STREAM, 0, sv1));
    assert_eq(0, wm_server_attach_privileged_fd(srv, sv1[0]));
    assert_eq(0u, srv->shell_client_idx);
    wm_evt_welcome_t wel;
    send_hello_and_pump(srv, 0u, sv1[1],
                        WM_CAP_SHM_FD | WM_CAP_LAYERS | WM_CAP_LAYER_V2 | WM_CAP_SHELL_MGMT,
                        &wel);
    assert_eq(0u, (wel.capabilities & WM_CAP_APP_ID));

    wm_msg_hdr_t hdr;
    uint8_t pl[4096];
    assert_eq(0, recv_frame(sv1[1], &hdr, pl, sizeof(pl)));
    assert_eq((uint16_t)WM_EVT_SHELL_WINDOW_LIST, hdr.type);
    wm_evt_shell_window_list_view_t v1view;
    assert_eq(0, wm_proto_decode_evt_shell_window_list(pl, hdr.length, &v1view));
    assert_eq(0u, v1view.hdr.count);

    wm_req_set_app_id_t sreq;
    memset(&sreq, 0, sizeof(sreq));
    memcpy(sreq.app_id, "pulse", 6u);
    appid_proto_send(sv1[1], WM_PROTO_VERSION, WM_REQ_SET_APP_ID, 1u,
                     &sreq, sizeof(sreq));
    pump_server(srv, 0u);
    appid_proto_expect_error(sv1[1], WM_ERR_PROTOCOL, WM_REQ_SET_APP_ID);

    /* 2. Ordinary client A: new HELLO with APP_ID; SHELL_MGMT stripped */
    int a_fd = appid_proto_connect_unix(sock_path);
    wm_server_accept_pending(srv);
    assert_true(srv->clients[1].in_use && !srv->clients[1].is_privileged_shell);
    wm_evt_welcome_t wa;
    send_hello_and_pump(srv, 1u, a_fd,
                        WM_CAP_SHM_FD | WM_CAP_LAYERS | WM_CAP_LAYER_V2 |
                        WM_CAP_SHELL_MGMT | WM_CAP_APP_ID, &wa);
    assert_true((wa.capabilities & WM_CAP_APP_ID) != 0u);
    assert_eq(0u, (wa.capabilities & WM_CAP_SHELL_MGMT));
    assert_true((srv->clients[1].chan.negotiated_caps & WM_CAP_APP_ID) != 0u);
    struct pollfd pfd = { .fd = a_fd, .events = POLLIN };
    assert_true(poll(&pfd, 1, 20) == 0);

    /* 3. Old ordinary client B: HELLO without APP_ID */
    int b_fd = appid_proto_connect_unix(sock_path);
    wm_server_accept_pending(srv);
    assert_true(srv->clients[2].in_use);
    wm_evt_welcome_t wb;
    send_hello_and_pump(srv, 2u, b_fd,
                        WM_CAP_SHM_FD | WM_CAP_LAYERS | WM_CAP_LAYER_V2, &wb);
    assert_eq(0u, (wb.capabilities & WM_CAP_APP_ID));

    /* A creates a normal window and marks it mapped */
    wm_req_create_surface_t cs;
    memset(&cs, 0, sizeof(cs));
    cs.surface_id = 10u;
    cs.width = 320u;
    cs.height = 200u;
    cs.flags = WM_SURFACE_FLAG_DECORATED;
    memcpy(cs.title, "PulseWin", 9u);
    appid_proto_send(a_fd, WM_PROTO_VERSION, WM_REQ_CREATE_SURFACE, 0u,
                     &cs, sizeof(cs));
    pump_server(srv, 1u);
    wm_window_t *wa_win = wm_scene_find_by_client_surface(&srv->scene, 1u, 10u);
    assert_not_null(wa_win);
    uint32_t old_handle = wa_win->handle;
    wm_scene_mark_mapped(&srv->scene, wa_win->handle);
    pump_server(srv, 1u);
    assert_eq(0, recv_frame(sv1[1], &hdr, pl, sizeof(pl)));
    assert_eq((uint16_t)WM_EVT_SHELL_WINDOW_LIST, hdr.type);
    assert_eq(0, wm_proto_decode_evt_shell_window_list(pl, hdr.length, &v1view));
    assert_eq(1u, v1view.hdr.count);
    assert_eq(0, strcmp(v1view.windows[0].title, "PulseWin"));

    /* A declares its app id; legacy shell still gets v1 layout */
    appid_proto_send(a_fd, WM_PROTO_VERSION, WM_REQ_SET_APP_ID, 10u,
                     &sreq, sizeof(sreq));
    pump_server(srv, 1u);
    assert_eq(0, strcmp(wa_win->app_id, "pulse"));
    assert_eq(0, recv_frame(sv1[1], &hdr, pl, sizeof(pl)));
    assert_eq((uint16_t)WM_EVT_SHELL_WINDOW_LIST, hdr.type);
    assert_eq(0, wm_proto_decode_evt_shell_window_list(pl, hdr.length, &v1view));
    assert_eq(1u, v1view.hdr.count);

    /* B creates a normal window without declaring an app id */
    memset(&cs, 0, sizeof(cs));
    cs.surface_id = 20u;
    cs.width = 280u;
    cs.height = 180u;
    cs.flags = WM_SURFACE_FLAG_DECORATED;
    memcpy(cs.title, "OldWin", 7u);
    appid_proto_send(b_fd, WM_PROTO_VERSION, WM_REQ_CREATE_SURFACE, 0u,
                     &cs, sizeof(cs));
    pump_server(srv, 2u);
    wm_window_t *wb_win = wm_scene_find_by_client_surface(&srv->scene, 2u, 20u);
    assert_not_null(wb_win);
    wm_scene_mark_mapped(&srv->scene, wb_win->handle);
    pump_server(srv, 2u);
    assert_eq(0, recv_frame(sv1[1], &hdr, pl, sizeof(pl)));
    assert_eq((uint16_t)WM_EVT_SHELL_WINDOW_LIST, hdr.type);
    assert_eq(0, wm_proto_decode_evt_shell_window_list(pl, hdr.length, &v1view));
    assert_eq(2u, v1view.hdr.count);

    /* Cross-client declaration rejected (A targets B's surface) */
    appid_proto_send(a_fd, WM_PROTO_VERSION, WM_REQ_SET_APP_ID, 20u,
                     &sreq, sizeof(sreq));
    pump_server(srv, 1u);
    appid_proto_expect_error(a_fd, WM_ERR_INVALID_OBJECT, WM_REQ_SET_APP_ID);
    assert_eq(0u, wb_win->app_id[0]);

    /* Layer window rejects declaration */
    wm_req_create_layer_surface_v2_t lreq;
    memset(&lreq, 0, sizeof(lreq));
    lreq.surface_id = 11u;
    lreq.width = 1280u;
    lreq.height = 36u;
    lreq.layer = WM_LAYER_TOP;
    memcpy(lreq.title, "Panel", 6u);
    lreq.anchor = WM_LAYER_ANCHOR_TOP | WM_LAYER_ANCHOR_LEFT;
    lreq.keyboard_interactivity = WM_KEYBOARD_NONE;
    appid_proto_send(a_fd, WM_PROTO_VERSION, WM_REQ_CREATE_LAYER_SURFACE_V2, 0u,
                     &lreq, sizeof(lreq));
    pump_server(srv, 1u);
    wm_window_t *layer_win = wm_scene_find_by_client_surface(&srv->scene, 1u, 11u);
    assert_not_null(layer_win);
    appid_proto_send(a_fd, WM_PROTO_VERSION, WM_REQ_SET_APP_ID, 11u,
                     &sreq, sizeof(sreq));
    pump_server(srv, 1u);
    appid_proto_expect_error(a_fd, WM_ERR_INVALID_ARG, WM_REQ_SET_APP_ID);
    assert_eq(0u, layer_win->app_id[0]);

    /* 4. New privileged shell with APP_ID receives mixed v2 snapshot */
    wm_server_drop_client(srv, 0u);
    assert_eq((uint32_t)WM_MAX_CLIENTS, srv->shell_client_idx);
    close(sv1[1]);
    int sv2[2];
    assert_eq(0, socketpair(AF_UNIX, SOCK_STREAM, 0, sv2));
    assert_eq(0, wm_server_attach_privileged_fd(srv, sv2[0]));
    assert_eq(0u, srv->shell_client_idx);
    wm_evt_welcome_t wshell;
    send_hello_and_pump(srv, 0u, sv2[1],
                        WM_CAP_SHM_FD | WM_CAP_LAYERS | WM_CAP_LAYER_V2 |
                        WM_CAP_SHELL_MGMT | WM_CAP_APP_ID, &wshell);
    assert_true((wshell.capabilities & WM_CAP_APP_ID) != 0u);
    assert_true((wshell.capabilities & WM_CAP_SHELL_MGMT) != 0u);

    wm_evt_shell_window_list_v2_t v2hdr;
    wm_shell_window_info_v2_t wins[WM_SHELL_MAX_WINDOWS];
    appid_proto_recv_v2(sv2[1], &v2hdr, wins, WM_SHELL_MAX_WINDOWS);
    assert_eq(2u, v2hdr.count);
    const wm_shell_window_info_v2_t *w_a =
        appid_find_win_ext(wins, v2hdr.count, wa_win->handle);
    const wm_shell_window_info_v2_t *w_b =
        appid_find_win_ext(wins, v2hdr.count, wb_win->handle);
    assert_not_null(w_a);
    assert_not_null(w_b);
    assert_eq(0, strcmp(w_a->app_id, "pulse"));
    assert_eq(0u, w_b->app_id[0]);
    assert_eq(0, strcmp(w_a->title, "PulseWin"));
    assert_eq(0, strcmp(w_b->title, "OldWin"));

    /* Duplicate declaration does not push a new snapshot */
    assert_false(srv->shell_list_dirty);
    appid_proto_send(a_fd, WM_PROTO_VERSION, WM_REQ_SET_APP_ID, 10u,
                     &sreq, sizeof(sreq));
    pump_server(srv, 1u);
    assert_false(srv->shell_list_dirty);
    struct pollfd pshell = { .fd = sv2[1], .events = POLLIN };
    assert_true(poll(&pshell, 1, 20) == 0);

    /* Title change keeps the declared id */
    wm_req_set_title_t treq;
    memset(&treq, 0, sizeof(treq));
    memcpy(treq.title, "sh", 3u);
    appid_proto_send(a_fd, WM_PROTO_VERSION, WM_REQ_SET_TITLE, 10u,
                     &treq, sizeof(treq));
    pump_server(srv, 1u);
    appid_proto_recv_v2(sv2[1], &v2hdr, wins, WM_SHELL_MAX_WINDOWS);
    assert_eq(2u, v2hdr.count);
    w_a = appid_find_win_ext(wins, v2hdr.count, old_handle);
    assert_not_null(w_a);
    assert_eq(0, strcmp(w_a->title, "sh"));
    assert_eq(0, strcmp(w_a->app_id, "pulse"));

    /* Destroy then reuse window slot clears app_id */
    appid_proto_send(a_fd, WM_PROTO_VERSION, WM_REQ_DESTROY_SURFACE, 10u, NULL, 0u);
    pump_server(srv, 1u);
    appid_proto_recv_v2(sv2[1], &v2hdr, wins, WM_SHELL_MAX_WINDOWS);
    assert_eq(1u, v2hdr.count);
    assert_eq(wb_win->handle, wins[0].handle);
    assert_eq(0u, wins[0].app_id[0]);

    memset(&cs, 0, sizeof(cs));
    cs.surface_id = 12u;
    cs.width = 320u;
    cs.height = 200u;
    cs.flags = WM_SURFACE_FLAG_DECORATED;
    memcpy(cs.title, "Reused", 7u);
    appid_proto_send(a_fd, WM_PROTO_VERSION, WM_REQ_CREATE_SURFACE, 0u,
                     &cs, sizeof(cs));
    pump_server(srv, 1u);
    wm_window_t *reused = wm_scene_find_by_client_surface(&srv->scene, 1u, 12u);
    assert_not_null(reused);
    assert_eq(old_handle, reused->handle);
    assert_eq(0u, reused->app_id[0]);
    wm_scene_mark_mapped(&srv->scene, reused->handle);
    pump_server(srv, 1u);
    appid_proto_recv_v2(sv2[1], &v2hdr, wins, WM_SHELL_MAX_WINDOWS);
    assert_eq(2u, v2hdr.count);
    w_a = appid_find_win_ext(wins, v2hdr.count, old_handle);
    assert_not_null(w_a);
    assert_eq(0, strcmp(w_a->title, "Reused"));
    assert_eq(0u, w_a->app_id[0]);

    /* 5. TCP client never negotiates APP_ID and set_app_id is rejected */
    int tcp_fd = socket(AF_INET, SOCK_STREAM, 0);
    assert_true(tcp_fd >= 0);
    { int one = 1; (void)setsockopt(tcp_fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one)); }
    struct sockaddr_in sin;
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sin.sin_port = htons(tcp_port);
    assert_eq(0, connect(tcp_fd, (struct sockaddr *)&sin, sizeof(sin)));
    wm_server_accept_tcp_pending(srv);
    assert_true(srv->clients[3].in_use && srv->clients[3].is_tcp);
    wm_req_hello_t th;
    memset(&th, 0, sizeof(th));
    th.client_version = WM_PROTO_VERSION_V2;
    th.capabilities = WM_CAP_INLINE_PIXELS | WM_CAP_APP_ID | WM_CAP_LAYERS;
    appid_proto_send(tcp_fd, WM_PROTO_VERSION_V2, WM_REQ_HELLO, 0u, &th, sizeof(th));
    pump_server(srv, 3u);
    uint8_t tpl[256];
    assert_eq(0, recv_frame(tcp_fd, &hdr, tpl, sizeof(tpl)));
    assert_eq((uint16_t)WM_EVT_WELCOME, hdr.type);
    wm_evt_welcome_t tw;
    assert_eq(0, wm_proto_decode_evt_welcome(tpl, hdr.length, &tw));
    assert_eq(0u, (tw.capabilities & WM_CAP_APP_ID));

    memset(&cs, 0, sizeof(cs));
    cs.surface_id = 30u;
    cs.width = 100u;
    cs.height = 80u;
    cs.flags = WM_SURFACE_FLAG_DECORATED;
    memcpy(cs.title, "TcpWin", 7u);
    appid_proto_send(tcp_fd, WM_PROTO_VERSION_V2, WM_REQ_CREATE_SURFACE, 0u,
                     &cs, sizeof(cs));
    pump_server(srv, 3u);
    wm_window_t *tcp_win = wm_scene_find_by_client_surface(&srv->scene, 3u, 30u);
    assert_not_null(tcp_win);
    appid_proto_send(tcp_fd, WM_PROTO_VERSION_V2, WM_REQ_SET_APP_ID, 30u,
                     &sreq, sizeof(sreq));
    pump_server(srv, 3u);
    appid_proto_expect_error(tcp_fd, WM_ERR_PROTOCOL, WM_REQ_SET_APP_ID);
    assert_eq(0u, tcp_win->app_id[0]);
    close(tcp_fd);

    close(a_fd);
    close(b_fd);
    close(sv2[1]);
    wm_server_shutdown(srv);
    unlink(sock_path);
    free(srv);

    /* 6. Old callback only: new libwm downgrades v2 snapshot to v1 callback */
    wm_server_t *srv2 = (wm_server_t *)calloc(1, sizeof(*srv2));
    assert_not_null(srv2);
    wm_server_init(srv2, 1024u, 768u);
    int ssv[2];
    assert_eq(0, socketpair(AF_UNIX, SOCK_STREAM, 0, ssv));
    assert_eq(0, wm_server_attach_privileged_fd(srv2, ssv[0]));
    e2e_srv_ctx_t sctx2;
    memset(&sctx2, 0, sizeof(sctx2));
    sctx2.srv = srv2;
    pthread_mutex_init(&sctx2.mu, NULL);
    pthread_t th2;
    assert_eq(0, pthread_create(&th2, NULL, e2e_srv_thread, &sctx2));

    e2e_shell_cb_state_t old_st;
    memset(&old_st, 0, sizeof(old_st));
    wm_callbacks_t old_cb;
    memset(&old_cb, 0, sizeof(old_cb));
    old_cb.on_shell_window_list = e2e_on_list;
    wm_client_t *old_shell = wm_connect_fd(ssv[1], &old_cb, &old_st);
    assert_not_null(old_shell);
    assert_true(wm_client_has_capability(old_shell, WM_CAP_APP_ID));
    assert_true(wm_client_has_capability(old_shell, WM_CAP_SHELL_MGMT));
    for (int i = 0; i < 50 && old_st.list_calls == 0; ++i) {
        assert_eq(0, wm_client_dispatch(old_shell));
        if (old_st.list_calls == 0) {
            usleep(5000);
        }
    }
    assert_true(old_st.list_calls >= 1);
    assert_eq(0u, old_st.last_list.count);
    assert_eq(1u, old_st.last_list.generation);

    pthread_mutex_lock(&sctx2.mu);
    wm_window_t *w2 = wm_scene_create_window(&srv2->scene, 2u, 7u, 320u, 200u,
                                             WM_SURFACE_FLAG_DECORATED, "OldCbWin");
    assert_not_null(w2);
    wm_scene_mark_mapped(&srv2->scene, w2->handle);
    assert_eq(0, wm_scene_set_app_id(&srv2->scene, w2->handle, "pulse"));
    wm_server_flush_shell_events(srv2);
    wm_server_flush_all(srv2);
    pthread_mutex_unlock(&sctx2.mu);

    int prev_calls = old_st.list_calls;
    for (int i = 0; i < 50 && old_st.list_calls == prev_calls; ++i) {
        assert_eq(0, wm_client_dispatch(old_shell));
        if (old_st.list_calls == prev_calls) {
            usleep(5000);
        }
    }
    assert_eq(prev_calls + 1, old_st.list_calls);
    assert_eq(1u, old_st.last_list.count);
    assert_eq(w2->handle, old_st.last_wins[0].handle);
    assert_eq(0, strcmp(old_st.last_wins[0].title, "OldCbWin"));

    /* Registered v2 callback receives the v2 payload instead of old callback */
    wm_disconnect(old_shell);
    pthread_mutex_lock(&sctx2.mu);
    wm_server_drop_client(srv2, 0u);
    int ssv2[2];
    assert_eq(0, socketpair(AF_UNIX, SOCK_STREAM, 0, ssv2));
    assert_eq(0, wm_server_attach_privileged_fd(srv2, ssv2[0]));
    assert_eq(0u, srv2->shell_client_idx);
    pthread_mutex_unlock(&sctx2.mu);

    appid_v2_cb_state_t v2st;
    memset(&v2st, 0, sizeof(v2st));
    e2e_shell_cb_state_t old_st2;
    memset(&old_st2, 0, sizeof(old_st2));
    wm_callbacks_t cb2;
    memset(&cb2, 0, sizeof(cb2));
    cb2.on_shell_window_list = e2e_on_list;
    wm_client_t *new_shell = wm_connect_fd(ssv2[1], &cb2, &old_st2);
    assert_not_null(new_shell);
    assert_eq(0, wm_shell_set_window_list_v2_callback(new_shell, appid_cb_v2, &v2st));
    for (int i = 0; i < 50 && v2st.calls == 0; ++i) {
        assert_eq(0, wm_client_dispatch(new_shell));
        if (v2st.calls == 0) {
            usleep(5000);
        }
    }
    assert_true(v2st.calls >= 1);
    assert_true(v2st.last_user_data == &v2st);
    assert_eq(1u, v2st.last.count);
    assert_eq(w2->handle, v2st.wins[0].handle);
    assert_eq(0, strcmp(v2st.wins[0].title, "OldCbWin"));
    assert_eq(0, strcmp(v2st.wins[0].app_id, "pulse"));
    assert_eq(0, old_st2.list_calls);

    wm_disconnect(new_shell);
    pthread_mutex_lock(&sctx2.mu);
    sctx2.stop = true;
    pthread_mutex_unlock(&sctx2.mu);
    pthread_join(th2, NULL);
    pthread_mutex_destroy(&sctx2.mu);
    wm_server_shutdown(srv2);
    free(srv2);
}

HOST_CASE(HOSTTEST_SUITE_ID, test_privileged_fd_injection_and_anti_escalation, NULL, test_privileged_fd_injection_and_anti_escalation, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_shell_actions_config_hotkeys_and_snapshots, NULL, test_shell_actions_config_hotkeys_and_snapshots, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_libwm_client_e2e_shell_and_input_rect, NULL, test_libwm_client_e2e_shell_and_input_rect, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_app_id_negotiation, NULL, test_app_id_negotiation, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
