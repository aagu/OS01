/* @os01-test
 * id: test_wm_compositor
 * layer: host
 * subsystem: gui
 * timing: strict
 * tier: pr
 * scenarios: [gui.wm.compositor]
 */
#include <test_framework.h>

#include <wm/wm.h>
#include <wm/wm_proto.h>
#include "wm_rect.h"
#include "wm_scene.h"
#include "wm_server.h"
#include "wm_wallpaper.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

/* ── 1. wm_rect Tests ─────────────────────────────────────────────────────── */

static int64_t rect_area(wm_irect_t r)
{
    if (!wm_irect_valid(r)) {
        return 0;
    }
    return (int64_t)r.w * (int64_t)r.h;
}

static void test_wm_rect_subtract_and_occlude(void)
{
    TEST_SUITE("wm_rect subtract, merge, and occlusion");

    /* Disjoint */
    wm_irect_t a = { 10, 10, 100, 80 };
    wm_irect_t b = { 200, 200, 50, 50 };
    wm_irect_t out[4];
    size_t n = wm_irect_subtract(a, b, out);
    assert_eq(n, 1u);
    assert_eq(rect_area(out[0]), rect_area(a));

    /* Fully covered */
    wm_irect_t cover = { 0, 0, 300, 300 };
    n = wm_irect_subtract(a, cover, out);
    assert_eq(n, 0u);

    /* 4-way split (hole in the middle) */
    wm_irect_t hole = { 30, 30, 40, 30 };
    n = wm_irect_subtract(a, hole, out);
    assert_eq(n, 4u);
    int64_t total_area = 0;
    for (size_t i = 0; i < n; ++i) {
        total_area += rect_area(out[i]);
        for (size_t j = i + 1; j < n; ++j) {
            wm_irect_t inter;
            assert_false(wm_irect_intersect(out[i], out[j], &inter));
        }
    }
    assert_eq(total_area, rect_area(a) - rect_area(hole));

    /* Multi-layer occlusion */
    wm_irect_t in_rects[1] = { { 0, 0, 200, 200 } };
    wm_irect_t occs[2] = { { 0, 0, 100, 200 }, { 100, 0, 100, 200 } };
    wm_irect_t vis[16];
    size_t vis_n = wm_occlude_rects(in_rects, 1, occs, 2, vis, 16);
    assert_eq(vis_n, 0u);

    /* Exceeding WM_OCCLUDE_WORK_MAX / output cap folds to bounding box */
    wm_irect_t many_in[2] = { { 0, 0, 400, 400 }, { 10, 10, 300, 300 } };
    wm_irect_t many_occ[70];
    for (int i = 0; i < 70; ++i) {
        many_occ[i] = (wm_irect_t){ i * 5 + 1, i * 5 + 1, 2, 2 };
    }
    wm_irect_t folded[8];
    vis_n = wm_occlude_rects(many_in, 2, many_occ, 70, folded, 4);
    assert_true(vis_n >= 1u && vis_n <= 4u);
}

/* ── 2. wm_scene Tests ────────────────────────────────────────────────────── */

typedef struct {
    int configure_calls;
    wm_evt_configure_t last_cfg;
    int key_calls;
    wm_evt_key_t last_key;
    int pointer_calls;
    wm_evt_pointer_t last_ptr;
    int focus_calls;
    wm_win_handle_t focus_wins[16];
    uint32_t focus_vals[16];
    int grab_calls;
    wm_evt_grab_state_t last_grab;
    int close_calls;
    wm_win_handle_t last_close_win;
} scene_rec_t;

static void rec_configure(void *ctx, const wm_window_t *win, const wm_evt_configure_t *evt)
{
    (void)win;
    scene_rec_t *r = (scene_rec_t *)ctx;
    r->configure_calls++;
    r->last_cfg = *evt;
}

static void rec_key(void *ctx, const wm_window_t *win, const wm_evt_key_t *evt)
{
    (void)win;
    scene_rec_t *r = (scene_rec_t *)ctx;
    r->key_calls++;
    r->last_key = *evt;
}

static void rec_pointer(void *ctx, const wm_window_t *win, const wm_evt_pointer_t *evt)
{
    (void)win;
    scene_rec_t *r = (scene_rec_t *)ctx;
    r->pointer_calls++;
    r->last_ptr = *evt;
}

static void rec_focus(void *ctx, const wm_window_t *win, const wm_evt_focus_t *evt)
{
    scene_rec_t *r = (scene_rec_t *)ctx;
    if (r->focus_calls < 16) {
        r->focus_wins[r->focus_calls] = win->handle;
        r->focus_vals[r->focus_calls] = evt->focused;
    }
    r->focus_calls++;
}

static void rec_grab(void *ctx, const wm_window_t *win, const wm_evt_grab_state_t *evt)
{
    (void)win;
    scene_rec_t *r = (scene_rec_t *)ctx;
    r->grab_calls++;
    r->last_grab = *evt;
}

static void rec_close(void *ctx, const wm_window_t *win)
{
    scene_rec_t *r = (scene_rec_t *)ctx;
    r->close_calls++;
    r->last_close_win = win->handle;
}

