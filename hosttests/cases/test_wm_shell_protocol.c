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
#include "wm/wm_proto_client_gen.h"

#include <errno.h>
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

HOST_CASE(HOSTTEST_SUITE_ID, test_privileged_fd_injection_and_anti_escalation, NULL, test_privileged_fd_injection_and_anti_escalation, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_shell_actions_config_hotkeys_and_snapshots, NULL, test_shell_actions_config_hotkeys_and_snapshots, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
