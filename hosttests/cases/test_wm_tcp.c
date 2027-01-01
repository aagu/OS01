/* @os01-test
 * id: test_wm_tcp
 * layer: host
 * subsystem: gui
 * timing: strict
 * tier: pr
 * scenarios: [gui.wm.tcp_transport]
 */
#include <test_framework.h>

#include <wm/wm.h>
#include <wm/wm_proto.h>
#include "wm_rect.h"
#include "wm_scene.h"
#include "wm_server.h"
#include "wm_viewer_core.h"
#include "wm_viewer_chrome.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

/* ════════════════════════════════════════════════════════════════
 *  Shared helpers
 * ════════════════════════════════════════════════════════════════ */

static uint32_t xorshift32(uint32_t *state)
{
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

static void fill_rect_px(uint32_t *pixels, uint32_t stride_px,
                         uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                         uint32_t color)
{
    for (uint32_t row = 0; row < h; row++) {
        uint32_t *line = pixels + (size_t)(y + row) * stride_px + x;
        for (uint32_t col = 0; col < w; col++) {
            line[col] = color;
        }
    }
}

static void fill_noise_px(uint32_t *pixels, uint32_t stride_px,
                          uint32_t w, uint32_t h, uint32_t seed)
{
    uint32_t st = seed;
    for (uint32_t y = 0; y < h; y++) {
        uint32_t *line = pixels + (size_t)y * stride_px;
        for (uint32_t x = 0; x < w; x++) {
            line[x] = 0xFF000000u | (xorshift32(&st) & 0x00FFFFFFu);
        }
    }
}

typedef struct client_ev_log {
    int                configure_count;
    wm_evt_configure_t last_configure;
    int                key_count;
    wm_evt_key_t       last_key;
    int                pointer_count;
    wm_evt_pointer_t   last_pointer;
    int                focus_count;
    wm_evt_focus_t     last_focus;
    int                close_count;
    int                error_count;
    wm_evt_error_t     last_error;
    int                clip_changed_count;
    int                clip_data_count;
    char               clip_text[256];
    size_t             clip_len;
} client_ev_log_t;

static void on_cli_configure(wm_surface_t *s, const wm_evt_configure_t *ev, void *ud)
{
    (void)s;
    client_ev_log_t *log = (client_ev_log_t *)ud;
    log->configure_count++;
    log->last_configure = *ev;
}

static void on_cli_key(wm_surface_t *s, const wm_evt_key_t *ev, void *ud)
{
    (void)s;
    client_ev_log_t *log = (client_ev_log_t *)ud;
    log->key_count++;
    log->last_key = *ev;
}

static void on_cli_pointer(wm_surface_t *s, const wm_evt_pointer_t *ev, void *ud)
{
    (void)s;
    client_ev_log_t *log = (client_ev_log_t *)ud;
    log->pointer_count++;
    log->last_pointer = *ev;
}

static void on_cli_focus(wm_surface_t *s, const wm_evt_focus_t *ev, void *ud)
{
    (void)s;
    client_ev_log_t *log = (client_ev_log_t *)ud;
    log->focus_count++;
    log->last_focus = *ev;
}

static void on_cli_close(wm_surface_t *s, void *ud)
{
    (void)s;
    client_ev_log_t *log = (client_ev_log_t *)ud;
    log->close_count++;
}

static void on_cli_error(wm_client_t *c, uint32_t obj, const wm_evt_error_t *ev, void *ud)
{
    (void)c;
    (void)obj;
    client_ev_log_t *log = (client_ev_log_t *)ud;
    log->error_count++;
    log->last_error = *ev;
}

static void on_cli_clip_changed(wm_client_t *c, const wm_evt_clipboard_changed_t *ev, void *ud)
{
    (void)c;
    (void)ev;
    client_ev_log_t *log = (client_ev_log_t *)ud;
    log->clip_changed_count++;
}

static void on_cli_clip_data(wm_client_t *c, const wm_evt_clipboard_data_t *ev,
                             const uint8_t *data, void *ud)
{
    (void)c;
    client_ev_log_t *log = (client_ev_log_t *)ud;
    log->clip_data_count++;
    size_t n = ev->byte_len;
    if (n >= sizeof(log->clip_text)) n = sizeof(log->clip_text) - 1u;
    if (n > 0 && data) memcpy(log->clip_text, data, n);
    log->clip_text[n] = '\0';
    log->clip_len = n;
}

static const wm_callbacks_t g_cli_cbs = {
    .on_configure         = on_cli_configure,
    .on_key               = on_cli_key,
    .on_pointer           = on_cli_pointer,
    .on_focus             = on_cli_focus,
    .on_close             = on_cli_close,
    .on_error             = on_cli_error,
    .on_clipboard_changed = on_cli_clip_changed,
    .on_clipboard_data    = on_cli_clip_data,
};

/* ════════════════════════════════════════════════════════════════
 *  Sub-suite A: libwm <-> user/wm (wm_server_t over TCP + AF_UNIX)
 * ════════════════════════════════════════════════════════════════ */

typedef struct wm_srv_thread {
    wm_server_t     server;
    atomic_bool     stop;
    pthread_t       tid;
    pthread_mutex_t mu;
    char            unix_path[128];
} wm_srv_thread_t;

static void *wm_srv_loop(void *arg)
{
    wm_srv_thread_t *t = (wm_srv_thread_t *)arg;
    while (!atomic_load(&t->stop)) {
        struct pollfd pfds[2u + WM_MAX_CLIENTS];
        int pfd_kind[2u + WM_MAX_CLIENTS]; /* -1=unix, -2=tcp, >=0=client */
        nfds_t nfds = 0;

        pthread_mutex_lock(&t->mu);
        if (t->server.listen_fd >= 0) {
            pfds[nfds].fd = t->server.listen_fd;
            pfds[nfds].events = POLLIN;
            pfds[nfds].revents = 0;
            pfd_kind[nfds++] = -1;
        }
        if (t->server.tcp_listen_fd >= 0) {
            pfds[nfds].fd = t->server.tcp_listen_fd;
            pfds[nfds].events = POLLIN;
            pfds[nfds].revents = 0;
            pfd_kind[nfds++] = -2;
        }
        for (uint32_t i = 0; i < WM_MAX_CLIENTS; i++) {
            if (!t->server.clients[i].in_use || t->server.clients[i].fd < 0) continue;
            pfds[nfds].fd = t->server.clients[i].fd;
            pfds[nfds].events = POLLIN;
            pfds[nfds].revents = 0;
            pfd_kind[nfds++] = (int)i;
        }
        pthread_mutex_unlock(&t->mu);

        int rc = poll(pfds, nfds, 10);
        if (rc <= 0) continue;

        pthread_mutex_lock(&t->mu);
        for (nfds_t i = 0; i < nfds; i++) {
            if (pfds[i].revents == 0) continue;
            if (pfd_kind[i] == -1) {
                wm_server_accept_pending(&t->server);
            } else if (pfd_kind[i] == -2) {
                wm_server_accept_tcp_pending(&t->server);
            } else {
                uint32_t cidx = (uint32_t)pfd_kind[i];
                if (t->server.clients[cidx].in_use) {
                    wm_server_handle_client_read(&t->server, cidx);
                }
            }
        }
        wm_server_drain_releases(&t->server);
        wm_server_flush_all(&t->server);
        pthread_mutex_unlock(&t->mu);
    }
    return NULL;
}

static int wm_srv_start_ex(wm_srv_thread_t *t, int32_t screen_w, int32_t screen_h)
{
    memset(t, 0, sizeof(*t));
    pthread_mutex_init(&t->mu, NULL);
    wm_server_init(&t->server, screen_w, screen_h);
    snprintf(t->unix_path, sizeof(t->unix_path), "/tmp/test_wm_tcp_%d.sock", (int)getpid());
    unlink(t->unix_path);
    if (wm_server_listen(&t->server, t->unix_path) != 0) return -1;
    if (wm_server_listen_tcp(&t->server, "127.0.0.1:0") != 0) {
        wm_server_shutdown(&t->server);
        return -1;
    }
    atomic_store(&t->stop, false);
    if (pthread_create(&t->tid, NULL, wm_srv_loop, t) != 0) {
        wm_server_shutdown(&t->server);
        return -1;
    }
    return 0;
}

static int wm_srv_start(wm_srv_thread_t *t)
{
    return wm_srv_start_ex(t, 1024, 768);
}

static void wm_srv_stop(wm_srv_thread_t *t)
{
    atomic_store(&t->stop, true);
    pthread_join(t->tid, NULL);
    wm_server_shutdown(&t->server);
    unlink(t->unix_path);
    pthread_mutex_destroy(&t->mu);
}

/* Raw TCP helper to verify WM_REQ_ATTACH_SHM gets WM_ERR_PROTOCOL on TCP. */
static void test_subsuite_a_shm_permission_rejected(uint16_t port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    assert_true(fd >= 0);

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    assert_eq(0, connect(fd, (struct sockaddr *)&addr, sizeof(addr)));

    uint8_t tx[256];
    size_t len = 0;

    /* HELLO v2 */
    wm_req_hello_t hello = {
        .client_version = WM_PROTO_VERSION_V2,
        .capabilities = WM_CAP_INLINE_PIXELS | WM_CAP_LZ4_PIXELS | WM_CAP_CLIPBOARD,
    };
    assert_eq(0, wm_proto_encode_frame_ex(tx, sizeof(tx), WM_PROTO_VERSION_V2,
                                          WM_REQ_HELLO, 0, &hello, sizeof(hello), &len));
    assert_eq((ssize_t)len, send(fd, tx, len, 0));

    /* CREATE_SURFACE */
    wm_req_create_surface_t cs;
    memset(&cs, 0, sizeof(cs));
    cs.surface_id = 1u;
    cs.width = 64u;
    cs.height = 64u;
    cs.flags = WM_SURFACE_FLAG_DECORATED;
    assert_eq(0, wm_proto_encode_frame_ex(tx, sizeof(tx), WM_PROTO_VERSION_V2,
                                          WM_REQ_CREATE_SURFACE, 0u, &cs, sizeof(cs), &len));
    assert_eq((ssize_t)len, send(fd, tx, len, 0));

    /* Illegal WM_REQ_ATTACH_SHM over TCP */
    wm_req_attach_shm_t ashm;
    memset(&ashm, 0, sizeof(ashm));
    ashm.buffer_id = 0u;
    ashm.buffer_gen = 1u;
    ashm.width = 64u;
    ashm.height = 64u;
    ashm.stride = 64u * 4u;
    ashm.format = WM_FORMAT_XRGB8888;
    ashm.byte_size = 64u * 64u * 4u;
    snprintf(ashm.shm_name, sizeof(ashm.shm_name), "wm_0_1_0_1");
    assert_eq(0, wm_proto_encode_frame_ex(tx, sizeof(tx), WM_PROTO_VERSION_V2,
                                          WM_REQ_ATTACH_SHM, 1u, &ashm, sizeof(ashm), &len));
    assert_eq((ssize_t)len, send(fd, tx, len, 0));

    /* Read frames until we see WM_EVT_ERROR with WM_ERR_PROTOCOL. */
    uint8_t rx[1024];
    size_t rx_len = 0;
    bool got_perm_err = false;
    for (int iter = 0; iter < 50 && !got_perm_err; iter++) {
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        if (poll(&pfd, 1, 20) <= 0) continue;
        ssize_t n = recv(fd, rx + rx_len, sizeof(rx) - rx_len, 0);
        if (n <= 0) break;
        rx_len += (size_t)n;
        while (rx_len > 0) {
            wm_msg_hdr_t hdr;
            const uint8_t *pl = NULL;
            size_t consumed = 0;
            int rc = wm_proto_try_decode_frame_ex(rx, rx_len, WM_V2_MAX_PAYLOAD_BYTES,
                                                  &hdr, &pl, &consumed);
            if (rc <= 0) break;
            if (hdr.type == WM_EVT_ERROR && hdr.length == sizeof(wm_evt_error_t)) {
                wm_evt_error_t err;
                memcpy(&err, pl, sizeof(err));
                if (err.code == WM_ERR_PROTOCOL && err.req_type == WM_REQ_ATTACH_SHM) {
                    got_perm_err = true;
                }
            }
            if (consumed < rx_len) memmove(rx, rx + consumed, rx_len - consumed);
            rx_len -= consumed;
        }
    }
    assert_true(got_perm_err);
    close(fd);
}

static void test_subsuite_a_wm_server_tcp(void)
{
    TEST_SUITE("Sub-suite A: libwm <-> user/wm (TCP + AF_UNIX)");

    wm_srv_thread_t srv;
    assert_eq(0, wm_srv_start(&srv));
    uint16_t port = srv.server.tcp_listen_port;
    assert_true(port > 0);

    /* 1. SHM over TCP must return WM_ERR_PROTOCOL */
    test_subsuite_a_shm_permission_rejected(port);

    /* 2. Connect TCP client via libwm */
    char endpoint[64];
    snprintf(endpoint, sizeof(endpoint), "tcp://127.0.0.1:%u", (unsigned)port);
    client_ev_log_t tcp_log;
    memset(&tcp_log, 0, sizeof(tcp_log));
    wm_client_t *tcp_cli = wm_connect(endpoint, &g_cli_cbs, &tcp_log);
    assert_not_null(tcp_cli);

    wm_screen_info_t info;
    assert_eq(0, wm_client_get_screen_info(tcp_cli, &info));
    assert_eq(WM_PROTO_VERSION_V2, info.server_version);
    assert_true((info.capabilities & WM_CAP_INLINE_PIXELS) != 0u);
    assert_true((info.capabilities & WM_CAP_LZ4_PIXELS) != 0u);
    assert_true((info.capabilities & WM_CAP_CLIPBOARD) != 0u);
    assert_true((info.capabilities & WM_CAP_SHM_FD) == 0u);

    /* 3. Concurrent AF_UNIX client coexisting on the same wm_server */
    client_ev_log_t unix_log;
    memset(&unix_log, 0, sizeof(unix_log));
    wm_client_t *unix_cli = wm_connect(srv.unix_path, &g_cli_cbs, &unix_log);
    assert_not_null(unix_cli);
    wm_screen_info_t uinfo;
    assert_eq(0, wm_client_get_screen_info(unix_cli, &uinfo));
    assert_eq(WM_PROTO_VERSION, uinfo.server_version);

    /* 4. Alternating-slot partial damage + LZ4 & RAW noise fallback */
    wm_surface_t *surf = wm_surface_create(tcp_cli, 64u, 64u,
                                           WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE,
                                           "TCP-A");
    assert_not_null(surf);
    assert_eq(0, wm_client_roundtrip(tcp_cli, 1000));

    /* Frame 1 (slot 0): solid blue (LZ4 compressed) */
    wm_buffer_t b0;
    assert_eq(0, wm_surface_acquire_buffer(surf, &b0));
    fill_rect_px(b0.pixels, b0.stride / 4u, 0, 0, 64, 64, 0xFF112233u);
    assert_eq(0, wm_surface_commit(surf, &b0));
    assert_eq(0, wm_client_roundtrip(tcp_cli, 1000));

    /* Frame 2 (slot 1): same background + green patch at (8,8,16,16) */
    wm_buffer_t b1;
    assert_eq(0, wm_surface_acquire_buffer(surf, &b1));
    assert_true(b1.buffer_id != b0.buffer_id);
    fill_rect_px(b1.pixels, b1.stride / 4u, 0, 0, 64, 64, 0xFF112233u);
    fill_rect_px(b1.pixels, b1.stride / 4u, 8, 8, 16, 16, 0xFF00CC44u);
    wm_rect_t r1 = { 8, 8, 16, 16 };
    assert_eq(0, wm_surface_damage(surf, &r1, 1u));
    assert_eq(0, wm_surface_commit(surf, &b1));
    assert_eq(0, wm_client_roundtrip(tcp_cli, 1000));

    /* Frame 3 (back to slot 0): copy green patch + add red patch at (32,32,16,16) */
    wm_buffer_t b2;
    assert_eq(0, wm_surface_acquire_buffer(surf, &b2));
    assert_eq(b0.buffer_id, b2.buffer_id);
    fill_rect_px(b2.pixels, b2.stride / 4u, 8, 8, 16, 16, 0xFF00CC44u);
    fill_rect_px(b2.pixels, b2.stride / 4u, 32, 32, 16, 16, 0xFFEE2211u);
    wm_rect_t r2 = { 32, 32, 16, 16 };
    assert_eq(0, wm_surface_damage(surf, &r2, 1u));
    assert_eq(0, wm_surface_commit(surf, &b2));
    assert_eq(0, wm_client_roundtrip(tcp_cli, 1000));

    /* Verify server active buffer has BOTH green patch (no stale pixel!) and red patch */
    pthread_mutex_lock(&srv.mu);
    wm_window_t *win = NULL;
    for (uint32_t i = 0; i < WM_MAX_WINDOWS; i++) {
        if (srv.server.scene.windows[i].in_use &&
            strcmp(srv.server.scene.windows[i].title, "TCP-A") == 0) {
            win = &srv.server.scene.windows[i];
            break;
        }
    }
    assert_not_null(win);
    const wm_shm_slot_t *aslot = wm_server_get_active_slot(&srv.server, win->handle);
    assert_not_null(aslot);
    assert_not_null(aslot->addr);
    const uint32_t *spx = (const uint32_t *)aslot->addr;
    assert_eq(0xFF112233u, spx[0]);
    assert_eq(0xFF00CC44u, spx[10u * 64u + 10u]);
    assert_eq(0xFFEE2211u, spx[36u * 64u + 36u]);
    pthread_mutex_unlock(&srv.mu);

    /* 5. Incompressible random noise (triggers RAW fallback) */
    wm_buffer_t bnoise;
    assert_eq(0, wm_surface_acquire_buffer(surf, &bnoise));
    fill_noise_px(bnoise.pixels, bnoise.stride / 4u, 64, 64, 0xDEADBEEFu);
    uint32_t expected_px_a = bnoise.pixels[7u * 64u + 13u];
    uint32_t expected_px_b = bnoise.pixels[63u * 64u + 63u];
    wm_rect_t rfull = { 0, 0, 64, 64 };
    assert_eq(0, wm_surface_damage(surf, &rfull, 1u));
    assert_eq(0, wm_surface_commit(surf, &bnoise));
    assert_eq(0, wm_client_roundtrip(tcp_cli, 1000));

    pthread_mutex_lock(&srv.mu);
    aslot = wm_server_get_active_slot(&srv.server, win->handle);
    assert_not_null(aslot);
    spx = (const uint32_t *)aslot->addr;
    assert_eq(expected_px_a, spx[7u * 64u + 13u]);
    assert_eq(expected_px_b, spx[63u * 64u + 63u]);
    pthread_mutex_unlock(&srv.mu);

    /* 6. Resize dual-slot promotion across 2 consecutive frames */
    assert_eq(0, wm_surface_resize(surf, 96u, 48u));
    wm_buffer_t br0, br1;
    assert_eq(0, wm_surface_acquire_buffer(surf, &br0));
    assert_eq(96u, br0.width);
    assert_eq(48u, br0.height);
    fill_rect_px(br0.pixels, br0.stride / 4u, 0, 0, 96, 48, 0xFF445566u);
    assert_eq(0, wm_surface_commit(surf, &br0));
    assert_eq(0, wm_client_roundtrip(tcp_cli, 1000));

    assert_eq(0, wm_surface_acquire_buffer(surf, &br1));
    assert_true(br1.buffer_id != br0.buffer_id);
    fill_rect_px(br1.pixels, br1.stride / 4u, 0, 0, 96, 48, 0xFF778899u);
    assert_eq(0, wm_surface_commit(surf, &br1));
    assert_eq(0, wm_client_roundtrip(tcp_cli, 1000));

    pthread_mutex_lock(&srv.mu);
    aslot = wm_server_get_active_slot(&srv.server, win->handle);
    assert_not_null(aslot);
    assert_eq(96u, aslot->width);
    assert_eq(48u, aslot->height);
    spx = (const uint32_t *)aslot->addr;
    assert_eq(0xFF778899u, spx[47u * 96u + 95u]);
    pthread_mutex_unlock(&srv.mu);

    /* 7. Abnormal disconnect cleanup */
    wm_disconnect(tcp_cli);
    wm_disconnect(unix_cli);

    bool cleaned = false;
    for (int i = 0; i < 50; i++) {
        pthread_mutex_lock(&srv.mu);
        uint64_t total_inline = 0;
        uint32_t active_clients = wm_server_client_count(&srv.server);
        for (uint32_t c = 0; c < WM_MAX_CLIENTS; c++) {
            if (srv.server.clients[c].in_use) {
                total_inline += srv.server.clients[c].inline_bytes_total;
            }
        }
        pthread_mutex_unlock(&srv.mu);
        if (active_clients == 0 && total_inline == 0) {
            cleaned = true;
            break;
        }
        usleep(10000);
    }
    assert_true(cleaned);
    assert_eq(0, tcp_log.error_count);

    wm_srv_stop(&srv);
}

/* ════════════════════════════════════════════════════════════════
 *  Sub-suite B: libwm <-> tools/wm-viewer (wm_viewer_core_t)
 * ════════════════════════════════════════════════════════════════ */

typedef struct viewer_thread {
    wm_viewer_core_t *core;
    atomic_bool       stop;
    pthread_t         tid;
    pthread_mutex_t   mu;
    uint32_t          last_win_id;
    int               created_count;
    int               destroyed_count;
    int               commit_count;
    char              last_title[WM_TITLE_MAX];
    char              last_clip[256];
    int               clip_cb_count;
} viewer_thread_t;

static void vt_on_created(wm_viewer_core_t *c, uint32_t wid, uint32_t w, uint32_t h,
                          uint32_t flags, const char *title, void *ud)
{
    (void)c; (void)w; (void)h; (void)flags;
    viewer_thread_t *vt = (viewer_thread_t *)ud;
    vt->created_count++;
    vt->last_win_id = wid;
    snprintf(vt->last_title, sizeof(vt->last_title), "%s", title ? title : "");
}

static void vt_on_destroyed(wm_viewer_core_t *c, uint32_t wid, void *ud)
{
    (void)c; (void)wid;
    viewer_thread_t *vt = (viewer_thread_t *)ud;
    vt->destroyed_count++;
}

static void vt_on_title(wm_viewer_core_t *c, uint32_t wid, const char *title, void *ud)
{
    (void)c; (void)wid;
    viewer_thread_t *vt = (viewer_thread_t *)ud;
    snprintf(vt->last_title, sizeof(vt->last_title), "%s", title ? title : "");
}

static void vt_on_commit(wm_viewer_core_t *c, uint32_t wid,
                         const uint32_t *pixels, uint32_t w, uint32_t h, uint32_t stride,
                         const wm_rect_t *dmg, uint32_t dmg_count, void *ud)
{
    (void)c; (void)wid; (void)pixels; (void)w; (void)h; (void)stride;
    (void)dmg; (void)dmg_count;
    viewer_thread_t *vt = (viewer_thread_t *)ud;
    vt->commit_count++;
}

static void vt_on_clip(wm_viewer_core_t *c, const char *utf8, size_t len, void *ud)
{
    (void)c;
    viewer_thread_t *vt = (viewer_thread_t *)ud;
    vt->clip_cb_count++;
    if (len >= sizeof(vt->last_clip)) len = sizeof(vt->last_clip) - 1u;
    if (len > 0 && utf8) memcpy(vt->last_clip, utf8, len);
    vt->last_clip[len] = '\0';
}

static void *viewer_loop(void *arg)
{
    viewer_thread_t *vt = (viewer_thread_t *)arg;
    while (!atomic_load(&vt->stop)) {
        pthread_mutex_lock(&vt->mu);
        (void)wm_viewer_core_poll_once(vt->core, 5);
        pthread_mutex_unlock(&vt->mu);
        usleep(1000);
    }
    return NULL;
}

static void test_viewer_chrome_layout(void)
{
    wm_viewer_chrome_layout_t layout;

    wm_viewer_chrome_layout_for_content(640u, 400u,
                                        WM_SURFACE_FLAG_DECORATED |
                                            WM_SURFACE_FLAG_RESIZABLE,
                                        &layout);
    assert_true(layout.decorated);
    assert_true(layout.resizable);
    assert_eq(642u, layout.outer_w);
    assert_eq(443u, layout.outer_h);
    assert_eq(640u, layout.content_w);
    assert_eq(400u, layout.content_h);
    assert_eq(1, layout.content.x);
    assert_eq(42, layout.content.y);
    assert_eq(603, layout.close_btn.x);
    assert_eq(7, layout.close_btn.y);
    assert_eq(28, layout.close_btn.w);
    assert_eq(28, layout.close_btn.h);
    assert_eq(569, layout.max_btn.x);
    assert_eq(535, layout.min_btn.x);
    assert_eq(628, layout.resize_grip.x);
    assert_eq(429, layout.resize_grip.y);
    assert_eq(WM_VIEWER_CHROME_HIT_TITLEBAR,
              wm_viewer_chrome_hit_test(&layout, 0, 0));
    assert_eq(WM_VIEWER_CHROME_HIT_MIN,
              wm_viewer_chrome_hit_test(&layout, 549, 21));
    assert_eq(WM_VIEWER_CHROME_HIT_MAX,
              wm_viewer_chrome_hit_test(&layout, 583, 21));
    assert_eq(WM_VIEWER_CHROME_HIT_CLOSE,
              wm_viewer_chrome_hit_test(&layout, 617, 21));
    assert_eq(WM_VIEWER_CHROME_HIT_CLIENT,
              wm_viewer_chrome_hit_test(&layout, 100, 100));
    assert_eq(WM_VIEWER_CHROME_HIT_RESIZE_BR,
              wm_viewer_chrome_hit_test(&layout, 636, 437));
    assert_eq(WM_VIEWER_CHROME_HIT_BORDER,
              wm_viewer_chrome_hit_test(&layout, 0, 300));
    int32_t cx = 0, cy = 0;
    wm_viewer_chrome_to_content(&layout, 10, 50, &cx, &cy);
    assert_eq(9, cx);
    assert_eq(8, cy);

    wm_viewer_chrome_layout_for_content(640u, 400u,
                                        WM_SURFACE_FLAG_DECORATED, &layout);
    assert_eq(0, layout.resize_grip.w);
    assert_eq(WM_VIEWER_CHROME_HIT_CLIENT,
              wm_viewer_chrome_hit_test(&layout, 640, 440));

    wm_viewer_chrome_layout_for_content(200u, 100u, 0u, &layout);
    assert_false(layout.decorated);
    assert_eq(200u, layout.outer_w);
    assert_eq(100u, layout.outer_h);
    assert_eq(0, layout.content.x);
    assert_eq(0, layout.content.y);
    assert_eq(WM_VIEWER_CHROME_HIT_CLIENT,
              wm_viewer_chrome_hit_test(&layout, 0, 0));
    wm_viewer_chrome_to_content(&layout, 10, 20, &cx, &cy);
    assert_eq(10, cx);
    assert_eq(20, cy);

    uint32_t cw = 0u, ch = 0u;
    assert_true(wm_viewer_chrome_content_from_outer(
        642u, 443u, WM_SURFACE_FLAG_DECORATED, &cw, &ch));
    assert_eq(640u, cw);
    assert_eq(400u, ch);
    assert_false(wm_viewer_chrome_content_from_outer(
        2u, 10u, WM_SURFACE_FLAG_DECORATED, &cw, &ch));
    assert_true(wm_viewer_chrome_content_from_outer(
        200u, 100u, 0u, &cw, &ch));
    assert_eq(200u, cw);
    assert_eq(100u, ch);
}

static void test_subsuite_b_viewer_core(void)
{
    TEST_SUITE("Sub-suite B: libwm <-> tools/wm-viewer (wm_viewer_core)");
    test_viewer_chrome_layout();

    viewer_thread_t vt;
    memset(&vt, 0, sizeof(vt));
    pthread_mutex_init(&vt.mu, NULL);

    wm_viewer_callbacks_t cbs = {
        .on_surface_created   = vt_on_created,
        .on_surface_destroyed = vt_on_destroyed,
        .on_surface_title     = vt_on_title,
        .on_surface_commit    = vt_on_commit,
        .on_clipboard_set     = vt_on_clip,
    };
    vt.core = wm_viewer_core_create(1920u, 1080u, &cbs, &vt);
    assert_not_null(vt.core);
    assert_eq(0, wm_viewer_core_listen_tcp(vt.core, "127.0.0.1", 0));
    uint16_t port = wm_viewer_core_get_port(vt.core);
    assert_true(port > 0);

    atomic_store(&vt.stop, false);
    assert_eq(0, pthread_create(&vt.tid, NULL, viewer_loop, &vt));

    char endpoint[64];
    snprintf(endpoint, sizeof(endpoint), "tcp://127.0.0.1:%u", (unsigned)port);

    /* 1. Connect client A and create surface */
    client_ev_log_t log_a;
    memset(&log_a, 0, sizeof(log_a));
    wm_client_t *cli_a = wm_connect(endpoint, &g_cli_cbs, &log_a);
    assert_not_null(cli_a);
    assert_true(!wm_client_has_capability(cli_a, WM_CAP_LAYERS));
    errno = 0;
    assert_true(wm_surface_create_layer(cli_a, 80, 60, 0, WM_LAYER_OVERLAY, 0, "P") == NULL);
    assert_eq(errno, ENOTSUP);
    assert_true(wm_client_has_capability(cli_a, WM_CAP_INLINE_PIXELS));
    assert_true(wm_client_has_capability(cli_a, WM_CAP_LZ4_PIXELS));
    assert_true(wm_client_has_capability(cli_a, WM_CAP_CLIPBOARD));

    wm_surface_t *surf = wm_surface_create(cli_a, 80u, 60u,
                                           WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE,
                                           "Viewer-Win");
    assert_not_null(surf);
    assert_eq(0, wm_client_roundtrip(cli_a, 1000));

    /* Viewer automatically sends initial configure + focus */
    assert_true(log_a.configure_count >= 1);
    assert_eq(80u, log_a.last_configure.width);
    assert_eq(60u, log_a.last_configure.height);
    assert_true(log_a.focus_count >= 1);
    assert_eq(1u, log_a.last_focus.focused);

    pthread_mutex_lock(&vt.mu);
    uint32_t win_id = vt.last_win_id;
    assert_true(win_id > 0);
    assert_str_eq("Viewer-Win", vt.last_title);
    pthread_mutex_unlock(&vt.mu);

    /* 2. 2-frame in-flight pacing test */
    wm_buffer_t f0, f1, f2;
    assert_eq(0, wm_surface_acquire_buffer(surf, &f0));
    fill_rect_px(f0.pixels, f0.stride / 4u, 0, 0, 80, 60, 0xFF203040u);
    assert_eq(0, wm_surface_commit(surf, &f0));

    assert_eq(0, wm_surface_acquire_buffer(surf, &f1));
    assert_true(f1.buffer_id != f0.buffer_id);
    fill_rect_px(f1.pixels, f1.stride / 4u, 0, 0, 80, 60, 0xFF203040u);
    fill_rect_px(f1.pixels, f1.stride / 4u, 10, 10, 20, 20, 0xFFAA5500u);
    wm_rect_t d1 = { 10, 10, 20, 20 };
    assert_eq(0, wm_surface_damage(surf, &d1, 1u));
    assert_eq(0, wm_surface_commit(surf, &f1));

    /* Both slots are now in-flight before client dispatches BUFFER_RELEASE -> EAGAIN */
    errno = 0;
    assert_eq(-1, wm_surface_acquire_buffer(surf, &f2));
    assert_eq(EAGAIN, errno);

    /* Roundtrip receives BUFFER_RELEASE for f0 -> 3rd acquire succeeds */
    assert_eq(0, wm_client_roundtrip(cli_a, 1000));
    assert_eq(0, wm_surface_acquire_buffer(surf, &f2));
    assert_eq(f0.buffer_id, f2.buffer_id);
    fill_rect_px(f2.pixels, f2.stride / 4u, 10, 10, 20, 20, 0xFFAA5500u);
    fill_rect_px(f2.pixels, f2.stride / 4u, 40, 20, 16, 16, 0xFF11EE88u);
    wm_rect_t d2 = { 40, 20, 16, 16 };
    assert_eq(0, wm_surface_damage(surf, &d2, 1u));
    assert_eq(0, wm_surface_commit(surf, &f2));
    assert_eq(0, wm_client_roundtrip(cli_a, 1000));

    /* Verify viewer pixels (no stale pixels on alternating slot!) + PPM export */
    pthread_mutex_lock(&vt.mu);
    uint32_t pw = 0, ph = 0, pstride = 0;
    const uint32_t *px = wm_viewer_core_get_surface_pixels(vt.core, win_id, &pw, &ph, &pstride);
    assert_not_null(px);
    assert_eq(80u, pw);
    assert_eq(60u, ph);
    assert_eq(0xFF203040u, px[0]);
    assert_eq(0xFFAA5500u, px[15u * 80u + 15u]);
    assert_eq(0xFF11EE88u, px[25u * 80u + 45u]);

    char ppm_path[128];
    snprintf(ppm_path, sizeof(ppm_path), "/tmp/test_wm_tcp_%d.ppm", (int)getpid());
    assert_eq(0, wm_viewer_write_ppm(ppm_path, px, pw, ph, pstride));
    pthread_mutex_unlock(&vt.mu);

    FILE *fp = fopen(ppm_path, "rb");
    assert_not_null(fp);
    char hdr_buf[32] = {0};
    assert_not_null(fgets(hdr_buf, sizeof(hdr_buf), fp));
    assert_str_eq("P6\n", hdr_buf);
    fclose(fp);
    unlink(ppm_path);

    /* 3. Host -> client key, pointer, wheel, configure, resize, close */
    pthread_mutex_lock(&vt.mu);
    wm_evt_key_t kev = { .physical_key = 0x1Eu, .modifiers = 0u, .codepoint = 'a', .action = WM_KEY_DOWN };
    assert_eq(0, wm_viewer_send_key(vt.core, win_id, &kev));
    wm_evt_pointer_t pev = { .x = 22, .y = 33, .kind = WM_POINTER_WHEEL, .wheel = -3, .serial = 7u };
    assert_eq(0, wm_viewer_send_pointer(vt.core, win_id, &pev));
    uint32_t cfg_serial = 0;
    assert_eq(0, wm_viewer_send_configure(vt.core, win_id, 120u, 90u,
                                          WM_STATE_ACTIVATED | WM_STATE_RESIZING, &cfg_serial));
    assert_eq(0, wm_viewer_send_close(vt.core, win_id));
    pthread_mutex_unlock(&vt.mu);

    assert_eq(0, wm_client_roundtrip(cli_a, 1000));
    assert_eq(1, log_a.key_count);
    assert_eq(0x1Eu, log_a.last_key.physical_key);
    assert_eq((uint32_t)'a', log_a.last_key.codepoint);
    assert_eq(1, log_a.pointer_count);
    assert_eq(WM_POINTER_WHEEL, log_a.last_pointer.kind);
    assert_eq(-3, log_a.last_pointer.wheel);
    assert_eq(cfg_serial, log_a.last_configure.serial);
    assert_eq(120u, log_a.last_configure.width);
    assert_eq(90u, log_a.last_configure.height);
    assert_eq(1, log_a.close_count);

    /* Client acks configure and resizes */
    assert_eq(0, wm_surface_ack_configure(surf, cfg_serial));
    assert_eq(0, wm_surface_resize(surf, 120u, 90u));
    wm_buffer_t br;
    assert_eq(0, wm_surface_acquire_buffer(surf, &br));
    fill_noise_px(br.pixels, br.stride / 4u, 120u, 90u, 0x12345678u);
    uint32_t noise_sample = br.pixels[89u * 120u + 119u];
    assert_eq(0, wm_surface_commit(surf, &br));
    assert_eq(0, wm_client_roundtrip(cli_a, 1000));

    pthread_mutex_lock(&vt.mu);
    px = wm_viewer_core_get_surface_pixels(vt.core, win_id, &pw, &ph, &pstride);
    assert_not_null(px);
    assert_eq(120u, pw);
    assert_eq(90u, ph);
    assert_eq(noise_sample, px[89u * 120u + 119u]);
    pthread_mutex_unlock(&vt.mu);

    /* 4. Cross-window clipboard synchronization (client A -> viewer -> client B, and host -> client A) */
    client_ev_log_t log_b;
    memset(&log_b, 0, sizeof(log_b));
    wm_client_t *cli_b = wm_connect(endpoint, &g_cli_cbs, &log_b);
    assert_not_null(cli_b);

    assert_eq(0, wm_clipboard_set_text(cli_a, "hello-from-os01", 15u));
    assert_eq(0, wm_client_roundtrip(cli_a, 1000));
    assert_eq(0, wm_client_roundtrip(cli_b, 1000));
    assert_true(log_b.clip_changed_count >= 1);

    uint32_t clip_ser = 0;
    assert_eq(0, wm_clipboard_request(cli_b, &clip_ser));
    assert_eq(0, wm_client_roundtrip(cli_b, 1000));
    assert_eq(1, log_b.clip_data_count);
    assert_str_eq("hello-from-os01", log_b.clip_text);

    pthread_mutex_lock(&vt.mu);
    assert_str_eq("hello-from-os01", vt.last_clip);
    assert_eq(0, wm_viewer_set_clipboard(vt.core, "from-workstation", 16u));
    pthread_mutex_unlock(&vt.mu);

    assert_eq(0, wm_client_roundtrip(cli_a, 1000));
    assert_true(log_a.clip_changed_count >= 1);
    assert_eq(0, wm_clipboard_request(cli_a, &clip_ser));
    assert_eq(0, wm_client_roundtrip(cli_a, 1000));
    assert_str_eq("from-workstation", log_a.clip_text);

    /* 5. Abnormal disconnect cleanup */
    wm_disconnect(cli_a);
    wm_disconnect(cli_b);

    bool cleaned = false;
    for (int i = 0; i < 50; i++) {
        pthread_mutex_lock(&vt.mu);
        uint32_t cc = wm_viewer_core_client_count(vt.core);
        uint32_t sc = wm_viewer_core_surface_count(vt.core);
        uint64_t ib = wm_viewer_core_total_inline_bytes(vt.core);
        pthread_mutex_unlock(&vt.mu);
        if (cc == 0 && sc == 0 && ib == 0) {
            cleaned = true;
            break;
        }
        usleep(10000);
    }
    assert_true(cleaned);

    /* 6. wm-viewer IDL alignment:
     *    - pre-handshake non-HELLO -> WM_EVT_ERROR with hdr.version == 1 & WM_ERR_PROTOCOL
     *    - ACK_CONFIGURE & REQUEST_GRAB accepted as explicit no-ops
     *    - DAMAGE count=0, CREATE_SURFACE non-NUL title, ATTACH_INLINE reserved!=0 -> WM_ERR_INVALID_ARG
     *    - ATTACH_SHM over TCP -> WM_ERR_PROTOCOL
     */
    {
        uint16_t vport = wm_viewer_core_get_port(vt.core);
        struct sockaddr_in sa;
        memset(&sa, 0, sizeof(sa));
        sa.sin_family = AF_INET;
        sa.sin_port = htons(vport);
        sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

        uint8_t wbuf[512], rbuf[512];
        size_t wlen = 0, cons = 0;
        wm_msg_hdr_t rhdr;
        const uint8_t *rpay = NULL;
        wm_evt_error_t err;

        /* (a) Pre-handshake non-HELLO -> WM_EVT_ERROR with hdr.version == 1 */
        int raw_fd = socket(AF_INET, SOCK_STREAM, 0);
        assert_true(raw_fd >= 0);
        assert_eq(0, connect(raw_fd, (struct sockaddr *)&sa, sizeof(sa)));
        wm_req_ping_t ping = { .serial = 7u };
        assert_eq(0, wm_proto_encode_frame_ex(wbuf, sizeof(wbuf), WM_PROTO_VERSION_V2,
                                              WM_REQ_PING, 0u, &ping, sizeof(ping), &wlen));
        assert_eq((ssize_t)wlen, send(raw_fd, wbuf, wlen, 0));
        ssize_t rn = -1;
        for (int i = 0; i < 50; i++) {
            rn = recv(raw_fd, rbuf, sizeof(rbuf), MSG_DONTWAIT);
            if (rn > 0) break;
            usleep(5000);
        }
        assert_true(rn > 0);
        assert_eq(1, wm_proto_try_decode_frame(rbuf, (size_t)rn, &rhdr, &rpay, &cons));
        assert_eq(WM_PROTO_VERSION, rhdr.version);
        assert_eq(WM_EVT_ERROR, rhdr.type);
        memcpy(&err, rpay, sizeof(err));
        assert_eq(WM_ERR_PROTOCOL, err.code);
        close(raw_fd);

        /* (b) Handshake v2 + no-op ACK_CONFIGURE/REQUEST_GRAB + INVALID_ARG/PROTOCOL checks */
        raw_fd = socket(AF_INET, SOCK_STREAM, 0);
        assert_true(raw_fd >= 0);
        assert_eq(0, connect(raw_fd, (struct sockaddr *)&sa, sizeof(sa)));
        wm_req_hello_t hi = { .client_version = WM_PROTO_VERSION_V2,
                              .capabilities = WM_CAP_INLINE_PIXELS | WM_CAP_CLIPBOARD };
        assert_eq(0, wm_proto_encode_frame_ex(wbuf, sizeof(wbuf), WM_PROTO_VERSION_V2,
                                              WM_REQ_HELLO, 0u, &hi, sizeof(hi), &wlen));
        assert_eq((ssize_t)wlen, send(raw_fd, wbuf, wlen, 0));
        rn = -1;
        for (int i = 0; i < 50; i++) {
            rn = recv(raw_fd, rbuf, sizeof(rbuf), MSG_DONTWAIT);
            if (rn > 0) break;
            usleep(5000);
        }
        assert_true(rn > 0);
        assert_eq(1, wm_proto_try_decode_frame_ex(rbuf, (size_t)rn, WM_V2_MAX_PAYLOAD_BYTES, &rhdr, &rpay, &cons));
        assert_eq(WM_EVT_WELCOME, rhdr.type);

        /* No-op ACK_CONFIGURE + REQUEST_GRAB followed by PING -> PONG */
        wm_req_ack_configure_t ack = { .serial = 1u };
        assert_eq(0, wm_proto_encode_frame_ex(wbuf, sizeof(wbuf), WM_PROTO_VERSION_V2,
                                              WM_REQ_ACK_CONFIGURE, 1u, &ack, sizeof(ack), &wlen));
        assert_eq((ssize_t)wlen, send(raw_fd, wbuf, wlen, 0));
        wm_req_grab_t grab = { .grab_mask = 1u, .flags = 0u };
        assert_eq(0, wm_proto_encode_frame_ex(wbuf, sizeof(wbuf), WM_PROTO_VERSION_V2,
                                              WM_REQ_REQUEST_GRAB, 1u, &grab, sizeof(grab), &wlen));
        assert_eq((ssize_t)wlen, send(raw_fd, wbuf, wlen, 0));
        assert_eq(0, wm_proto_encode_frame_ex(wbuf, sizeof(wbuf), WM_PROTO_VERSION_V2,
                                              WM_REQ_PING, 0u, &ping, sizeof(ping), &wlen));
        assert_eq((ssize_t)wlen, send(raw_fd, wbuf, wlen, 0));
        rn = -1;
        for (int i = 0; i < 50; i++) {
            rn = recv(raw_fd, rbuf, sizeof(rbuf), MSG_DONTWAIT);
            if (rn > 0) break;
            usleep(5000);
        }
        assert_true(rn > 0);
        assert_eq(1, wm_proto_try_decode_frame_ex(rbuf, (size_t)rn, WM_V2_MAX_PAYLOAD_BYTES, &rhdr, &rpay, &cons));
        assert_eq(WM_EVT_PONG, rhdr.type);

        /* DAMAGE count=0 -> WM_ERR_INVALID_ARG */
        wm_req_damage_t dmg0 = { .count = 0u };
        assert_eq(0, wm_proto_encode_frame_ex(wbuf, sizeof(wbuf), WM_PROTO_VERSION_V2,
                                              WM_REQ_DAMAGE, 1u, &dmg0, sizeof(dmg0), &wlen));
        assert_eq((ssize_t)wlen, send(raw_fd, wbuf, wlen, 0));
        rn = -1;
        for (int i = 0; i < 50; i++) {
            rn = recv(raw_fd, rbuf, sizeof(rbuf), MSG_DONTWAIT);
            if (rn > 0) break;
            usleep(5000);
        }
        assert_true(rn > 0);
        assert_eq(1, wm_proto_try_decode_frame_ex(rbuf, (size_t)rn, WM_V2_MAX_PAYLOAD_BYTES, &rhdr, &rpay, &cons));
        assert_eq(WM_EVT_ERROR, rhdr.type);
        memcpy(&err, rpay, sizeof(err));
        assert_eq(WM_ERR_INVALID_ARG, err.code);

        /* CREATE_SURFACE non-NUL title -> WM_ERR_INVALID_ARG */
        wm_req_create_surface_t bad_cs;
        memset(&bad_cs, 'A', sizeof(bad_cs));
        bad_cs.surface_id = 9u;
        bad_cs.width = 64u;
        bad_cs.height = 64u;
        bad_cs.flags = 0u;
        assert_eq(0, wm_proto_encode_frame_ex(wbuf, sizeof(wbuf), WM_PROTO_VERSION_V2,
                                              WM_REQ_CREATE_SURFACE, 0u, &bad_cs, sizeof(bad_cs), &wlen));
        assert_eq((ssize_t)wlen, send(raw_fd, wbuf, wlen, 0));
        rn = -1;
        for (int i = 0; i < 50; i++) {
            rn = recv(raw_fd, rbuf, sizeof(rbuf), MSG_DONTWAIT);
            if (rn > 0) break;
            usleep(5000);
        }
        assert_true(rn > 0);
        assert_eq(1, wm_proto_try_decode_frame_ex(rbuf, (size_t)rn, WM_V2_MAX_PAYLOAD_BYTES, &rhdr, &rpay, &cons));
        assert_eq(WM_EVT_ERROR, rhdr.type);
        memcpy(&err, rpay, sizeof(err));
        assert_eq(WM_ERR_INVALID_ARG, err.code);

        /* CLIPBOARD_SET reserved!=0 -> WM_ERR_INVALID_ARG */
        wm_req_clipboard_set_t bad_cs_res;
        memset(&bad_cs_res, 0, sizeof(bad_cs_res));
        bad_cs_res.mime_type = WM_CLIP_MIME_TEXT_UTF8;
        bad_cs_res.byte_len = 0u;
        bad_cs_res.reserved = 1u;
        assert_eq(0, wm_proto_encode_frame_ex(wbuf, sizeof(wbuf), WM_PROTO_VERSION_V2,
                                              WM_REQ_CLIPBOARD_SET, 0u, &bad_cs_res, sizeof(bad_cs_res), &wlen));
        assert_eq((ssize_t)wlen, send(raw_fd, wbuf, wlen, 0));
        rn = -1;
        for (int i = 0; i < 50; i++) {
            rn = recv(raw_fd, rbuf, sizeof(rbuf), MSG_DONTWAIT);
            if (rn > 0) break;
            usleep(5000);
        }
        assert_true(rn > 0);
        assert_eq(1, wm_proto_try_decode_frame_ex(rbuf, (size_t)rn, WM_V2_MAX_PAYLOAD_BYTES, &rhdr, &rpay, &cons));
        assert_eq(WM_EVT_ERROR, rhdr.type);
        memcpy(&err, rpay, sizeof(err));
        assert_eq(WM_ERR_INVALID_ARG, err.code);

        /* ATTACH_SHM over TCP -> WM_ERR_PROTOCOL */
        wm_req_attach_shm_t shm;
        memset(&shm, 0, sizeof(shm));
        shm.format = WM_FORMAT_XRGB8888;
        assert_eq(0, wm_proto_encode_frame_ex(wbuf, sizeof(wbuf), WM_PROTO_VERSION_V2,
                                              WM_REQ_ATTACH_SHM, 1u, &shm, sizeof(shm), &wlen));
        assert_eq((ssize_t)wlen, send(raw_fd, wbuf, wlen, 0));
        rn = -1;
        for (int i = 0; i < 50; i++) {
            rn = recv(raw_fd, rbuf, sizeof(rbuf), MSG_DONTWAIT);
            if (rn > 0) break;
            usleep(5000);
        }
        assert_true(rn > 0);
        assert_eq(1, wm_proto_try_decode_frame_ex(rbuf, (size_t)rn, WM_V2_MAX_PAYLOAD_BYTES, &rhdr, &rpay, &cons));
        assert_eq(WM_EVT_ERROR, rhdr.type);
        memcpy(&err, rpay, sizeof(err));
        assert_eq(WM_ERR_PROTOCOL, err.code);

        close(raw_fd);
    }

    atomic_store(&vt.stop, true);
    pthread_join(vt.tid, NULL);
    wm_viewer_core_destroy(vt.core);
    pthread_mutex_destroy(&vt.mu);
}

static int raw_tcp_connect(uint16_t port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static ssize_t raw_send_all(int fd, const void *buf, size_t n)
{
    const uint8_t *p = (const uint8_t *)buf;
    size_t sent = 0;
    while (sent < n) {
        ssize_t r = send(fd, p + sent, n - sent, 0);
        if (r <= 0) return -1;
        sent += (size_t)r;
    }
    return (ssize_t)sent;
}

static ssize_t raw_recv_frame(int fd, uint8_t *buf, size_t cap,
                              wm_msg_hdr_t *out_hdr, const uint8_t **out_pay)
{
    size_t len = 0;
    while (len < cap) {
        size_t consumed = 0;
        int rc = wm_proto_try_decode_frame_ex(buf, len, WM_V2_MAX_PAYLOAD_BYTES,
                                              out_hdr, out_pay, &consumed);
        if (rc == 1) return (ssize_t)consumed;
        if (rc < 0) return -1;
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        int pr = poll(&pfd, 1, 1000);
        if (pr <= 0) return -1;
        ssize_t r = recv(fd, buf + len, cap - len, 0);
        if (r <= 0) return -1;
        len += (size_t)r;
    }
    return -1;
}

static void test_wm_layer_inline_budget(void)
{
    wm_srv_thread_t srv;
    assert_eq(0, wm_srv_start_ex(&srv, 4096, 4096));
    uint16_t port = srv.server.tcp_listen_port;

    int fd1 = raw_tcp_connect(port);
    int fd2 = raw_tcp_connect(port);
    assert_true(fd1 >= 0 && fd2 >= 0);

    uint8_t wbuf[256], rbuf[256];
    size_t wlen = 0;
    wm_msg_hdr_t rhdr;
    const uint8_t *rpay = NULL;

    wm_req_hello_t hello = {
        .client_version = WM_PROTO_VERSION_V2,
        .capabilities = WM_CAP_INLINE_PIXELS | WM_CAP_LZ4_PIXELS | WM_CAP_LAYERS,
    };
    assert_eq(0, wm_proto_encode_frame(wbuf, sizeof(wbuf), WM_REQ_HELLO, 0u,
                                       &hello, sizeof(hello), &wlen));
    assert_eq((ssize_t)wlen, raw_send_all(fd1, wbuf, wlen));
    assert_eq((ssize_t)wlen, raw_send_all(fd2, wbuf, wlen));
    assert_true(raw_recv_frame(fd1, rbuf, sizeof(rbuf), &rhdr, &rpay) > 0);
    assert_eq(WM_EVT_WELCOME, rhdr.type);
    wm_evt_welcome_t wel;
    memcpy(&wel, rpay, sizeof(wel));
    assert_eq(WM_CAP_LAYERS, wel.capabilities & WM_CAP_LAYERS);
    assert_true(raw_recv_frame(fd2, rbuf, sizeof(rbuf), &rhdr, &rpay) > 0);

    /* Create a NORMAL surface occupying 16 MiB (4096x1024). */
    wm_req_create_layer_surface_t norm = {
        .surface_id = 1u, .width = 4096u, .height = 1024u,
        .flags = 0u, .layer = WM_LAYER_NORMAL, .exclusive_zone = 0u,
    };
    assert_eq(0, wm_proto_encode_frame(wbuf, sizeof(wbuf), WM_REQ_CREATE_LAYER_SURFACE, 0u,
                                       &norm, sizeof(norm), &wlen));
    assert_eq((ssize_t)wlen, raw_send_all(fd1, wbuf, wlen));
    wm_req_attach_inline_t a16 = {
        .buffer_id = 0u, .buffer_gen = 1u,
        .width = 4096u, .height = 1024u, .stride = 4096u * 4u,
        .format = WM_FORMAT_XRGB8888, .byte_size = 16u * 1024u * 1024u,
    };
    assert_eq(0, wm_proto_encode_frame(wbuf, sizeof(wbuf), WM_REQ_ATTACH_INLINE, 1u,
                                       &a16, sizeof(a16), &wlen));
    assert_eq((ssize_t)wlen, raw_send_all(fd1, wbuf, wlen));

    /* Create a positive-zone TOP 4096x2048 (32 MiB/slot). Slot 0 fits (48 MiB total), slot 1 exceeds 64 MiB. */
    wm_req_create_layer_surface_t top = {
        .surface_id = 2u, .width = 4096u, .height = 2048u,
        .flags = 0u, .layer = WM_LAYER_TOP, .exclusive_zone = 2048u,
    };
    assert_eq(0, wm_proto_encode_frame(wbuf, sizeof(wbuf), WM_REQ_CREATE_LAYER_SURFACE, 0u,
                                       &top, sizeof(top), &wlen));
    assert_eq((ssize_t)wlen, raw_send_all(fd1, wbuf, wlen));
    wm_req_attach_inline_t a32 = {
        .buffer_id = 0u, .buffer_gen = 1u,
        .width = 4096u, .height = 2048u, .stride = 4096u * 4u,
        .format = WM_FORMAT_XRGB8888, .byte_size = 32u * 1024u * 1024u,
    };
    assert_eq(0, wm_proto_encode_frame(wbuf, sizeof(wbuf), WM_REQ_ATTACH_INLINE, 2u,
                                       &a32, sizeof(a32), &wlen));
    assert_eq((ssize_t)wlen, raw_send_all(fd1, wbuf, wlen));
    a32.buffer_id = 1u;
    assert_eq(0, wm_proto_encode_frame(wbuf, sizeof(wbuf), WM_REQ_ATTACH_INLINE, 2u,
                                       &a32, sizeof(a32), &wlen));
    assert_eq((ssize_t)wlen, raw_send_all(fd1, wbuf, wlen));

    assert_true(raw_recv_frame(fd1, rbuf, sizeof(rbuf), &rhdr, &rpay) > 0);
    assert_eq(WM_EVT_ERROR, rhdr.type);
    wm_evt_error_t err;
    memcpy(&err, rpay, sizeof(err));
    assert_eq(WM_ERR_NO_MEMORY, err.code);
    assert_eq(WM_REQ_ATTACH_INLINE, err.req_type);

    pthread_mutex_lock(&srv.mu);
    assert_eq(0u, srv.server.scene.work_top);
    uint64_t found_bytes = 0;
    for (uint32_t i = 0; i < WM_MAX_CLIENTS; i++) {
        if (srv.server.clients[i].in_use && srv.server.clients[i].inline_bytes_total > found_bytes) {
            found_bytes = srv.server.clients[i].inline_bytes_total;
        }
    }
    assert_eq(48u * 1024u * 1024u, found_bytes);
    pthread_mutex_unlock(&srv.mu);

    /* While fd1 holds the positive-zone TOP reservation, fd2 is rejected. */
    assert_eq(0, wm_proto_encode_frame(wbuf, sizeof(wbuf), WM_REQ_CREATE_LAYER_SURFACE, 0u,
                                       &top, sizeof(top), &wlen));
    assert_eq((ssize_t)wlen, raw_send_all(fd2, wbuf, wlen));
    assert_true(raw_recv_frame(fd2, rbuf, sizeof(rbuf), &rhdr, &rpay) > 0);
    assert_eq(WM_EVT_ERROR, rhdr.type);
    memcpy(&err, rpay, sizeof(err));
    assert_eq(WM_ERR_INVALID_ARG, err.code);

    /* Destroying fd1's TOP frees the reservation immediately for fd2. */
    assert_eq(0, wm_proto_encode_frame(wbuf, sizeof(wbuf), WM_REQ_DESTROY_SURFACE, 2u,
                                       NULL, 0u, &wlen));
    assert_eq((ssize_t)wlen, raw_send_all(fd1, wbuf, wlen));
    wm_req_ping_t ping = { .serial = 1u };
    assert_eq(0, wm_proto_encode_frame(wbuf, sizeof(wbuf), WM_REQ_PING, 0u,
                                       &ping, sizeof(ping), &wlen));
    assert_eq((ssize_t)wlen, raw_send_all(fd1, wbuf, wlen));
    assert_true(raw_recv_frame(fd1, rbuf, sizeof(rbuf), &rhdr, &rpay) > 0);
    assert_eq(WM_EVT_PONG, rhdr.type);

    assert_eq(0, wm_proto_encode_frame(wbuf, sizeof(wbuf), WM_REQ_CREATE_LAYER_SURFACE, 0u,
                                       &top, sizeof(top), &wlen));
    assert_eq((ssize_t)wlen, raw_send_all(fd2, wbuf, wlen));
    assert_eq(0, wm_proto_encode_frame(wbuf, sizeof(wbuf), WM_REQ_PING, 0u,
                                       &ping, sizeof(ping), &wlen));
    assert_eq((ssize_t)wlen, raw_send_all(fd2, wbuf, wlen));
    assert_true(raw_recv_frame(fd2, rbuf, sizeof(rbuf), &rhdr, &rpay) > 0);
    assert_eq(WM_EVT_PONG, rhdr.type);

    /* Disconnect fd2 (unmapped reservation) frees it again. */
    close(fd2);
    usleep(50000);
    close(fd1);
    wm_srv_stop(&srv);
}

static void test_wm_layer_client_tcp(void)
{
    wm_srv_thread_t srv;
    assert_eq(0, wm_srv_start_ex(&srv, 4096, 4096));
    char endpoint[64];
    snprintf(endpoint, sizeof(endpoint), "tcp://127.0.0.1:%u", (unsigned)srv.server.tcp_listen_port);

    client_ev_log_t log;
    memset(&log, 0, sizeof(log));
    wm_client_t *cli = wm_connect(endpoint, &g_cli_cbs, &log);
    assert_not_null(cli);
    assert_true(wm_client_has_capability(cli, WM_CAP_LAYERS));

    /* Invalid zone rejected locally with EINVAL */
    errno = 0;
    assert_null(wm_surface_create_layer(cli, 4096u, 32u, 0u, WM_LAYER_TOP, 16u, "BadBar"));
    assert_eq(errno, EINVAL);

    /* 4096x2049 NORMAL double-buffer exceeds 64 MiB TCP budget -> ENOMEM locally */
    errno = 0;
    assert_null(wm_surface_create_layer(cli, 4096u, 2049u,
                                        WM_SURFACE_FLAG_DECORATED, WM_LAYER_NORMAL, 0u, "TooBig"));
    assert_eq(errno, ENOMEM);

    /* Valid TOP surface creation, roundtrip, double-buffer commit */
    wm_surface_t *bar = wm_surface_create_layer(cli, 4096u, 64u, 0u, WM_LAYER_TOP, 64u, "Bar");
    assert_not_null(bar);
    assert_eq(0, wm_client_roundtrip(cli, 1000));
    assert_eq(0, log.error_count);

    /* Fixed-size layer resize rejected locally with EINVAL */
    errno = 0;
    assert_eq(-1, wm_surface_resize(bar, 4096u, 32u));
    assert_eq(errno, EINVAL);

    wm_buffer_t buf;
    assert_eq(0, wm_surface_acquire_buffer(bar, &buf));
    fill_rect_px(buf.pixels, buf.stride / 4u, 0u, 0u, buf.width, buf.height, 0x00112233u);
    assert_eq(0, wm_surface_commit(bar, &buf));
    assert_eq(0, wm_client_roundtrip(cli, 1000));

    pthread_mutex_lock(&srv.mu);
    assert_eq(64u, srv.server.scene.work_top);
    wm_window_t *bw = wm_scene_find_by_client_surface(&srv.server.scene, 0u, wm_surface_get_id(bar));
    assert_not_null(bw);
    const wm_shm_slot_t *slot = wm_server_get_active_slot(&srv.server, bw->handle);
    assert_not_null(slot);
    assert_not_null(slot->addr);
    assert_eq(0x00112233u, ((const uint32_t *)slot->addr)[0]);
    pthread_mutex_unlock(&srv.mu);

    /* Second surface (4096x2048 = 32 MiB/slot) fits in theory, but existing Bar uses ~2 MiB
     * so total exceeds 64 MiB -> server rejects slot 1 with WM_ERR_NO_MEMORY via on_error. */
    wm_surface_t *big = wm_surface_create_layer(cli, 4096u, 2048u,
                                                WM_SURFACE_FLAG_DECORATED, WM_LAYER_NORMAL, 0u, "Big");
    assert_not_null(big);
    assert_eq(0, wm_client_roundtrip(cli, 2000));
    assert_true(log.error_count >= 1);
    assert_eq(WM_ERR_NO_MEMORY, log.last_error.code);
    wm_surface_destroy(big);
    wm_surface_destroy(bar);
    assert_eq(0, wm_client_roundtrip(cli, 1000));

    /* After destroying both, creating 4096x2048 succeeds cleanly. */
    log.error_count = 0;
    big = wm_surface_create_layer(cli, 4096u, 2048u,
                                  WM_SURFACE_FLAG_DECORATED, WM_LAYER_NORMAL, 0u, "BigOK");
    assert_not_null(big);
    assert_eq(0, wm_client_roundtrip(cli, 2000));
    assert_eq(0, log.error_count);
    wm_surface_destroy(big);

    wm_disconnect(cli);
    wm_srv_stop(&srv);
}

static int tcp_raw_wait_pong(int fd, uint32_t serial,
                             wm_evt_error_t *out_err, bool *out_seen)
{
    if (out_seen) *out_seen = false;
    uint8_t wbuf[64];
    size_t wlen = 0;
    wm_req_ping_t ping = { .serial = serial, .reserved = 0u };
    if (wm_proto_encode_frame(wbuf, sizeof(wbuf), WM_REQ_PING, 0u,
                              &ping, sizeof(ping), &wlen) != 0) return -1;
    if (raw_send_all(fd, wbuf, wlen) < 0) return -1;
    uint8_t rbuf[2048];
    size_t rx_len = 0;
    for (int iter = 0; iter < 40; iter++) {
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        int pr = poll(&pfd, 1, 10);
        if (pr > 0) {
            ssize_t n = recv(fd, rbuf + rx_len, sizeof(rbuf) - rx_len, 0);
            if (n > 0) rx_len += (size_t)n;
        }
        size_t off = 0;
        while (off < rx_len) {
            wm_msg_hdr_t h;
            const uint8_t *p = NULL;
            size_t consumed = 0;
            int rc = wm_proto_try_decode_frame_ex(rbuf + off, rx_len - off,
                                                  WM_V2_MAX_PAYLOAD_BYTES,
                                                  &h, &p, &consumed);
            if (rc != 1) break;
            if (h.type == WM_EVT_ERROR && h.length == sizeof(*out_err)) {
                if (out_err) memcpy(out_err, p, sizeof(*out_err));
                if (out_seen) *out_seen = true;
            } else if (h.type == WM_EVT_PONG && h.length == sizeof(wm_evt_pong_t)) {
                wm_evt_pong_t pg;
                memcpy(&pg, p, sizeof(pg));
                if (pg.serial == serial) return 0;
            }
            off += consumed;
        }
        if (off > 0) {
            memmove(rbuf, rbuf + off, rx_len - off);
            rx_len -= off;
        }
    }
    return -1;
}

static int tcp_raw_frame(int fd, uint16_t type, uint32_t obj,
                         const void *payload, uint32_t len)
{
    uint8_t buf[256];
    size_t out = 0;
    if (wm_proto_encode_frame(buf, sizeof(buf), type, obj, payload, len, &out) != 0)
        return -1;
    return raw_send_all(fd, buf, out) < 0 ? -1 : 0;
}

static void test_wm_layer_v2_inline_budget(void)
{
    TEST_SUITE("TCP v2 capability intersection and inline pixel budget");
    wm_srv_thread_t srv;
    assert_eq(0, wm_srv_start_ex(&srv, 4096, 4096));
    uint16_t port = srv.server.tcp_listen_port;

    int fd1 = raw_tcp_connect(port);
    int fd2 = raw_tcp_connect(port);
    assert_true(fd1 >= 0 && fd2 >= 0);

    uint8_t rbuf[512];
    wm_msg_hdr_t rhdr;
    const uint8_t *rpay = NULL;
    wm_req_hello_t hello = {
        .client_version = WM_PROTO_VERSION_V2,
        .capabilities = WM_CAP_INLINE_PIXELS | WM_CAP_LZ4_PIXELS |
                        WM_CAP_LAYERS | WM_CAP_LAYER_V2,
    };
    assert_eq(tcp_raw_frame(fd1, WM_REQ_HELLO, 0u, &hello, sizeof(hello)), 0);
    wm_req_hello_t hello2 = hello;
    hello2.capabilities &= ~WM_CAP_LAYER_V2;
    assert_eq(tcp_raw_frame(fd2, WM_REQ_HELLO, 0u, &hello2, sizeof(hello2)), 0);
    assert_true(raw_recv_frame(fd1, rbuf, sizeof(rbuf), &rhdr, &rpay) > 0);
    assert_eq(rhdr.type, WM_EVT_WELCOME);
    wm_evt_welcome_t wel;
    memcpy(&wel, rpay, sizeof(wel));
    assert_true((wel.capabilities & WM_CAP_LAYER_V2) != 0u);
    assert_true(raw_recv_frame(fd2, rbuf, sizeof(rbuf), &rhdr, &rpay) > 0);
    memcpy(&wel, rpay, sizeof(wel));
    assert_true((wel.capabilities & WM_CAP_LAYER_V2) == 0u);

    /* v2 request on fd2 without capability -> PERMISSION. */
    wm_req_create_layer_surface_v2_t top_req;
    memset(&top_req, 0, sizeof(top_req));
    top_req.surface_id = 2u;
    top_req.width = 4096u;
    top_req.height = 2048u;
    top_req.layer = WM_LAYER_TOP;
    top_req.exclusive_zone = 2048u;
    top_req.anchor = WM_LAYER_ANCHOR_TOP | WM_LAYER_ANCHOR_LEFT | WM_LAYER_ANCHOR_RIGHT;
    top_req.zone_edge = WM_LAYER_ANCHOR_TOP;
    memcpy(top_req.title, "BigV2", 6u);
    assert_eq(tcp_raw_frame(fd2, WM_REQ_CREATE_LAYER_SURFACE_V2, 0u,
                            &top_req, sizeof(top_req)), 0);
    assert_true(raw_recv_frame(fd2, rbuf, sizeof(rbuf), &rhdr, &rpay) > 0);
    assert_eq(rhdr.type, WM_EVT_ERROR);
    wm_evt_error_t err;
    memcpy(&err, rpay, sizeof(err));
    assert_eq(err.code, WM_ERR_PROTOCOL);
    assert_eq(err.req_type, WM_REQ_CREATE_LAYER_SURFACE_V2);

    /* Occupy 16 MiB with a legacy NORMAL surface. */
    wm_req_create_layer_surface_t norm;
    memset(&norm, 0, sizeof(norm));
    norm.surface_id = 1u;
    norm.width = 4096u;
    norm.height = 1024u;
    norm.layer = WM_LAYER_NORMAL;
    assert_eq(tcp_raw_frame(fd1, WM_REQ_CREATE_LAYER_SURFACE, 0u,
                            &norm, sizeof(norm)), 0);
    wm_req_attach_inline_t a16 = {
        .buffer_id = 0u, .buffer_gen = 1u,
        .width = 4096u, .height = 1024u, .stride = 4096u * 4u,
        .format = WM_FORMAT_XRGB8888, .byte_size = 16u * 1024u * 1024u,
    };
    assert_eq(tcp_raw_frame(fd1, WM_REQ_ATTACH_INLINE, 1u, &a16, sizeof(a16)), 0);
    bool seen = false;
    assert_eq(tcp_raw_wait_pong(fd1, 10u, &err, &seen), 0);
    assert_false(seen);

    /* Create v2 TOP surface: fixed 4096x2048, two slots 32 MiB each. */
    assert_eq(tcp_raw_frame(fd1, WM_REQ_CREATE_LAYER_SURFACE_V2, 0u,
                            &top_req, sizeof(top_req)), 0);
    wm_req_attach_inline_t a32 = {
        .buffer_id = 0u, .buffer_gen = 1u,
        .width = 4096u, .height = 2048u, .stride = 4096u * 4u,
        .format = WM_FORMAT_XRGB8888, .byte_size = 32u * 1024u * 1024u,
    };
    assert_eq(tcp_raw_frame(fd1, WM_REQ_ATTACH_INLINE, 2u, &a32, sizeof(a32)), 0);
    assert_eq(tcp_raw_wait_pong(fd1, 11u, &err, &seen), 0);
    assert_false(seen);

    /* Wrong dimensions on v2 fixed surface -> INVALID_ARG. */
    wm_req_attach_inline_t a_bad = a32;
    a_bad.buffer_id = 1u;
    a_bad.buffer_gen = 2u;
    a_bad.height = 2047u;
    a_bad.byte_size = 4096u * 2047u * 4u;
    assert_eq(tcp_raw_frame(fd1, WM_REQ_ATTACH_INLINE, 2u, &a_bad, sizeof(a_bad)), 0);
    assert_eq(tcp_raw_wait_pong(fd1, 12u, &err, &seen), 0);
    assert_true(seen);
    assert_eq(err.code, WM_ERR_INVALID_ARG);
    assert_eq(err.req_type, WM_REQ_ATTACH_INLINE);

    /* Second slot pushes 16+32+32=80 MiB > 64 MiB -> NO_MEMORY. */
    a32.buffer_id = 1u;
    a32.buffer_gen = 2u;
    assert_eq(tcp_raw_frame(fd1, WM_REQ_ATTACH_INLINE, 2u, &a32, sizeof(a32)), 0);
    assert_eq(tcp_raw_wait_pong(fd1, 13u, &err, &seen), 0);
    assert_true(seen);
    assert_eq(err.code, WM_ERR_NO_MEMORY);
    assert_eq(err.req_type, WM_REQ_ATTACH_INLINE);
    pthread_mutex_lock(&srv.mu);
    uint64_t bytes = 0;
    for (uint32_t i = 0; i < WM_MAX_CLIENTS; ++i) {
        if (srv.server.clients[i].in_use &&
            srv.server.clients[i].inline_bytes_total > bytes) {
            bytes = srv.server.clients[i].inline_bytes_total;
        }
    }
    assert_eq(bytes, 48u * 1024u * 1024u);
    pthread_mutex_unlock(&srv.mu);

    /* Destroy 16 MiB surface, then slot 1 fits at exactly 64 MiB. */
    assert_eq(tcp_raw_frame(fd1, WM_REQ_DESTROY_SURFACE, 1u, NULL, 0u), 0);
    assert_eq(tcp_raw_wait_pong(fd1, 14u, &err, &seen), 0);
    assert_false(seen);
    assert_eq(tcp_raw_frame(fd1, WM_REQ_ATTACH_INLINE, 2u, &a32, sizeof(a32)), 0);
    assert_eq(tcp_raw_wait_pong(fd1, 15u, &err, &seen), 0);
    assert_false(seen);
    pthread_mutex_lock(&srv.mu);
    bytes = 0;
    for (uint32_t i = 0; i < WM_MAX_CLIENTS; ++i) {
        if (srv.server.clients[i].in_use &&
            srv.server.clients[i].inline_bytes_total > bytes) {
            bytes = srv.server.clients[i].inline_bytes_total;
        }
    }
    assert_eq(bytes, 64u * 1024u * 1024u);
    pthread_mutex_unlock(&srv.mu);

    /* Disconnect releases the v2 TOP reservation. */
    close(fd1);
    usleep(50000);
    int fd3 = raw_tcp_connect(port);
    assert_true(fd3 >= 0);
    assert_eq(tcp_raw_frame(fd3, WM_REQ_HELLO, 0u, &hello, sizeof(hello)), 0);
    assert_true(raw_recv_frame(fd3, rbuf, sizeof(rbuf), &rhdr, &rpay) > 0);
    wm_req_create_layer_surface_v2_t small_top = top_req;
    small_top.surface_id = 5u;
    small_top.width = 64u;
    small_top.height = 32u;
    small_top.exclusive_zone = 32u;
    small_top.anchor = WM_LAYER_ANCHOR_TOP | WM_LAYER_ANCHOR_LEFT;
    assert_eq(tcp_raw_frame(fd3, WM_REQ_CREATE_LAYER_SURFACE_V2, 0u,
                            &small_top, sizeof(small_top)), 0);
    assert_eq(tcp_raw_wait_pong(fd3, 16u, &err, &seen), 0);
    assert_false(seen);
    close(fd3);
    close(fd2);

    /* libwm TCP v2 local double-buffer budget -> ENOMEM before sending. */
    char endpoint[64];
    snprintf(endpoint, sizeof(endpoint), "tcp://127.0.0.1:%u", (unsigned)port);
    wm_client_t *tcp_cli = wm_connect(endpoint, NULL, NULL);
    assert_not_null(tcp_cli);
    wm_layer_params_t lp;
    memset(&lp, 0, sizeof(lp));
    lp.layer = WM_LAYER_NORMAL;
    errno = 0;
    assert_null(wm_surface_create_layer_ex(tcp_cli, 4096u, 2049u, &lp, "TooBig"));
    assert_eq(errno, ENOMEM);
    wm_disconnect(tcp_cli);
    wm_srv_stop(&srv);
}

typedef struct flood_srv {
    int listen_fd;
    char path[108];
    pthread_t tid;
    atomic_bool stop;
    bool send_welcome;
} flood_srv_t;

static void flood_send_frame(int fd, uint16_t type, uint32_t obj,
                             const void *payload, uint32_t len)
{
    uint8_t buf[256];
    size_t out = 0;
    if (wm_proto_encode_frame(buf, sizeof(buf), type, obj, payload, len, &out) == 0) {
        (void)send(fd, buf, out, MSG_NOSIGNAL);
    }
}

static void *flood_srv_main(void *arg)
{
    flood_srv_t *s = (flood_srv_t *)arg;
    int fd = -1;
    while (!atomic_load(&s->stop)) {
        struct pollfd pfd = { .fd = s->listen_fd, .events = POLLIN };
        int rc = poll(&pfd, 1, 10);
        if (rc > 0 && (pfd.revents & POLLIN)) {
            fd = accept(s->listen_fd, NULL, NULL);
            break;
        }
    }
    if (fd >= 0 && s->send_welcome) {
        wm_evt_welcome_t wel = {
            .server_version = WM_PROTO_VERSION,
            .capabilities = WM_CAP_SHM_FD | WM_CAP_LAYERS,
            .screen_width = 800u,
            .screen_height = 600u,
            .format = WM_FORMAT_XRGB8888,
            .scale_pct = 0u,
        };
        flood_send_frame(fd, WM_EVT_WELCOME, 0u, &wel, sizeof(wel));
    }
    while (fd >= 0 && !atomic_load(&s->stop)) {
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        (void)poll(&pfd, 1, 10);
        if (s->send_welcome) {
            wm_evt_key_t kev = {
                .physical_key = 0x1Eu, .modifiers = 0u, .codepoint = 'a',
                .action = WM_KEY_DOWN, .reserved = 0u,
            };
            uint8_t buf[64];
            size_t out = 0;
            if (wm_proto_encode_frame(buf, sizeof(buf), WM_EVT_KEY, 1u,
                                      &kev, sizeof(kev), &out) == 0) {
                ssize_t n = send(fd, buf, out, MSG_NOSIGNAL);
                if (n <= 0) {
                    break;
                }
            }
        }
    }
    if (fd >= 0) {
        close(fd);
    }
    return NULL;
}

static int flood_srv_start(flood_srv_t *s, const char *tag, bool send_welcome)
{
    memset(s, 0, sizeof(*s));
    s->listen_fd = -1;
    s->send_welcome = send_welcome;
    atomic_init(&s->stop, false);
    snprintf(s->path, sizeof(s->path), "/tmp/os01_flood_%d_%s.sock",
             (int)getpid(), tag);
    unlink(s->path);
    int lfd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (lfd < 0) return -1;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", s->path);
    if (bind(lfd, (const struct sockaddr *)&addr, sizeof(addr)) != 0 ||
        listen(lfd, 2) != 0) {
        close(lfd);
        unlink(s->path);
        return -1;
    }
    s->listen_fd = lfd;
    if (pthread_create(&s->tid, NULL, flood_srv_main, s) != 0) {
        close(lfd);
        unlink(s->path);
        return -1;
    }
    return 0;
}

static void flood_srv_stop(flood_srv_t *s)
{
    atomic_store(&s->stop, true);
    pthread_join(s->tid, NULL);
    if (s->listen_fd >= 0) {
        close(s->listen_fd);
        s->listen_fd = -1;
    }
    unlink(s->path);
}

static void test_wm_roundtrip_deadline(void)
{
    TEST_SUITE("libwm bounded roundtrip deadline and handshake timeout");

    flood_srv_t srv;
    assert_eq(flood_srv_start(&srv, "rt", true), 0);
    wm_client_t *cli = wm_connect(srv.path, NULL, NULL);
    assert_not_null(cli);

    struct timespec t0, t1;
    assert_eq(clock_gettime(CLOCK_MONOTONIC, &t0), 0);
    errno = 0;
    assert_eq(wm_client_roundtrip(cli, 80), -1);
    int saved_errno = errno;
    assert_eq(clock_gettime(CLOCK_MONOTONIC, &t1), 0);
    assert_eq(saved_errno, ETIMEDOUT);
    int64_t elapsed_ms = (int64_t)(t1.tv_sec - t0.tv_sec) * 1000 +
                         (int64_t)(t1.tv_nsec - t0.tv_nsec) / 1000000;
    assert_true(elapsed_ms >= 60);
    assert_true(elapsed_ms <= 500);

    wm_disconnect(cli);
    flood_srv_stop(&srv);

    /* Server accepts but never sends WELCOME: handshake times out. */
    assert_eq(flood_srv_start(&srv, "hs", false), 0);
    errno = 0;
    wm_client_t *bad = wm_connect(srv.path, NULL, NULL);
    assert_null(bad);
    assert_eq(errno, ETIMEDOUT);
    flood_srv_stop(&srv);
}

HOST_CASE(wm_tcp, test_subsuite_a_wm_server_tcp, NULL, test_subsuite_a_wm_server_tcp, NULL);
HOST_CASE(wm_tcp, test_wm_layer_inline_budget, NULL, test_wm_layer_inline_budget, NULL);
HOST_CASE(wm_tcp, test_wm_layer_v2_inline_budget, NULL, test_wm_layer_v2_inline_budget, NULL);
HOST_CASE(wm_tcp, test_wm_layer_client_tcp, NULL, test_wm_layer_client_tcp, NULL);
HOST_CASE(wm_tcp, test_subsuite_b_viewer_core, NULL, test_subsuite_b_viewer_core, NULL);
HOST_CASE(wm_tcp, test_wm_roundtrip_deadline, NULL, test_wm_roundtrip_deadline, NULL);


static void test_tcp_shell_mgmt_rejected(void)
{
    TEST_SUITE("TCP transport strips WM_CAP_SHELL_MGMT and rejects WM_REQ_SHELL_*");
    wm_server_t *srv = (wm_server_t *)calloc(1, sizeof(*srv));
    assert_not_null(srv);
    wm_server_init(srv, 800, 600);
    assert_eq(0, wm_server_listen_tcp(srv, "127.0.0.1:0"));
    assert_true(srv->tcp_listen_port > 0u);

    int cfd = socket(AF_INET, SOCK_STREAM, 0);
    assert_true(cfd >= 0);
    struct sockaddr_in sin;
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sin.sin_port = htons(srv->tcp_listen_port);
    assert_eq(0, connect(cfd, (struct sockaddr *)&sin, sizeof(sin)));
    wm_server_accept_tcp_pending(srv);
    assert_true(srv->clients[0].in_use && srv->clients[0].is_tcp);

    wm_req_hello_t hreq = {
        .client_version = WM_PROTO_VERSION_V2,
        .capabilities = WM_CAP_INLINE_PIXELS | WM_CAP_SHELL_MGMT,
        .reserved0 = 0u,
        .reserved1 = 0u,
    };
    uint8_t buf[128];
    size_t len = 0;
    assert_eq(0, wm_proto_encode_req_hello(buf, sizeof(buf), WM_PROTO_VERSION_V2, 0u, &hreq, &len));
    assert_eq((ssize_t)len, send(cfd, buf, len, MSG_NOSIGNAL));
    wm_server_handle_client_read(srv, 0u);
    wm_server_flush_all(srv);
    assert_eq(0u, (srv->clients[0].chan.negotiated_caps & WM_CAP_SHELL_MGMT));

    /* Drain WELCOME */
    wm_msg_hdr_t hdr;
    assert_eq((ssize_t)sizeof(hdr), recv(cfd, &hdr, sizeof(hdr), MSG_WAITALL));
    assert_eq((uint16_t)WM_EVT_WELCOME, hdr.type);
    uint8_t pl[64];
    assert_eq((ssize_t)hdr.length, recv(cfd, pl, hdr.length, MSG_WAITALL));
    wm_evt_welcome_t wel;
    assert_eq(0, wm_proto_decode_evt_welcome(pl, hdr.length, &wel));
    assert_eq(0u, (wel.capabilities & WM_CAP_SHELL_MGMT));

    /* Attempt WM_REQ_SHELL_LIST_WINDOWS over TCP -> WM_ERR_PROTOCOL */
    wm_req_shell_list_windows_t lreq = { .serial = 1u, .reserved = 0u };
    assert_eq(0, wm_proto_encode_req_shell_list_windows(buf, sizeof(buf), WM_PROTO_VERSION_V2, 0u, &lreq, &len));
    assert_eq((ssize_t)len, send(cfd, buf, len, MSG_NOSIGNAL));
    wm_server_handle_client_read(srv, 0u);
    wm_server_flush_all(srv);
    assert_eq((ssize_t)sizeof(hdr), recv(cfd, &hdr, sizeof(hdr), MSG_WAITALL));
    assert_eq((uint16_t)WM_EVT_ERROR, hdr.type);
    assert_eq((ssize_t)hdr.length, recv(cfd, pl, hdr.length, MSG_WAITALL));
    wm_evt_error_t eev;
    assert_eq(0, wm_proto_decode_evt_error(pl, hdr.length, &eev));
    assert_eq((uint32_t)WM_ERR_PROTOCOL, eev.code);

    close(cfd);
    wm_server_shutdown(srv);
    free(srv);
}

HOST_CASE(wm_tcp, test_tcp_shell_mgmt_rejected, NULL, test_tcp_shell_mgmt_rejected, NULL);
typedef struct cursor_cb_rec {
    pthread_mutex_t   mu;
    uint32_t          win_id;
    wm_cursor_shape_t last_shape;
    int               call_count;
} cursor_cb_rec_t;

static void vt_on_cursor_rec(wm_viewer_core_t *core, uint32_t viewer_win_id,
                             wm_cursor_shape_t shape, void *user_data)
{
    (void)core;
    cursor_cb_rec_t *rec = (cursor_cb_rec_t *)user_data;
    pthread_mutex_lock(&rec->mu);
    rec->win_id = viewer_win_id;
    rec->last_shape = shape;
    rec->call_count++;
    pthread_mutex_unlock(&rec->mu);
}

static void test_tcp_viewer_cursor_sync(void)
{
    TEST_SUITE("TCP wm-viewer cursor capability negotiation and set_cursor callback");

    cursor_cb_rec_t rec;
    memset(&rec, 0, sizeof(rec));
    pthread_mutex_init(&rec.mu, NULL);

    viewer_thread_t vt;
    memset(&vt, 0, sizeof(vt));
    pthread_mutex_init(&vt.mu, NULL);

    wm_viewer_callbacks_t cbs = {
        .on_surface_cursor = vt_on_cursor_rec,
    };
    vt.core = wm_viewer_core_create(1280u, 720u, &cbs, &rec);
    assert_not_null(vt.core);
    assert_eq(0, wm_viewer_core_listen_tcp(vt.core, "127.0.0.1", 0));
    uint16_t port = wm_viewer_core_get_port(vt.core);
    assert_true(port > 0u);

    atomic_store(&vt.stop, false);
    assert_eq(0, pthread_create(&vt.tid, NULL, viewer_loop, &vt));

    char endpoint[64];
    snprintf(endpoint, sizeof(endpoint), "tcp://127.0.0.1:%u", (unsigned)port);
    wm_client_t *cli = wm_connect(endpoint, NULL, NULL);
    assert_not_null(cli);
    assert_true(wm_client_has_capability(cli, WM_CAP_CURSOR));

    wm_surface_t *surf = wm_surface_create(cli, 320u, 200u, WM_SURFACE_FLAG_DECORATED, "TcpCur");
    assert_not_null(surf);

    assert_eq(0, wm_surface_set_cursor(surf, WM_CURSOR_TEXT));
    assert_eq(0, wm_client_roundtrip(cli, 2000));
    pthread_mutex_lock(&rec.mu);
    assert_eq(1, rec.call_count);
    assert_true(rec.win_id != 0u);
    assert_eq((uint32_t)WM_CURSOR_TEXT, (uint32_t)rec.last_shape);
    pthread_mutex_unlock(&rec.mu);

    /* Duplicate shape is deduplicated client-side (no extra callback) */
    assert_eq(0, wm_surface_set_cursor(surf, WM_CURSOR_TEXT));
    assert_eq(0, wm_client_roundtrip(cli, 2000));
    pthread_mutex_lock(&rec.mu);
    assert_eq(1, rec.call_count);
    pthread_mutex_unlock(&rec.mu);

    /* Shape change delivers updated cursor */
    assert_eq(0, wm_surface_set_cursor(surf, WM_CURSOR_RESIZE_NWSE));
    assert_eq(0, wm_client_roundtrip(cli, 2000));
    pthread_mutex_lock(&rec.mu);
    assert_eq(2, rec.call_count);
    assert_eq((uint32_t)WM_CURSOR_RESIZE_NWSE, (uint32_t)rec.last_shape);
    pthread_mutex_unlock(&rec.mu);

    wm_surface_destroy(surf);
    wm_disconnect(cli);
    atomic_store(&vt.stop, true);
    pthread_join(vt.tid, NULL);
    wm_viewer_core_destroy(vt.core);
    pthread_mutex_destroy(&vt.mu);
    pthread_mutex_destroy(&rec.mu);
}

HOST_CASE(wm_tcp, test_tcp_viewer_cursor_sync, NULL, test_tcp_viewer_cursor_sync, NULL);
HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