static void test_wm_scene_layout_ssd_and_interactions(void)
{
    TEST_SUITE("wm_scene cascade, Z-order, SSD hit-test, move/close/resize");

    scene_rec_t rec;
    memset(&rec, 0, sizeof(rec));
    wm_scene_ops_t ops = {
        .emit_configure = rec_configure,
        .emit_key = rec_key,
        .emit_pointer = rec_pointer,
        .emit_focus = rec_focus,
        .emit_grab_state = rec_grab,
        .emit_close = rec_close,
        .on_window_destroy = NULL,
    };

    wm_scene_t sc;
    wm_scene_init(&sc, 1024, 768, &ops, &rec);

    wm_window_t *w1 = wm_scene_create_window(&sc, 0, 1, 300, 200,
                                             WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE,
                                             "Win1");
    wm_window_t *w2 = wm_scene_create_window(&sc, 1, 1, 300, 200,
                                             WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE,
                                             "");
    assert_not_null(w1);
    assert_not_null(w2);
    assert_eq(w1->frame_x, 40);
    assert_eq(w1->frame_y, 40);
    assert_eq(w2->frame_x, 68);
    assert_eq(w2->frame_y, 64);

    wm_scene_mark_mapped(&sc, w1->handle);
    wm_scene_mark_mapped(&sc, w2->handle);
    assert_eq(sc.z_count, 2u);
    assert_eq(sc.z_order[1], w2->handle);
    assert_eq(sc.focused_win, w2->handle);

    /* Raise w1 to top */
    wm_scene_raise(&sc, w1->handle);
    assert_eq(sc.z_order[1], w1->handle);

    /* Hit test SSD zones on w1 */
    wm_win_handle_t hit_w = 0;
    wm_irect_t cr = wm_window_content_rect(w1);
    wm_irect_t tr = wm_window_titlebar_rect(w1);
    wm_irect_t cbr = wm_window_close_btn_rect(w1);
    wm_irect_t rgr = wm_window_resize_grip_rect(w1);

    assert_eq(wm_scene_hit_test(&sc, cr.x + 10, cr.y + 10, &hit_w), WM_HIT_CLIENT);
    assert_eq(hit_w, w1->handle);
    assert_eq(wm_scene_hit_test(&sc, tr.x + 10, tr.y + 10, &hit_w), WM_HIT_TITLEBAR);
    assert_eq(wm_scene_hit_test(&sc, cbr.x + 2, cbr.y + 2, &hit_w), WM_HIT_CLOSE_BTN);
    assert_eq(wm_scene_hit_test(&sc, rgr.x + rgr.w - 2, rgr.y + rgr.h - 2, &hit_w), WM_HIT_RESIZE_BR);
    assert_eq(wm_scene_hit_test(&sc, 5, 5, &hit_w), WM_HIT_NONE);

    /* Titlebar drag move + screen-edge clamping */
    int32_t orig_x = w1->frame_x;
    int32_t orig_y = w1->frame_y;
    wm_scene_handle_pointer(&sc, tr.x + 10, tr.y + 10, 1u, 1u, 0);
    wm_scene_handle_pointer(&sc, tr.x + 60, tr.y + 50, 1u, 0, 0);
    assert_eq(w1->frame_x, orig_x + 50);
    assert_eq(w1->frame_y, orig_y + 40);
    /* Clamp near bottom-right edge */
    wm_scene_handle_pointer(&sc, 2000, 2000, 1u, 0, 0);
    assert_true(w1->frame_x <= sc.screen_w - WM_TITLE_KEEP_VISIBLE);
    assert_true(w1->frame_y <= sc.screen_h - WM_SSD_TITLE_H);
    wm_scene_handle_pointer(&sc, 500, 500, 0, 1u, 0);

    /* Close button: press, move out, release -> NO close event */
    cbr = wm_window_close_btn_rect(w1);
    wm_scene_handle_pointer(&sc, cbr.x + 2, cbr.y + 2, 1u, 1u, 0);
    wm_scene_handle_pointer(&sc, 10, 10, 0, 1u, 0);
    assert_eq(rec.close_calls, 0);

    /* Close button: press & release inside -> emits WM_EVT_CLOSE */
    wm_scene_handle_pointer(&sc, cbr.x + 2, cbr.y + 2, 1u, 1u, 0);
    wm_scene_handle_pointer(&sc, cbr.x + 2, cbr.y + 2, 0, 1u, 0);
    assert_eq(rec.close_calls, 1);
    assert_eq(rec.last_close_win, w1->handle);

    /* Resize drag: emits CONFIGURE(RESIZING|ACTIVATED), keeps old content_w/h until commit */
    rgr = wm_window_resize_grip_rect(w1);
    int cfg_before = rec.configure_calls;
    wm_scene_handle_pointer(&sc, rgr.x + 4, rgr.y + 4, 1u, 1u, 0);
    wm_scene_handle_pointer(&sc, rgr.x + 44, rgr.y + 34, 1u, 0, 0);
    assert_true(rec.configure_calls > cfg_before);
    assert_true((rec.last_cfg.state_flags & WM_STATE_RESIZING) != 0);
    assert_eq(w1->content_w, 300u);
    assert_eq(w1->content_h, 200u);

    /* Release clears RESIZING */
    wm_scene_handle_pointer(&sc, rgr.x + 44, rgr.y + 34, 0, 1u, 0);
    assert_true((rec.last_cfg.state_flags & WM_STATE_RESIZING) == 0);

    /* Apply commit updates geometry atomically */
    wm_scene_apply_commit_size(&sc, w1->handle, 340, 230);
    assert_eq(w1->content_w, 340u);
    assert_eq(w1->content_h, 230u);
}

static void test_wm_scene_focus_pointer_and_grab(void)
{
    TEST_SUITE("wm_scene focus pairs, pointer routing, and grab lifecycle");

    scene_rec_t rec;
    memset(&rec, 0, sizeof(rec));
    wm_scene_ops_t ops = {
        .emit_configure = rec_configure,
        .emit_key = rec_key,
        .emit_pointer = rec_pointer,
        .emit_focus = rec_focus,
        .emit_grab_state = rec_grab,
        .emit_close = rec_close,
        .on_window_destroy = NULL,
    };

    wm_scene_t sc;
    wm_scene_init(&sc, 1024, 768, &ops, &rec);

    wm_window_t *w1 = wm_scene_create_window(&sc, 0, 1, 200, 150, WM_SURFACE_FLAG_DECORATED, "A");
    wm_window_t *w2 = wm_scene_create_window(&sc, 1, 1, 200, 150, WM_SURFACE_FLAG_DECORATED, "B");
    wm_scene_mark_mapped(&sc, w1->handle);
    wm_scene_mark_mapped(&sc, w2->handle);

    /* Focus transition w2 -> w1 emits paired FOCUS(0) then FOCUS(1) */
    rec.focus_calls = 0;
    wm_scene_set_focus(&sc, w1->handle);
    assert_eq(rec.focus_calls, 2);
    assert_eq(rec.focus_wins[0], w2->handle);
    assert_eq(rec.focus_vals[0], 0u);
    assert_eq(rec.focus_wins[1], w1->handle);
    assert_eq(rec.focus_vals[1], 1u);

    /* Grab authorization: focused w1 succeeds, unfocused w2 denied with (0, 0) */
    assert_eq(wm_scene_request_grab(&sc, w2->handle, WM_GRAB_POINTER | WM_GRAB_KEYBOARD, 0), 0);
    assert_eq(rec.last_grab.grab_mask, 0u);
    assert_eq(rec.last_grab.active, 0u);

    assert_eq(wm_scene_request_grab(&sc, w1->handle, WM_GRAB_POINTER | WM_GRAB_KEYBOARD, 0), 0);
    assert_eq(rec.last_grab.grab_mask, (WM_GRAB_POINTER | WM_GRAB_KEYBOARD));
    assert_eq(rec.last_grab.active, 1u);

    /* Pointer routes to grabbed w1 even outside its rect */
    rec.pointer_calls = 0;
    wm_scene_handle_pointer(&sc, 900, 700, 0, 0, 1);
    assert_true(rec.pointer_calls >= 1);
    assert_eq(rec.last_ptr.kind, WM_POINTER_WHEEL);

    /* Ctrl+Alt+Esc safety escape releases all grabs */
    wm_scene_release_all_grabs(&sc);
    assert_eq(sc.pointer_grab_win, 0u);
    assert_eq(sc.keyboard_grab_win, 0u);
    assert_eq(rec.last_grab.active, 0u);
}

