/* @os01-test
 * id: test_wm_theme_broadcast
 * layer: host
 * subsystem: gui
 * timing: strict
 * tier: nightly
 * link: wm-theme-broadcast
 * framework: none
 * scenarios: [gui.gui7a.wm_theme_broadcast]
 */
/* GUI-7A: WM_CAP_THEME negotiation, initial snapshot, WM_REQ_SHELL_SET_THEME
 * SSD policy push & geometry relayout, scale/config broadcasts, and anti-escalation.
 */
#define HOSTTEST_SUITE_ID wm_theme_broadcast
#include "test_framework.h"

#include "wm_server.h"
#include "wm/wm.h"
#include "wm/wm_proto_client_gen.h"

#include <poll.h>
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

static bool has_readable_data(int fd, int timeout_ms)
{
    struct pollfd pfd = { .fd = fd, .events = POLLIN, .revents = 0 };
    int r = poll(&pfd, 1, timeout_ms);
    return (r > 0 && (pfd.revents & POLLIN) != 0);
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

static int connect_unix_client(wm_server_t *srv, const char *sock_path)
{
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", sock_path);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    wm_server_accept_pending(srv);
    return fd;
}

static void send_hello_and_welcome(wm_server_t *srv, uint32_t client_idx, int cli_fd,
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

static void test_theme_cap_negotiation_and_initial_snapshot(void)
{
    TEST_SUITE("WM_CAP_THEME negotiation, initial snapshot & opt-out isolation");
    wm_server_t *srv = (wm_server_t *)calloc(1, sizeof(*srv));
    assert_not_null(srv);
    wm_server_init(srv, 1280, 720);

    char sock_path[128];
    snprintf(sock_path, sizeof(sock_path), "/tmp/wm-test-theme-neg-%d.sock", (int)getpid());
    unlink(sock_path);
    assert_eq(0, wm_server_listen(srv, sock_path));

    /* Client 0: negotiates WM_CAP_THEME -> receives initial WM_EVT_THEME_CHANGED (gen 1) */
    int fd_theme = connect_unix_client(srv, sock_path);
    assert_true(fd_theme >= 0);
    wm_evt_welcome_t w0;
    send_hello_and_welcome(srv, 0u, fd_theme,
                           WM_CAP_SHM_FD | WM_CAP_SCALE | WM_CAP_THEME, &w0);
    assert_true((w0.capabilities & WM_CAP_THEME) != 0u);

    wm_msg_hdr_t hdr;
    uint8_t pl[256];
    assert_true(has_readable_data(fd_theme, 50));
    assert_eq(0, recv_frame(fd_theme, &hdr, pl, sizeof(pl)));
    assert_eq((uint16_t)WM_EVT_THEME_CHANGED, hdr.type);
    wm_evt_theme_changed_t ev;
    assert_eq(0, wm_proto_decode_evt_theme_changed(pl, hdr.length, &ev));
    assert_eq(1u, ev.generation);
    assert_eq(0u, ev.theme_seed);
    assert_eq(0u, ev.dark_mode);
    assert_eq(100u, ev.scale_pct);
    assert_eq((uint32_t)WM_FORM_DESKTOP, ev.form_factor);
    assert_eq(0u, ev.focus_ring_dp);

    /* Client 1: does NOT negotiate WM_CAP_THEME -> no extra event after WELCOME */
    int fd_plain = connect_unix_client(srv, sock_path);
    assert_true(fd_plain >= 0);
    wm_evt_welcome_t w1;
    send_hello_and_welcome(srv, 1u, fd_plain, WM_CAP_SHM_FD, &w1);
    assert_eq(0u, (w1.capabilities & WM_CAP_THEME));
    assert_false(has_readable_data(fd_plain, 20));

    close(fd_theme);
    close(fd_plain);
    wm_server_shutdown(srv);
    unlink(sock_path);
    free(srv);
}

static void test_shell_set_theme_permission_ssd_style_and_broadcast(void)
{
    TEST_SUITE("WM_REQ_SHELL_SET_THEME permission, SSD policy update, relayout & broadcasts");
    wm_server_t *srv = (wm_server_t *)calloc(1, sizeof(*srv));
    assert_not_null(srv);
    wm_server_init(srv, 1280, 720);

    /* Slot 0: privileged shell */
    int sv_shell[2];
    assert_eq(0, socketpair(AF_UNIX, SOCK_STREAM, 0, sv_shell));
    assert_eq(0, wm_server_attach_privileged_fd(srv, sv_shell[0]));
    wm_evt_welcome_t ws;
    send_hello_and_welcome(srv, 0u, sv_shell[1],
                           WM_CAP_SHM_FD | WM_CAP_SHELL_MGMT | WM_CAP_SCALE | WM_CAP_THEME, &ws);
    assert_true((ws.capabilities & WM_CAP_SHELL_MGMT) != 0u);
    assert_true((ws.capabilities & WM_CAP_THEME) != 0u);

    /* Drain shell's initial THEME_CHANGED and SHELL_WINDOW_LIST */
    wm_msg_hdr_t hdr;
    uint8_t pl[4096];
    assert_eq(0, recv_frame(sv_shell[1], &hdr, pl, sizeof(pl)));
    assert_eq((uint16_t)WM_EVT_THEME_CHANGED, hdr.type);
    assert_eq(0, recv_frame(sv_shell[1], &hdr, pl, sizeof(pl)));
    assert_eq((uint16_t)WM_EVT_SHELL_WINDOW_LIST, hdr.type);

    /* Slot 1: ordinary UNIX client WITH WM_CAP_THEME */
    char sock_path[128];
    snprintf(sock_path, sizeof(sock_path), "/tmp/wm-test-theme-bcast-%d.sock", (int)getpid());
    unlink(sock_path);
    assert_eq(0, wm_server_listen(srv, sock_path));
    int fd_app = connect_unix_client(srv, sock_path);
    assert_true(fd_app >= 0);
    wm_evt_welcome_t wa;
    send_hello_and_welcome(srv, 1u, fd_app,
                           WM_CAP_SHM_FD | WM_CAP_SCALE | WM_CAP_THEME, &wa);
    assert_eq(0, recv_frame(fd_app, &hdr, pl, sizeof(pl)));
    assert_eq((uint16_t)WM_EVT_THEME_CHANGED, hdr.type);

    /* Slot 2: ordinary UNIX client WITHOUT WM_CAP_THEME */
    int fd_legacy = connect_unix_client(srv, sock_path);
    assert_true(fd_legacy >= 0);
    wm_evt_welcome_t wl;
    send_hello_and_welcome(srv, 2u, fd_legacy, WM_CAP_SHM_FD, &wl);
    assert_false(has_readable_data(fd_legacy, 10));

    /* Create a decorated window in the scene to verify SSD geometry relayout */
    wm_window_t *win = wm_scene_create_window(&srv->scene, 1u, 1u, 400u, 300u,
                                              WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE,
                                              "ThemeWin");
    assert_not_null(win);
    assert_eq(42, win->ssd.title_h_px);
    assert_eq(8, win->ssd.radius_px);

    /* Unprivileged client sending WM_REQ_SHELL_SET_THEME is rejected */
    wm_req_shell_set_theme_t treq = {
        .theme_seed           = 1u,
        .dark_mode            = 1u,
        .focus_ring_dp        = 2u,
        .flags                = 0u,
        .bg_surface           = 0xFF111318u,
        .frame_bg             = 0xFF181C22u,
        .titlebar_active_bg   = 0xFF282D36u,
        .titlebar_inactive_bg = 0xFF1F232Au,
        .titlebar_active_fg   = 0xFFE2E5EEu,
        .titlebar_inactive_fg = 0xFFC4C6D0u,
        .border_color         = 0xFF3D424Du,
        .resize_grip_color    = 0xFF8E9099u,
        .focus_ring_color     = 0xFFADC6FFu,
        .btn_bg               = 0xFF323742u,
        .btn_fg               = 0xFFC4C6D0u,
        .btn_hover_bg         = 0xFF3E4759u,
        .btn_hover_fg         = 0xFFDAE2F9u,
        .btn_active_bg        = 0xFF18468Fu,
        .btn_active_fg        = 0xFFD8E2FFu,
        .btn_close_hover_bg   = 0xFFFFB4ABu,
        .btn_close_hover_fg   = 0xFF690005u,
        .corner_radius_dp     = 12u,
        .titlebar_h_dp        = 48u,
        .btn_size_dp          = 30u,
        .btn_size_compact_dp  = 32u,
        .pressed_alpha        = 40u,
        .dark_shadow          = 1u,
        .reserved             = 0u,
    };
    uint8_t fbuf[256];
    size_t flen = 0u;
    assert_eq(0, wm_proto_encode_req_shell_set_theme(fbuf, sizeof(fbuf), WM_PROTO_VERSION,
                                                     0u, &treq, &flen));
    assert_eq(0, send_all(fd_app, fbuf, flen));
    pump_server(srv, 1u);
    assert_eq(0, recv_frame(fd_app, &hdr, pl, sizeof(pl)));
    assert_eq((uint16_t)WM_EVT_ERROR, hdr.type);
    wm_evt_error_t eev;
    assert_eq(0, wm_proto_decode_evt_error(pl, hdr.length, &eev));
    assert_eq((uint32_t)WM_ERR_PROTOCOL, eev.code);
    assert_eq(0u, srv->scene.theme_seed);

    /* Privileged shell sends WM_REQ_SHELL_SET_THEME -> updates ssd_style, relayouts, broadcasts gen 2 */
    assert_eq(0, send_all(sv_shell[1], fbuf, flen));
    pump_server(srv, 0u);

    assert_eq(1u, srv->scene.theme_seed);
    assert_true(srv->scene.dark_mode);
    assert_eq(2u, srv->scene.focus_ring_dp);
    assert_eq(0xFF111318u, srv->scene.ssd_style.bg_surface);
    assert_eq(0xFF282D36u, srv->scene.ssd_style.titlebar_active_bg);
    assert_eq(48u, srv->scene.ssd_style.titlebar_h_dp);
    assert_eq(12u, srv->scene.ssd_style.corner_radius_dp);
    assert_eq(1u, srv->scene.ssd_style.dark_shadow);
    /* Geometry change refreshed window SSD metrics */
    assert_eq(48, win->ssd.title_h_px);
    assert_eq(12, win->ssd.radius_px);

    /* App client receives THEME_CHANGED gen 2 */
    assert_eq(0, recv_frame(fd_app, &hdr, pl, sizeof(pl)));
    assert_eq((uint16_t)WM_EVT_THEME_CHANGED, hdr.type);
    wm_evt_theme_changed_t ev2;
    assert_eq(0, wm_proto_decode_evt_theme_changed(pl, hdr.length, &ev2));
    assert_eq(2u, ev2.generation);
    assert_eq(1u, ev2.theme_seed);
    assert_eq(1u, ev2.dark_mode);
    assert_eq(100u, ev2.scale_pct);
    assert_eq(2u, ev2.focus_ring_dp);

    /* Legacy client without WM_CAP_THEME still receives nothing */
    assert_false(has_readable_data(fd_legacy, 10));

    /* Drain shell's own THEME_CHANGED + SHELL_WINDOW_LIST */
    assert_eq(0, recv_frame(sv_shell[1], &hdr, pl, sizeof(pl)));
    assert_eq((uint16_t)WM_EVT_THEME_CHANGED, hdr.type);
    assert_eq(0, recv_frame(sv_shell[1], &hdr, pl, sizeof(pl)));
    assert_eq((uint16_t)WM_EVT_SHELL_WINDOW_LIST, hdr.type);

    /* Scale change (1280 @ 150% -> logical 853dp -> WM_FORM_COMPACT) broadcasts OUTPUT_SCALE + THEME_CHANGED gen 3 */
    assert_true(wm_server_set_scale(srv, 150u));
    wm_server_flush_all(srv);
    assert_eq(0, recv_frame(fd_app, &hdr, pl, sizeof(pl)));
    assert_eq((uint16_t)WM_EVT_OUTPUT_SCALE, hdr.type);
    assert_eq(0, recv_frame(fd_app, &hdr, pl, sizeof(pl)));
    assert_eq((uint16_t)WM_EVT_THEME_CHANGED, hdr.type);
    wm_evt_theme_changed_t ev3;
    assert_eq(0, wm_proto_decode_evt_theme_changed(pl, hdr.length, &ev3));
    assert_eq(3u, ev3.generation);
    assert_eq(150u, ev3.scale_pct);
    assert_eq((uint32_t)WM_FORM_COMPACT, ev3.form_factor);
    assert_eq(1u, ev3.theme_seed);
    assert_eq(1u, ev3.dark_mode);

    /* Legacy WM_REQ_SHELL_SET_CONFIG updating dark_mode/focus_ring_dp still broadcasts gen 4 */
    wm_req_shell_set_config_t creq = {
        .field_mask    = WM_SHELL_CFG_DARK_MODE | WM_SHELL_CFG_FOCUS_RING,
        .scale_pct     = 0u,
        .theme_seed    = 0u,
        .dark_mode     = 0u,
        .focus_ring_dp = 1u,
        .reserved      = 0u,
    };
    assert_eq(0, wm_proto_encode_req_shell_set_config(fbuf, sizeof(fbuf), WM_PROTO_VERSION,
                                                      0u, &creq, &flen));
    assert_eq(0, send_all(sv_shell[1], fbuf, flen));
    pump_server(srv, 0u);
    assert_eq(0, recv_frame(fd_app, &hdr, pl, sizeof(pl)));
    assert_eq((uint16_t)WM_EVT_THEME_CHANGED, hdr.type);
    wm_evt_theme_changed_t ev4;
    assert_eq(0, wm_proto_decode_evt_theme_changed(pl, hdr.length, &ev4));
    assert_eq(4u, ev4.generation);
    assert_eq(0u, ev4.dark_mode);
    assert_eq(1u, ev4.focus_ring_dp);

    close(fd_legacy);
    close(fd_app);
    close(sv_shell[1]);
    wm_server_shutdown(srv);
    unlink(sock_path);
    free(srv);
}

HOST_CASE(HOSTTEST_SUITE_ID, theme_cap_negotiation_and_initial_snapshot, NULL, test_theme_cap_negotiation_and_initial_snapshot, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, shell_set_theme_permission_ssd_style_and_broadcast, NULL, test_shell_set_theme_permission_ssd_style_and_broadcast, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