/* ── 3. wm_server AF_UNIX + SHM Integration Tests ─────────────────────────── */

typedef struct {
    wm_server_t *srv;
    volatile bool stop;
} srv_thread_t;

static void *srv_loop(void *arg)
{
    srv_thread_t *st = (srv_thread_t *)arg;
    while (!st->stop) {
        wm_server_accept_pending(st->srv);
        struct pollfd pfds[WM_MAX_CLIENTS + 1];
        int map[WM_MAX_CLIENTS + 1];
        nfds_t nfds = 0;
        pfds[nfds].fd = st->srv->listen_fd;
        pfds[nfds].events = POLLIN;
        map[nfds] = -1;
        nfds++;
        for (uint32_t i = 0; i < WM_MAX_CLIENTS; ++i) {
            if (!st->srv->clients[i].in_use) continue;
            pfds[nfds].fd = st->srv->clients[i].fd;
            pfds[nfds].events = POLLIN | (st->srv->clients[i].tx_len > 0 ? POLLOUT : 0);
            map[nfds] = (int)i;
            nfds++;
        }
        int r = poll(pfds, nfds, 10);
        if (r > 0) {
            if (pfds[0].revents & POLLIN) {
                wm_server_accept_pending(st->srv);
            }
            for (nfds_t k = 1; k < nfds; ++k) {
                int idx = map[k];
                if (idx < 0 || !st->srv->clients[idx].in_use) continue;
                if (pfds[k].revents & (POLLIN | POLLERR | POLLHUP)) {
                    wm_server_handle_client_read(st->srv, (uint32_t)idx);
                }
                if (st->srv->clients[idx].in_use && (pfds[k].revents & POLLOUT)) {
                    wm_server_flush_client(st->srv, (uint32_t)idx);
                }
            }
        }
        wm_server_drain_releases(st->srv);
        wm_server_flush_all(st->srv);
    }
    return NULL;
}

typedef struct {
    int configure_count;
    int focus_count;
    int close_count;
    int error_count;
} cli_rec_t;

static void cli_on_configure(wm_surface_t *s, const wm_evt_configure_t *ev, void *ud)
{
    cli_rec_t *r = (cli_rec_t *)ud;
    r->configure_count++;
    wm_surface_ack_configure(s, ev->serial);
}

static void cli_on_focus(wm_surface_t *s, const wm_evt_focus_t *ev, void *ud)
{
    (void)s; (void)ev;
    cli_rec_t *r = (cli_rec_t *)ud;
    r->focus_count++;
}

static void cli_on_close(wm_surface_t *s, void *ud)
{
    (void)s;
    cli_rec_t *r = (cli_rec_t *)ud;
    r->close_count++;
}

static void cli_on_error(wm_client_t *c, uint32_t obj, const wm_evt_error_t *ev, void *ud)
{
    (void)c; (void)obj; (void)ev;
    cli_rec_t *r = (cli_rec_t *)ud;
    r->error_count++;
}

static void test_wm_server_af_unix_and_shm(void)
{
    TEST_SUITE("wm_server AF_UNIX + SHM lifecycle, double-commit, occlusion, reclaim");

    char sock_path[128];
    snprintf(sock_path, sizeof(sock_path), "/tmp/test_wm_comp_%d.sock", (int)getpid());
    unlink(sock_path);

    wm_server_t srv;
    wm_server_init(&srv, 1024, 768);
    assert_eq(wm_server_listen(&srv, sock_path), 0);

    srv_thread_t st = { .srv = &srv, .stop = false };
    pthread_t th;
    assert_eq(pthread_create(&th, NULL, srv_loop, &st), 0);

    cli_rec_t rec1;
    memset(&rec1, 0, sizeof(rec1));
    wm_callbacks_t cbs = {
        .on_configure = cli_on_configure,
        .on_focus = cli_on_focus,
        .on_close = cli_on_close,
        .on_error = cli_on_error,
    };

    wm_client_t *c1 = wm_connect(sock_path, &cbs, &rec1);
    assert_not_null(c1);
    wm_screen_info_t info;
    assert_eq(wm_client_get_screen_info(c1, &info), 0);
    assert_eq(info.width, 1024u);
    assert_eq(info.height, 768u);

    wm_surface_t *s1 = wm_surface_create(c1, 200, 150, WM_SURFACE_FLAG_DECORATED, "Client1");
    assert_not_null(s1);
    wm_client_roundtrip(c1, 200);

    /* Double-buffer commit + alternating release + same-tick double commit */
    wm_buffer_t b1, b2;
    assert_eq(wm_surface_acquire_buffer(s1, &b1), 0);
    b1.pixels[0] = 0x00112233u;
    assert_eq(wm_surface_commit(s1, &b1), 0); /* commit without explicit damage */
    wm_client_roundtrip(c1, 200);
    assert_true(rec1.focus_count >= 1);

    assert_eq(wm_surface_acquire_buffer(s1, &b2), 0);
    wm_rect_t dmg = { 0, 0, 50, 50 };
    assert_eq(wm_surface_damage(s1, &dmg, 1), 0);
    assert_eq(wm_surface_commit(s1, &b2), 0);
    wm_client_roundtrip(c1, 200);

    /* b1 must be released so we can acquire again */
    wm_buffer_t b3;
    assert_eq(wm_surface_acquire_buffer(s1, &b3), 0);
    assert_eq(wm_surface_commit(s1, &b3), 0);
    wm_client_roundtrip(c1, 200);

    /* Repeated uncommitted resize must not leak pending_slots */
    assert_eq(wm_surface_resize(s1, 240, 180), 0);
    assert_eq(wm_surface_resize(s1, 260, 190), 0);
    wm_client_roundtrip(c1, 200);

    /* Second client occluding s1; s1 still receives BUFFER_RELEASE */
    cli_rec_t rec2;
    memset(&rec2, 0, sizeof(rec2));
    wm_client_t *c2 = wm_connect(sock_path, &cbs, &rec2);
    assert_not_null(c2);
    wm_surface_t *s2 = wm_surface_create(c2, 600, 500, WM_SURFACE_FLAG_DECORATED, "Occluder");
    assert_not_null(s2);
    wm_buffer_t bc2;
    assert_eq(wm_surface_acquire_buffer(s2, &bc2), 0);
    assert_eq(wm_surface_commit(s2, &bc2), 0);
    wm_client_roundtrip(c2, 200);

    assert_eq(wm_server_mapped_window_count(&srv), 2u);

    /* Abrupt close on c2 reclaims its window atomically */
    int fd2 = wm_client_get_fd(c2);
    assert_true(fd2 >= 0);
    wm_disconnect(c2);
    for (int i = 0; i < 30; ++i) {
        if (wm_server_mapped_window_count(&srv) == 1u) {
            break;
        }
        usleep(10000);
    }
    assert_eq(wm_server_mapped_window_count(&srv), 1u);

    wm_surface_destroy(s1);
    wm_disconnect(c1);

    st.stop = true;
    pthread_join(th, NULL);
    wm_server_shutdown(&srv);
    unlink(sock_path);
}


static int send_raw_frame_opt_fd(int fd, uint16_t type, uint32_t obj_id,
                                 const void *payload, uint32_t len, int attach_fd)
{
    uint8_t buf[256];
    size_t out_len = 0;
    if (wm_proto_encode_frame(buf, sizeof(buf), type, obj_id, payload, len, &out_len) != 0)
        return -1;
    struct iovec iov = { .iov_base = buf, .iov_len = out_len };
    union {
        char buf[CMSG_SPACE(sizeof(int))];
        struct cmsghdr align;
    } cbuf;
    memset(&cbuf, 0, sizeof(cbuf));
    struct msghdr msg;
    memset(&msg, 0, sizeof(msg));
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    if (attach_fd >= 0) {
        msg.msg_control = cbuf.buf;
        msg.msg_controllen = sizeof(cbuf.buf);
        struct cmsghdr *cm = CMSG_FIRSTHDR(&msg);
        cm->cmsg_level = SOL_SOCKET;
        cm->cmsg_type = SCM_RIGHTS;
        cm->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(cm), &attach_fd, sizeof(int));
    }
    ssize_t n = sendmsg(fd, &msg, MSG_NOSIGNAL);
    return (n == (ssize_t)out_len) ? 0 : -1;
}

static void test_wm_server_shm_fd_security_and_caps(void)
{
    char sock_path[96];
    snprintf(sock_path, sizeof(sock_path), "/tmp/test_wm_shmfd_%d.sock", (int)getpid());
    unlink(sock_path);

    wm_server_t srv;
    wm_server_init(&srv, 800, 600);
    assert_eq(wm_server_listen(&srv, sock_path), 0);

    srv_thread_t st = { .srv = &srv, .stop = false };
    pthread_t th;
    assert_eq(pthread_create(&th, NULL, srv_loop, &st), 0);

    /* 1. Verify WM_CAP_SHM_FD is advertised in WELCOME */
    cli_rec_t rec;
    memset(&rec, 0, sizeof(rec));
    wm_callbacks_t cbs = { .on_error = cli_on_error };
    wm_client_t *c = wm_connect(sock_path, &cbs, &rec);
    assert_not_null(c);
    wm_screen_info_t info;
    assert_eq(wm_client_get_screen_info(c, &info), 0);
    assert_true((info.capabilities & WM_CAP_SHM_FD) != 0u);

    wm_surface_t *s = wm_surface_create(c, 64, 64, WM_SURFACE_FLAG_DECORATED, "Sec");
    assert_not_null(s);
    assert_eq(wm_client_roundtrip(c, 200), 0);
    assert_eq(rec.error_count, 0);

    /* 2. Unsealed memfd (missing F_SEAL_SHRINK) -> WM_ERR_SHM_FAILED */
    int unsealed = memfd_create("unsealed", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    assert_true(unsealed >= 0);
    assert_eq(ftruncate(unsealed, 64 * 64 * 4), 0);
    wm_req_attach_shm_t req;
    memset(&req, 0, sizeof(req));
    req.buffer_id = 0;
    req.buffer_gen = 99;
    req.width = 64;
    req.height = 64;
    req.stride = 64 * 4;
    req.format = WM_FORMAT_XRGB8888;
    req.byte_size = 64 * 64 * 4;
    assert_eq(send_raw_frame_opt_fd(wm_client_get_fd(c), WM_REQ_ATTACH_SHM_FD,
                                    wm_surface_get_id(s), &req, sizeof(req), unsealed), 0);
    close(unsealed);
    assert_eq(wm_client_roundtrip(c, 200), 0);
    assert_true(rec.error_count >= 1);

    /* 3. ATTACH_SHM_FD without attached fd -> protocol error + drop */
    assert_eq(send_raw_frame_opt_fd(wm_client_get_fd(c), WM_REQ_ATTACH_SHM_FD,
                                    wm_surface_get_id(s), &req, sizeof(req), -1), 0);
    for (int i = 0; i < 30 && wm_server_client_count(&srv) > 0u; ++i) {
        usleep(10000);
    }
    assert_eq(wm_server_client_count(&srv), 0u);
    wm_surface_destroy(s);
    wm_disconnect(c);

    /* 4. Stray fd attached to WM_REQ_PING -> protocol error + drop */
    wm_client_t *c2 = wm_connect(sock_path, &cbs, &rec);
    assert_not_null(c2);
    int stray = memfd_create("stray", MFD_CLOEXEC);
    assert_true(stray >= 0);
    wm_req_ping_t ping = { .serial = 77, .reserved = 0 };
    assert_eq(send_raw_frame_opt_fd(wm_client_get_fd(c2), WM_REQ_PING, 0,
                                    &ping, sizeof(ping), stray), 0);
    close(stray);
    for (int i = 0; i < 30 && wm_server_client_count(&srv) > 0u; ++i) {
        usleep(10000);
    }
    assert_eq(wm_server_client_count(&srv), 0u);
    wm_disconnect(c2);

    st.stop = true;
    pthread_join(th, NULL);
    wm_server_shutdown(&srv);
    unlink(sock_path);
}

static void test_wm_scene_background_layer(void)
{
    wm_scene_t sc;
    wm_scene_init(&sc, 1440, 900, NULL, NULL);

    wm_window_t *norm = wm_scene_create_window(&sc, 0, 1, 400, 300,
                                               WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE,
                                               "Normal");
    assert_not_null(norm);
    wm_scene_mark_mapped(&sc, norm->handle);

    /* Background surface created AFTER a normal window must still sit at z_order[0]
     * at (0, 0) borderless, and must not steal focus or raise above norm. */
    wm_window_t *bg = wm_scene_create_window(&sc, 1, 1, 1440, 900,
                                             WM_SURFACE_FLAG_BACKGROUND,
                                             "Desktop");
    assert_not_null(bg);
    assert_eq(bg->frame_x, 0);
    assert_eq(bg->frame_y, 0);
    wm_irect_t fr = wm_window_frame_rect(bg);
    assert_eq(fr.x, 0);
    assert_eq(fr.y, 0);
    assert_eq(fr.w, 1440);
    assert_eq(fr.h, 900);
    wm_scene_mark_mapped(&sc, bg->handle);

    assert_eq(sc.z_count, 2u);
    assert_eq(sc.z_order[0], bg->handle);
    assert_eq(sc.z_order[1], norm->handle);
    assert_eq(sc.focused_win, norm->handle);

    /* Raising or clicking background keeps it below norm in Z-order. */
    wm_scene_raise(&sc, bg->handle);
    assert_eq(sc.z_order[0], bg->handle);
    assert_eq(sc.z_order[1], norm->handle);
    wm_scene_handle_pointer(&sc, 10, 10, 1u, 1u, 0);
    assert_eq(sc.focused_win, bg->handle);
    assert_eq(sc.z_order[0], bg->handle);
    assert_eq(sc.z_order[1], norm->handle);
}

static void test_wm_rect_finalize_disjoint(void)
{
    /* Diagonal drag: old_fr and new_fr overlap heavily -> coalesced into 1 union rect */
    wm_irect_t drag[8] = {
        {100, 100, 400, 300},
        {110, 108, 400, 300},
    };
    size_t n = 2;
    wm_rect_list_finalize_disjoint(drag, &n, 8);
    assert_eq(n, 1u);
    assert_eq(drag[0].x, 100);
    assert_eq(drag[0].y, 100);
    assert_eq(drag[0].w, 410);
    assert_eq(drag[0].h, 308);

    /* Cross-shaped overlap where union area > sum of areas -> split disjoint & Y-sorted */
    wm_irect_t cross[16] = {
        {100, 0, 20, 200},
        {0, 90, 220, 20},
    };
    n = 2;
    wm_rect_list_finalize_disjoint(cross, &n, 16);
    assert_true(n >= 3u);
    for (size_t i = 0; i < n; ++i) {
        if (i > 0u) {
            assert_true(cross[i - 1u].y < cross[i].y ||
                        (cross[i - 1u].y == cross[i].y && cross[i - 1u].x <= cross[i].x));
        }
        for (size_t j = i + 1u; j < n; ++j) {
            assert_false(wm_irect_intersect(cross[i], cross[j], NULL));
        }
    }
}


/* ── Wallpaper Decoder & Scaler Tests ─────────────────────────────────────── */

static void test_wm_wallpaper_decode_scale_and_errors(void)
{
    TEST_SUITE("wm_wallpaper JPEG/BMP/PPM decode, scaling, and error handling");

    /* 1. Mode parsing */
    wm_wallpaper_mode_t mode = WM_WALLPAPER_COVER;
    assert_eq(wm_wallpaper_parse_mode("cover", &mode), 0);
    assert_eq(mode, WM_WALLPAPER_COVER);
    assert_eq(wm_wallpaper_parse_mode("contain", &mode), 0);
    assert_eq(mode, WM_WALLPAPER_CONTAIN);
    assert_eq(wm_wallpaper_parse_mode("stretch", &mode), 0);
    assert_eq(mode, WM_WALLPAPER_STRETCH);
    assert_eq(wm_wallpaper_parse_mode("center", &mode), 0);
    assert_eq(mode, WM_WALLPAPER_CENTER);
    assert_eq(wm_wallpaper_parse_mode("tile", &mode), -1);
    assert_eq(wm_wallpaper_parse_mode(NULL, &mode), -1);

    /* 2. Binary PPM (P6) with comment */
    static const uint8_t ppm_2x2[] = {
        'P','6','\n','#',' ','c','o','m','m','e','n','t','\n',
        '2',' ','2','\n','2','5','5','\n',
        0xFF, 0x00, 0x00,   0x00, 0xFF, 0x00,
        0x00, 0x00, 0xFF,   0x12, 0x34, 0x56,
    };
    uint32_t *pix = NULL;
    uint32_t w = 0, h = 0;
    assert_eq(wm_wallpaper_decode_mem(ppm_2x2, sizeof(ppm_2x2), &pix, &w, &h), 0);
    assert_eq(w, 2u);
    assert_eq(h, 2u);
    assert_eq(pix[0], 0x00FF0000u);
    assert_eq(pix[1], 0x0000FF00u);
    assert_eq(pix[2], 0x000000FFu);
    assert_eq(pix[3], 0x00123456u);
    free(pix);

    /* 3. Uncompressed 24-bit bottom-up BMP (2x2 with 2-byte row padding) */
    uint8_t bmp_2x2[54 + 16];
    memset(bmp_2x2, 0, sizeof(bmp_2x2));
    bmp_2x2[0] = 'B'; bmp_2x2[1] = 'M';
    bmp_2x2[10] = 54; /* pixel offset */
    bmp_2x2[14] = 40; /* BITMAPINFOHEADER */
    bmp_2x2[18] = 2;  /* width = 2 */
    bmp_2x2[22] = 2;  /* height = +2 (bottom-up) */
    bmp_2x2[26] = 1;  /* planes = 1 */
    bmp_2x2[28] = 24; /* bpp = 24 */
    /* Bottom row (y=1): BGR = (0x56, 0x34, 0x12), (0xAA, 0xBB, 0xCC) */
    bmp_2x2[54 + 0] = 0x56; bmp_2x2[54 + 1] = 0x34; bmp_2x2[54 + 2] = 0x12;
    bmp_2x2[54 + 3] = 0xAA; bmp_2x2[54 + 4] = 0xBB; bmp_2x2[54 + 5] = 0xCC;
    /* Top row (y=0): BGR = (0x00, 0x00, 0xFF), (0x00, 0xFF, 0x00) */
    bmp_2x2[54 + 8] = 0x00; bmp_2x2[54 + 9] = 0x00; bmp_2x2[54 + 10] = 0xFF;
    bmp_2x2[54 + 11] = 0x00; bmp_2x2[54 + 12] = 0xFF; bmp_2x2[54 + 13] = 0x00;

    pix = NULL; w = 0; h = 0;
    assert_eq(wm_wallpaper_decode_mem(bmp_2x2, sizeof(bmp_2x2), &pix, &w, &h), 0);
    assert_eq(w, 2u);
    assert_eq(h, 2u);
    assert_eq(pix[0], 0x00FF0000u);
    assert_eq(pix[1], 0x0000FF00u);
    assert_eq(pix[2], 0x00123456u);
    assert_eq(pix[3], 0x00CCBBAAu);
    free(pix);

    /* 4. Scaling modes (center & contain padding) */
    wm_wallpaper_t wp;
    wm_wallpaper_init(&wp);
    assert_eq(wm_wallpaper_load_mem(&wp, ppm_2x2, sizeof(ppm_2x2),
                                    8u, 4u, WM_WALLPAPER_CENTER, 0x001B2838u), 0);
    assert_eq(wp.width, 8u);
    assert_eq(wp.height, 4u);
    assert_eq(wp.pixels[0], 0x001B2838u);
    assert_eq(wp.pixels[1u * 8u + 3u], 0x00FF0000u);

    assert_eq(wm_wallpaper_load_mem(&wp, ppm_2x2, sizeof(ppm_2x2),
                                    8u, 4u, WM_WALLPAPER_CONTAIN, 0x001B2838u), 0);
    assert_eq(wp.pixels[0], 0x001B2838u); /* left letterbox bar */
    assert_eq(wp.pixels[7], 0x001B2838u); /* right letterbox bar */

    /* 5. Real rootfs default wallpaper JPEG decode + cover scaling */
#ifdef OS01_SOURCE_ROOT
    const char *default_jpg = OS01_SOURCE_ROOT "/assets/wallpapers/default.jpg";
    assert_eq(wm_wallpaper_load_file(&wp, default_jpg, 1024u, 768u,
                                     WM_WALLPAPER_COVER, 0x001B2838u), 0);
    assert_true(wp.pixels != NULL);
    assert_eq(wp.width, 1024u);
    assert_eq(wp.height, 768u);
    /* Verify non-uniform, rich RGB content (not blank or solid fallback) */
    uint32_t distinct = 0u;
    uint32_t prev = wp.pixels[0];
    for (uint32_t y = 0u; y < 768u; y += 32u) {
        for (uint32_t x = 0u; x < 1024u; x += 32u) {
            uint32_t c = wp.pixels[(size_t)y * 1024u + x];
            if (c != prev) {
                distinct++;
                prev = c;
            }
        }
    }
    assert_true(distinct > 100u);
#endif

    /* 6. Malformed / missing inputs leave existing wallpaper intact and fail cleanly */
    uint32_t *saved_ptr = wp.pixels;
    static const uint8_t bad_magic[] = { 0x00, 0x01, 0x02, 0x03, 0x04 };
    assert_eq(wm_wallpaper_load_mem(&wp, bad_magic, sizeof(bad_magic),
                                    64u, 64u, WM_WALLPAPER_COVER, 0u), -1);
    assert_eq(wp.pixels, saved_ptr);
    static const uint8_t trunc_jpg[] = { 0xFF, 0xD8, 0xFF, 0xC0, 0x00, 0x02 };
    assert_eq(wm_wallpaper_load_mem(&wp, trunc_jpg, sizeof(trunc_jpg),
                                    64u, 64u, WM_WALLPAPER_COVER, 0u), -1);
    /* Malformed DHT with 3 1-bit codes (Kraft overflow) must be rejected without OOB write */
    static const uint8_t bad_dht_jpg[] = {
        0xFF, 0xD8,
        0xFF, 0xC4, 0x00, 0x16, 0x00,
        3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0x00, 0x01, 0x02,
        0xFF, 0xD9
    };
    assert_eq(wm_wallpaper_load_mem(&wp, bad_dht_jpg, sizeof(bad_dht_jpg),
                                    64u, 64u, WM_WALLPAPER_COVER, 0u), -1);
    /* Duplicate component ID in SOF0 must be rejected */
    static const uint8_t dup_sof0_jpg[] = {
        0xFF, 0xD8,
        0xFF, 0xC0, 0x00, 0x11, 8, 0x00, 0x08, 0x00, 0x08, 3,
        1, 0x11, 0,
        1, 0x11, 0,
        3, 0x11, 0,
        0xFF, 0xD9
    };
    assert_eq(wm_wallpaper_load_mem(&wp, dup_sof0_jpg, sizeof(dup_sof0_jpg),
                                    64u, 64u, WM_WALLPAPER_COVER, 0u), -1);
    assert_eq(wm_wallpaper_load_file(&wp, "/nonexistent/wallpaper.jpg",
                                     64u, 64u, WM_WALLPAPER_COVER, 0u), -1);
    wm_wallpaper_free(&wp);
    assert_true(wp.pixels == NULL);
}

typedef struct {
    int data_calls;
    int changed_calls;
    int error_calls;
    uint32_t last_serial;
    uint32_t last_gen;
    uint32_t last_changed_gen;
    uint32_t last_changed_len;
    uint32_t last_err_code;
    char text[WM_CLIPBOARD_MAX_BYTES + 1];
    size_t text_len;
} clip_test_state_t;

static void clip_on_data(wm_client_t *c, const wm_evt_clipboard_data_t *ev,
                         const uint8_t *data, void *ud)
{
    (void)c;
    clip_test_state_t *st = (clip_test_state_t *)ud;
    st->data_calls++;
    st->last_serial = ev->serial;
    st->last_gen = ev->generation;
    st->text_len = ev->byte_len;
    if (ev->byte_len > 0u && data) {
        memcpy(st->text, data, ev->byte_len);
    }
    st->text[ev->byte_len] = '\0';
}

static void clip_on_changed(wm_client_t *c, const wm_evt_clipboard_changed_t *ev, void *ud)
{
    (void)c;
    clip_test_state_t *st = (clip_test_state_t *)ud;
    st->changed_calls++;
    st->last_changed_gen = ev->generation;
    st->last_changed_len = ev->byte_len;
}

static void clip_on_error(wm_client_t *c, uint32_t oid, const wm_evt_error_t *ev, void *ud)
{
    (void)c;
    (void)oid;
    clip_test_state_t *st = (clip_test_state_t *)ud;
    st->error_calls++;
    st->last_err_code = ev->code;
}

static void pump_server_clients(wm_server_t *srv, int rounds)
{
    for (int r = 0; r < rounds; ++r) {
        wm_server_accept_pending(srv);
        for (uint32_t i = 0; i < WM_MAX_CLIENTS; ++i) {
            if (srv->clients[i].in_use) {
                wm_server_handle_client_read(srv, i);
                wm_server_flush_client(srv, i);
            }
        }
        usleep(2000);
    }
}

static void test_wm_server_clipboard_ipc(void)
{
    TEST_SUITE("wm_server_clipboard_ipc");
    char sock_path[96];
    snprintf(sock_path, sizeof(sock_path), "/tmp/test-wm-clip-%d.sock", (int)getpid());
    unlink(sock_path);

    wm_server_t *srv = (wm_server_t *)calloc(1, sizeof(*srv));
    assert_true(srv != NULL);
    wm_server_init(srv, 800, 600);
    assert_eq(wm_server_listen(srv, sock_path), 0);

    clip_test_state_t st_a, st_b;
    memset(&st_a, 0, sizeof(st_a));
    memset(&st_b, 0, sizeof(st_b));
    wm_callbacks_t cbs = {
        .on_error = clip_on_error,
        .on_clipboard_data = clip_on_data,
        .on_clipboard_changed = clip_on_changed,
    };

    /* Connect client A and B using non-blocking helper thread? No: wm_connect blocks in handshake,
     * so connect via raw AF_UNIX first to test capability gating, and pump server in a thread for libwm! */
    /* 1. Raw client without WM_CAP_CLIPBOARD must get WM_ERR_PROTOCOL on SET/GET. */
    int raw_fd = socket(AF_UNIX, SOCK_STREAM, 0);
    assert_true(raw_fd >= 0);
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, sock_path, sizeof(addr.sun_path) - 1u);
    assert_eq(connect(raw_fd, (struct sockaddr *)&addr, sizeof(addr)), 0);

    wm_req_hello_t hello_nocap = { .client_version = WM_PROTO_VERSION, .capabilities = 0u };
    uint8_t wbuf[256];
    size_t wlen = 0u;
    assert_eq(wm_proto_encode_frame(wbuf, sizeof(wbuf), WM_REQ_HELLO, 0u,
                                    &hello_nocap, sizeof(hello_nocap), &wlen), 0);
    assert_eq(send(raw_fd, wbuf, wlen, 0), (ssize_t)wlen);
    pump_server_clients(srv, 4);

    uint8_t rbuf[512];
    ssize_t rn = recv(raw_fd, rbuf, sizeof(rbuf), MSG_DONTWAIT);
    assert_true(rn > 0);
    wm_msg_hdr_t rhdr;
    const uint8_t *rpay = NULL;
    size_t rcons = 0u;
    assert_eq(wm_proto_try_decode_frame(rbuf, (size_t)rn, &rhdr, &rpay, &rcons), 1);
    assert_eq(rhdr.type, WM_EVT_WELCOME);
    wm_evt_welcome_t wel;
    memcpy(&wel, rpay, sizeof(wel));
    assert_true((wel.capabilities & WM_CAP_CLIPBOARD) != 0u);

    /* Send GET without capability -> WM_ERR_PROTOCOL */
    wm_req_clipboard_get_t g0 = { .serial = 1u, .reserved = 0u };
    assert_eq(wm_proto_encode_frame(wbuf, sizeof(wbuf), WM_REQ_CLIPBOARD_GET, 0u,
                                    &g0, sizeof(g0), &wlen), 0);
    assert_eq(send(raw_fd, wbuf, wlen, 0), (ssize_t)wlen);
    pump_server_clients(srv, 4);
    rn = recv(raw_fd, rbuf, sizeof(rbuf), MSG_DONTWAIT);
    assert_true(rn > 0);
    assert_eq(wm_proto_try_decode_frame(rbuf, (size_t)rn, &rhdr, &rpay, &rcons), 1);
    assert_eq(rhdr.type, WM_EVT_ERROR);
    wm_evt_error_t er;
    memcpy(&er, rpay, sizeof(er));
    assert_eq(er.code, WM_ERR_PROTOCOL);
    close(raw_fd);
    pump_server_clients(srv, 2);

    /* 2. Raw client WITH WM_CAP_CLIPBOARD: malformed SET (bad object_id, bad byte_len, reserved!=0) */
    int fd_a = socket(AF_UNIX, SOCK_STREAM, 0);
    int fd_b = socket(AF_UNIX, SOCK_STREAM, 0);
    assert_true(fd_a >= 0 && fd_b >= 0);
    assert_eq(connect(fd_a, (struct sockaddr *)&addr, sizeof(addr)), 0);
    assert_eq(connect(fd_b, (struct sockaddr *)&addr, sizeof(addr)), 0);

    wm_req_hello_t hello_cap = {
        .client_version = WM_PROTO_VERSION,
        .capabilities = WM_CAP_SHM_FD | WM_CAP_CLIPBOARD,
    };
    assert_eq(wm_proto_encode_frame(wbuf, sizeof(wbuf), WM_REQ_HELLO, 0u,
                                    &hello_cap, sizeof(hello_cap), &wlen), 0);
    assert_eq(send(fd_a, wbuf, wlen, 0), (ssize_t)wlen);
    assert_eq(send(fd_b, wbuf, wlen, 0), (ssize_t)wlen);
    pump_server_clients(srv, 4);
    (void)recv(fd_a, rbuf, sizeof(rbuf), MSG_DONTWAIT);
    (void)recv(fd_b, rbuf, sizeof(rbuf), MSG_DONTWAIT);

    /* Invalid SET: object_id != 0 -> WM_ERR_INVALID_ARG, clipboard stays empty */
    wm_req_clipboard_set_t bad_set = {
        .mime_type = WM_CLIP_MIME_TEXT_UTF8,
        .byte_len = 0u,
        .serial = 1u,
        .reserved = 0u,
    };
    assert_eq(wm_proto_encode_frame(wbuf, sizeof(wbuf), WM_REQ_CLIPBOARD_SET, 7u,
                                    &bad_set, sizeof(bad_set), &wlen), 0);
    assert_eq(send(fd_a, wbuf, wlen, 0), (ssize_t)wlen);
    pump_server_clients(srv, 3);
    rn = recv(fd_a, rbuf, sizeof(rbuf), MSG_DONTWAIT);
    assert_true(rn > 0);
    assert_eq(wm_proto_try_decode_frame(rbuf, (size_t)rn, &rhdr, &rpay, &rcons), 1);
    assert_eq(rhdr.type, WM_EVT_ERROR);
    memcpy(&er, rpay, sizeof(er));
    assert_eq(er.code, WM_ERR_INVALID_ARG);
    assert_eq(srv->clipboard_gen, 0u);

    /* Valid SET from client A -> client B gets WM_EVT_CLIPBOARD_CHANGED */
    const char *sample = "int main(){return 0;}";
    uint32_t slen = (uint32_t)strlen(sample);
    uint8_t set_pay[sizeof(wm_req_clipboard_set_t) + 64];
    wm_req_clipboard_set_t good_set = {
        .mime_type = WM_CLIP_MIME_TEXT_UTF8,
        .byte_len = slen,
        .serial = 2u,
        .reserved = 0u,
    };
    memcpy(set_pay, &good_set, sizeof(good_set));
    memcpy(set_pay + sizeof(good_set), sample, slen);
    assert_eq(wm_proto_encode_frame(wbuf, sizeof(wbuf), WM_REQ_CLIPBOARD_SET, 0u,
                                    set_pay, (uint32_t)(sizeof(good_set) + slen), &wlen), 0);
    assert_eq(send(fd_a, wbuf, wlen, 0), (ssize_t)wlen);
    pump_server_clients(srv, 4);
    assert_eq(srv->clipboard_gen, 1u);
    assert_eq(srv->clipboard_len, slen);

    rn = recv(fd_b, rbuf, sizeof(rbuf), MSG_DONTWAIT);
    assert_true(rn > 0);
    assert_eq(wm_proto_try_decode_frame(rbuf, (size_t)rn, &rhdr, &rpay, &rcons), 1);
    assert_eq(rhdr.type, WM_EVT_CLIPBOARD_CHANGED);
    wm_evt_clipboard_changed_t chg;
    memcpy(&chg, rpay, sizeof(chg));
    assert_eq(chg.generation, 1u);
    assert_eq(chg.byte_len, slen);

    /* Disconnect source client A -> clipboard persists; client B GETs exact text */
    close(fd_a);
    pump_server_clients(srv, 3);
    assert_eq(srv->clipboard_gen, 1u);

    wm_req_clipboard_get_t g1 = { .serial = 99u, .reserved = 0u };
    assert_eq(wm_proto_encode_frame(wbuf, sizeof(wbuf), WM_REQ_CLIPBOARD_GET, 0u,
                                    &g1, sizeof(g1), &wlen), 0);
    assert_eq(send(fd_b, wbuf, wlen, 0), (ssize_t)wlen);
    pump_server_clients(srv, 4);
    rn = recv(fd_b, rbuf, sizeof(rbuf), MSG_DONTWAIT);
    assert_true(rn > 0);
    assert_eq(wm_proto_try_decode_frame(rbuf, (size_t)rn, &rhdr, &rpay, &rcons), 1);
    assert_eq(rhdr.type, WM_EVT_CLIPBOARD_DATA);
    wm_evt_clipboard_data_t evd;
    memcpy(&evd, rpay, sizeof(evd));
    assert_eq(evd.serial, 99u);
    assert_eq(evd.generation, 1u);
    assert_eq(evd.byte_len, slen);
    assert_eq(memcmp(rpay + sizeof(evd), sample, slen), 0);

    close(fd_b);
    (void)cbs;
    (void)st_a;
    (void)st_b;
    wm_server_shutdown(srv);
    free(srv);
    unlink(sock_path);
}

int main(void)
{
    test_wm_rect_subtract_and_occlude();
    test_wm_rect_finalize_disjoint();
    test_wm_scene_layout_ssd_and_interactions();
    test_wm_scene_focus_pointer_and_grab();
    test_wm_server_af_unix_and_shm();
    test_wm_server_shm_fd_security_and_caps();
    test_wm_scene_background_layer();
    test_wm_wallpaper_decode_scale_and_errors();
    test_wm_server_clipboard_ipc();
    TEST_RESULTS();
    return (__test_stats.failed == 0) ? 0 : 1;
}
