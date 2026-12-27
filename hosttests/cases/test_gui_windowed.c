/* @os01-test
 * id: test_gui_windowed
 * layer: host
 * subsystem: gui
 * timing: strict
 * tier: pr
 * scenarios: [gui.gui.windowed]
 */
#include "test_framework.h"

#include <gui/gui_event.h>
#include <gui/gui_focus.h>
#include <gui/gui_input.h>
#include <gui/gui_layout.h>
#include <gui/gui_platform.h>
#include <gui/gui_widget.h>
#include <gfx.h>
#include <wm/wm.h>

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
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "mock_wm_multi.h"

extern int __real_clock_gettime(clockid_t clk_id, struct timespec *tp);
static _Thread_local int g_inject_clock_fail_once = 0;

int __wrap_clock_gettime(clockid_t clk_id, struct timespec *tp)
{
    if (g_inject_clock_fail_once) {
        g_inject_clock_fail_once = 0;
        errno = EIO;
        return -1;
    }
    return __real_clock_gettime(clk_id, tp);
}

/* ── libgfx Stubs (Must NEVER be called in GUI_MODE_WINDOWED) ────────── */

/* Fault-injection counters referenced by libgui under -DOS01_HOST_TEST. */
int g_gui_test_fail_widget_registry = 0;
int g_gui_test_fail_widget_create_countdown = 0;
int g_gui_test_fail_widget_observer = 0;
int g_gui_test_fail_focus_register_countdown = 0;

static int g_gfx_stub_calls = 0;

gfx_handle_t *gfx_open(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    (void)x; (void)y; (void)w; (void)h;
    g_gfx_stub_calls++;
    errno = ENODEV;
    return NULL;
}

void gfx_close(gfx_handle_t *h) {
    (void)h;
    g_gfx_stub_calls++;
}

gfx_info_t gfx_get_info(const gfx_handle_t *h) {
    (void)h;
    g_gfx_stub_calls++;
    gfx_info_t info;
    memset(&info, 0, sizeof(info));
    return info;
}

int gfx_acquire(gfx_handle_t *h) {
    (void)h;
    g_gfx_stub_calls++;
    errno = ENODEV;
    return -1;
}

int gfx_release(gfx_handle_t *h) {
    (void)h;
    g_gfx_stub_calls++;
    return -1;
}

int gfx_present(gfx_handle_t *h) {
    (void)h;
    g_gfx_stub_calls++;
    return -1;
}

int gfx_present_rects(gfx_handle_t *h, const gfx_rect_t *rects,
                      uint32_t count, uint32_t *completed_out) {
    (void)h; (void)rects; (void)count; (void)completed_out;
    g_gfx_stub_calls++;
    return -1;
}

int gfx_get_display_state(gfx_handle_t *h, gfx_display_state_t *out) {
    (void)h; (void)out;
    g_gfx_stub_calls++;
    return -1;
}

int gfx_bind_input(gfx_handle_t *h, int keyboard_fd, int mouse_fd,
                   gfx_input_state_t *out_state) {
    (void)h; (void)keyboard_fd; (void)mouse_fd; (void)out_state;
    g_gfx_stub_calls++;
    return -1;
}

int gfx_unbind_input(gfx_handle_t *h) {
    (void)h;
    g_gfx_stub_calls++;
    return -1;
}

void gfx_sprite_blit(gfx_handle_t *h, int32_t dx, int32_t dy,
                     const uint32_t *src, uint32_t src_stride,
                     uint32_t src_w, uint32_t src_h,
                     bool use_color_key, uint32_t color_key) {
    (void)h; (void)dx; (void)dy; (void)src; (void)src_stride;
    (void)src_w; (void)src_h; (void)use_color_key; (void)color_key;
    g_gfx_stub_calls++;
}

/* ── Host Mock WM Server ─────────────────────────────────────────────── */

typedef struct mock_slot {
    uint32_t *pixels;
    size_t byte_size;
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint32_t gen;
    bool attached;
} mock_slot_t;

typedef struct mock_wm_server {
    char sock_path[108];
    int listen_fd;
    int client_fd;
    pthread_t thread;
    pthread_mutex_t mu;
    volatile bool stop;
    bool running;

    uint32_t peer_pid;
    uint32_t surface_id;
    char last_title[WM_TITLE_MAX];
    uint32_t attach_count;
    uint32_t damage_count;
    uint32_t last_damage_rect_count;
    uint32_t commit_count;
    uint32_t last_commit_buf_id;
    uint32_t last_commit_buf_gen;
    uint32_t last_ack_serial;
    bool hold_release;
    uint32_t welcome_scale_pct;
    uint32_t last_buffer_scale;
    uint32_t last_hello_caps;
    mock_slot_t slots[2];
} mock_wm_server_t;

static int mock_send_frame(int fd, uint16_t type, uint32_t obj_id,
                           const void *payload, uint32_t len) {
    uint8_t frame[sizeof(wm_msg_hdr_t) + WM_MAX_PAYLOAD_BYTES];
    size_t total = 0;
    if (wm_proto_encode_frame(frame, sizeof(frame), type, obj_id, payload, len, &total) != 0) {
        return -1;
    }
    size_t off = 0;
    while (off < total) {
        ssize_t n = send(fd, frame + off, total - off, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        off += (size_t)n;
    }
    return 0;
}

static void mock_unmap_slot(mock_slot_t *s) {
    if (s->pixels && s->byte_size > 0u) {
        munmap(s->pixels, s->byte_size);
    }
    memset(s, 0, sizeof(*s));
}

static void mock_handle_frame(mock_wm_server_t *srv,
                              const wm_msg_hdr_t *hdr,
                              const uint8_t *payload) {
    pthread_mutex_lock(&srv->mu);
    int cfd = srv->client_fd;

    switch (hdr->type) {
    case WM_REQ_HELLO: {
        wm_req_hello_t hreq;
        memcpy(&hreq, payload, sizeof(hreq));
        srv->last_hello_caps = hreq.capabilities;
        wm_evt_welcome_t w = {
            .server_version = WM_PROTO_VERSION,
            .capabilities = WM_CAP_SCALE,
            .screen_width = 1024u,
            .screen_height = 768u,
            .format = WM_FORMAT_XRGB8888,
            .scale_pct = srv->welcome_scale_pct,
        };
        mock_send_frame(cfd, WM_EVT_WELCOME, 0u, &w, sizeof(w));
        break;
    }
    case WM_REQ_SET_BUFFER_SCALE: {
        wm_req_set_buffer_scale_t req;
        memcpy(&req, payload, sizeof(req));
        srv->last_buffer_scale = req.scale_pct;
        break;
    }
    case WM_REQ_CREATE_SURFACE: {
        wm_req_create_surface_t req;
        memcpy(&req, payload, sizeof(req));
        srv->surface_id = req.surface_id;
        memcpy(srv->last_title, req.title, sizeof(srv->last_title));
        break;
    }
    case WM_REQ_SET_TITLE: {
        wm_req_set_title_t req;
        memcpy(&req, payload, sizeof(req));
        memcpy(srv->last_title, req.title, sizeof(srv->last_title));
        break;
    }
    case WM_REQ_ATTACH_SHM: {
        wm_req_attach_shm_t req;
        memcpy(&req, payload, sizeof(req));
        if (req.buffer_id >= 2u ||
            wm_proto_validate_shm_name(req.shm_name, srv->peer_pid) != 0 ||
            wm_proto_validate_surface_dims(req.width, req.height, req.stride,
                                           req.format, req.byte_size) != 0) {
            wm_evt_error_t err = { .code = WM_ERR_INVALID_ARG, .req_type = hdr->type };
            mock_send_frame(cfd, WM_EVT_ERROR, hdr->object_id, &err, sizeof(err));
            break;
        }
        char posix_name[WM_SHM_NAME_MAX + 2];
        snprintf(posix_name, sizeof(posix_name), "/%s", req.shm_name);
        int fd = shm_open(posix_name, O_RDONLY, 0);
        if (fd < 0) {
            wm_evt_error_t err = { .code = WM_ERR_SHM_FAILED, .req_type = hdr->type };
            mock_send_frame(cfd, WM_EVT_ERROR, hdr->object_id, &err, sizeof(err));
            break;
        }
        shm_unlink(posix_name);

        struct stat st;
        if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) ||
            (uint64_t)st.st_size < (uint64_t)req.byte_size) {
            close(fd);
            wm_evt_error_t err = { .code = WM_ERR_SHM_FAILED, .req_type = hdr->type };
            mock_send_frame(cfd, WM_EVT_ERROR, hdr->object_id, &err, sizeof(err));
            break;
        }
        void *addr = mmap(NULL, req.byte_size, PROT_READ, MAP_SHARED, fd, 0);
        close(fd);
        if (addr == MAP_FAILED) {
            wm_evt_error_t err = { .code = WM_ERR_SHM_FAILED, .req_type = hdr->type };
            mock_send_frame(cfd, WM_EVT_ERROR, hdr->object_id, &err, sizeof(err));
            break;
        }
        mock_unmap_slot(&srv->slots[req.buffer_id]);
        srv->slots[req.buffer_id].pixels = (uint32_t *)addr;
        srv->slots[req.buffer_id].byte_size = req.byte_size;
        srv->slots[req.buffer_id].width = req.width;
        srv->slots[req.buffer_id].height = req.height;
        srv->slots[req.buffer_id].stride = req.stride;
        srv->slots[req.buffer_id].gen = req.buffer_gen;
        srv->slots[req.buffer_id].attached = true;
        srv->attach_count++;
        break;
    }
    case WM_REQ_DAMAGE: {
        wm_req_damage_t req;
        memcpy(&req, payload, sizeof(req));
        srv->damage_count++;
        srv->last_damage_rect_count = req.count;
        break;
    }
    case WM_REQ_COMMIT: {
        wm_req_commit_t req;
        memcpy(&req, payload, sizeof(req));
        srv->commit_count++;
        srv->last_commit_buf_id = req.buffer_id;
        srv->last_commit_buf_gen = req.buffer_gen;
        if (!srv->hold_release) {
            wm_evt_buffer_release_t rel = {
                .buffer_id = req.buffer_id,
                .buffer_gen = req.buffer_gen,
            };
            mock_send_frame(cfd, WM_EVT_BUFFER_RELEASE, hdr->object_id, &rel, sizeof(rel));
        }
        break;
    }
    case WM_REQ_ACK_CONFIGURE: {
        wm_req_ack_configure_t req;
        memcpy(&req, payload, sizeof(req));
        srv->last_ack_serial = req.serial;
        break;
    }
    case WM_REQ_DESTROY_SURFACE: {
        mock_unmap_slot(&srv->slots[0]);
        mock_unmap_slot(&srv->slots[1]);
        srv->surface_id = 0u;
        break;
    }
    default:
        break;
    }

    pthread_mutex_unlock(&srv->mu);
}

static void *mock_server_thread(void *arg) {
    mock_wm_server_t *srv = (mock_wm_server_t *)arg;
    uint8_t rx_buf[sizeof(wm_msg_hdr_t) + WM_MAX_PAYLOAD_BYTES];
    size_t rx_len = 0;

    while (!srv->stop) {
        if (srv->client_fd < 0) {
            struct pollfd pfd = { .fd = srv->listen_fd, .events = POLLIN };
            int r = poll(&pfd, 1, 10);
            if (r > 0 && (pfd.revents & POLLIN)) {
                int cfd = accept(srv->listen_fd, NULL, NULL);
                if (cfd >= 0) {
                    struct ucred cred;
                    socklen_t clen = sizeof(cred);
                    uint32_t peer_pid = (uint32_t)getpid();
                    if (getsockopt(cfd, SOL_SOCKET, SO_PEERCRED, &cred, &clen) == 0 &&
                        cred.pid > 0) {
                        peer_pid = (uint32_t)cred.pid;
                    }
                    pthread_mutex_lock(&srv->mu);
                    srv->client_fd = cfd;
                    srv->peer_pid = peer_pid;
                    rx_len = 0;
                    pthread_mutex_unlock(&srv->mu);
                }
            }
            continue;
        }

        struct pollfd pfd = { .fd = srv->client_fd, .events = POLLIN };
        int r = poll(&pfd, 1, 10);
        if (r <= 0) continue;

        ssize_t n = recv(srv->client_fd, rx_buf + rx_len, sizeof(rx_buf) - rx_len, 0);
        if (n <= 0) {
            pthread_mutex_lock(&srv->mu);
            if (srv->client_fd >= 0) {
                close(srv->client_fd);
                srv->client_fd = -1;
            }
            mock_unmap_slot(&srv->slots[0]);
            mock_unmap_slot(&srv->slots[1]);
            rx_len = 0;
            pthread_mutex_unlock(&srv->mu);
            continue;
        }
        rx_len += (size_t)n;

        while (rx_len >= sizeof(wm_msg_hdr_t)) {
            wm_msg_hdr_t hdr;
            memcpy(&hdr, rx_buf, sizeof(hdr));
            size_t total = sizeof(wm_msg_hdr_t) + hdr.length;
            if (hdr.magic != WM_PROTO_MAGIC || hdr.length > WM_MAX_PAYLOAD_BYTES) {
                rx_len = 0;
                break;
            }
            if (rx_len < total) break;
            mock_handle_frame(srv, &hdr, rx_buf + sizeof(wm_msg_hdr_t));
            if (rx_len > total) {
                memmove(rx_buf, rx_buf + total, rx_len - total);
            }
            rx_len -= total;
        }
    }

    pthread_mutex_lock(&srv->mu);
    if (srv->client_fd >= 0) {
        close(srv->client_fd);
        srv->client_fd = -1;
    }
    mock_unmap_slot(&srv->slots[0]);
    mock_unmap_slot(&srv->slots[1]);
    pthread_mutex_unlock(&srv->mu);
    return NULL;
}

static int mock_server_start(mock_wm_server_t *srv, const char *tag) {
    memset(srv, 0, sizeof(*srv));
    srv->listen_fd = -1;
    srv->client_fd = -1;
    pthread_mutex_init(&srv->mu, NULL);

    snprintf(srv->sock_path, sizeof(srv->sock_path),
             "/tmp/os01_test_gui_wm_%d_%s.sock", (int)getpid(), tag);
    unlink(srv->sock_path);

    int lfd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (lfd < 0) return -1;

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, srv->sock_path, sizeof(addr.sun_path) - 1);
    if (bind(lfd, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(lfd, 4) != 0) {
        close(lfd);
        unlink(srv->sock_path);
        return -1;
    }
    srv->listen_fd = lfd;
    srv->stop = false;
    srv->running = true;
    if (pthread_create(&srv->thread, NULL, mock_server_thread, srv) != 0) {
        close(lfd);
        unlink(srv->sock_path);
        srv->running = false;
        return -1;
    }
    return 0;
}

static void mock_server_stop(mock_wm_server_t *srv) {
    if (srv->running) {
        srv->stop = true;
        pthread_join(srv->thread, NULL);
        srv->running = false;
    }
    if (srv->listen_fd >= 0) {
        close(srv->listen_fd);
        srv->listen_fd = -1;
    }
    unlink(srv->sock_path);
    pthread_mutex_destroy(&srv->mu);
}

static bool mock_wait_commits(mock_wm_server_t *srv, uint32_t expected) {
    for (int i = 0; i < 200; i++) {
        pthread_mutex_lock(&srv->mu);
        uint32_t c = srv->commit_count;
        pthread_mutex_unlock(&srv->mu);
        if (c >= expected) return true;
        usleep(2000);
    }
    return false;
}

static bool mock_wait_ack(mock_wm_server_t *srv, uint32_t serial) {
    for (int i = 0; i < 200; i++) {
        pthread_mutex_lock(&srv->mu);
        uint32_t s = srv->last_ack_serial;
        pthread_mutex_unlock(&srv->mu);
        if (s == serial) return true;
        usleep(2000);
    }
    return false;
}

static void mock_send_event(mock_wm_server_t *srv, uint16_t type,
                            const void *payload, uint32_t len) {
    pthread_mutex_lock(&srv->mu);
    if (srv->client_fd >= 0) {
        mock_send_frame(srv->client_fd, type, srv->surface_id, payload, len);
    }
    pthread_mutex_unlock(&srv->mu);
}

static void mock_force_disconnect(mock_wm_server_t *srv) {
    pthread_mutex_lock(&srv->mu);
    if (srv->client_fd >= 0) {
        /* shutdown() makes the peer observe EOF immediately even if the
         * server thread currently holds a file reference in poll()/recv().
         * A bare close() can defer the FIN until that syscall returns, so
         * the client's fixed-sleep step may still see EAGAIN.  The server
         * thread closes the fd itself after recv() reports EOF. */
        shutdown(srv->client_fd, SHUT_RDWR);
    }
    pthread_mutex_unlock(&srv->mu);
}

/* ── Callback recorders ──────────────────────────────────────────────── */

typedef struct test_callbacks {
    int btn_activations;
    int pointer_events;
    int32_t last_ptr_x;
    int32_t last_ptr_y;
    uint8_t last_ptr_buttons;
    int key_events;
    uint32_t last_key_cp;
} test_callbacks_t;

static void on_btn_event(const gui_event_t *ev, void *ud) {
    test_callbacks_t *cb = (test_callbacks_t *)ud;
    if (ev && ev->kind == GUI_EVENT_ACTIVATE) {
        cb->btn_activations++;
    }
}

static void on_pointer_event(const gui_pointer_event_t *ev, void *ud) {
    test_callbacks_t *cb = (test_callbacks_t *)ud;
    cb->pointer_events++;
    cb->last_ptr_x = ev->x;
    cb->last_ptr_y = ev->y;
    cb->last_ptr_buttons = ev->buttons;
}

static bool on_key_event(const gui_key_event_t *ev, void *ud) {
    test_callbacks_t *cb = (test_callbacks_t *)ud;
    cb->key_events++;
    if (ev->codepoint != 0u) {
        cb->last_key_cp = ev->codepoint;
    }
    return false; /* Let key reach focused widget */
}

static void pump_until_idle(gui_platform_t *plat, gui_input_t *input) {
    struct pollfd pfds[2];
    int n = gui_input_get_pollfds(input, pfds);
    for (int i = 0; i < 6; i++) {
        if (n > 0) {
            (void)poll(pfds, (nfds_t)n, 5);
        }
        (void)gui_input_dispatch(input, n > 0 ? pfds : NULL, (unsigned)(n > 0 ? n : 0));
        uint32_t delay = 0;
        gui_status_t st = gui_platform_step(plat, &delay);
        if (st != GUI_STATUS_OK && st != GUI_STATUS_EAGAIN) {
            break;
        }
    }
}

/* ── Tests ───────────────────────────────────────────────────────────── */

static void mode_validation_and_mismatch_rejected(void) {
    g_gfx_stub_calls = 0;

    /* Missing dimensions in GUI_MODE_WINDOWED */
    gui_config_t bad_cfg = {
        .mode = GUI_MODE_WINDOWED,
        .width = 0,
        .height = 160,
    };
    errno = 0;
    assert_null(gui_platform_create(&bad_cfg));
    assert_eq(errno, EINVAL);

    /* GUI_INPUT_WINDOWED rejected on GUI_MODE_OFFSCREEN */
    gui_config_t off_cfg = {
        .mode = GUI_MODE_OFFSCREEN,
        .width = 160,
        .height = 120,
    };
    gui_platform_t *off = gui_platform_create(&off_cfg);
    assert_not_null(off);

    gui_input_config_t win_icfg = {
        .mode = GUI_INPUT_WINDOWED,
        .require_mouse = true,
    };
    errno = 0;
    assert_null(gui_input_create(off, &win_icfg));
    assert_eq(errno, EINVAL);
    gui_platform_destroy(off);

    assert_eq(g_gfx_stub_calls, 0);
}

static void windowed_lifecycle_render_backpressure_resize_input_close(void) {
    g_gfx_stub_calls = 0;
    mock_wm_server_t srv;
    assert_eq(mock_server_start(&srv, "main"), 0);

    gui_config_t cfg = {
        .mode = GUI_MODE_WINDOWED,
        .width = 240,
        .height = 160,
        .buffer_lines = 0,
        .window_title = "Windowed Test",
        .wm_socket_path = srv.sock_path,
        .window_flags = WM_SURFACE_FLAG_RESIZABLE | WM_SURFACE_FLAG_DECORATED,
    };
    gui_platform_t *plat = gui_platform_create(&cfg);
    assert_not_null(plat);
    assert_eq(gui_platform_get_mode(plat), GUI_MODE_WINDOWED);
    assert_eq(gui_platform_get_width(plat), 240u);
    assert_eq(gui_platform_get_height(plat), 160u);

    /* Stats report "os01-wm" renderer and XRGB8888 format */
    gui_platform_stats_t stats;
    assert_eq(gui_platform_get_stats(plat, &stats), 0);
    assert_true(strcmp(stats.renderer_name, "os01-wm") == 0);
    assert_eq(stats.format, GUI_PIXEL_FORMAT_XRGB8888);
    assert_eq(stats.width, 240u);
    assert_eq(stats.height, 160u);

    /* GUI_INPUT_DEVICES must be rejected on GUI_MODE_WINDOWED */
    gui_input_config_t bad_icfg = { .mode = GUI_INPUT_DEVICES, .require_mouse = false };
    errno = 0;
    assert_null(gui_input_create(plat, &bad_icfg));
    assert_eq(errno, EINVAL);

    /* GUI_INPUT_WINDOWED succeeds, has_mouse == true, exposes 1 pollfd */
    gui_input_config_t icfg = { .mode = GUI_INPUT_WINDOWED, .require_mouse = true };
    gui_input_t *input = gui_input_create(plat, &icfg);
    assert_not_null(input);
    assert_true(gui_input_has_mouse(input));

    struct pollfd pfds[2];
    int nfds = gui_input_get_pollfds(input, pfds);
    assert_eq(nfds, 1);
    assert_true(pfds[0].fd >= 0);
    assert_eq(pfds[0].events, POLLIN);

    /* Build widget tree: root + button + label + textinput */
    gui_widget_t root = GUI_WIDGET_NONE;
    gui_widget_t btn = GUI_WIDGET_NONE;
    gui_widget_t btn_lbl = GUI_WIDGET_NONE;
    gui_widget_t ti = GUI_WIDGET_NONE;
    assert_eq(gui_widget_create(plat, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root), 0);
    assert_eq(gui_widget_create(plat, root, GUI_WIDGET_BUTTON, &btn), 0);
    assert_eq(gui_widget_create(plat, btn, GUI_WIDGET_LABEL, &btn_lbl), 0);
    assert_eq(gui_widget_create(plat, root, GUI_WIDGET_TEXTINPUT, &ti), 0);

    gui_geometry_t btn_g = { 20, 20, GUI_SIZE_PX(100), GUI_SIZE_PX(40) };
    gui_geometry_t ti_g = { 20, 80, GUI_SIZE_PX(140), GUI_SIZE_PX(32) };
    assert_eq(gui_widget_set_geometry(plat, btn, &btn_g), 0);
    assert_eq(gui_widget_set_text(plat, btn_lbl, "Click"), 0);
    assert_eq(gui_widget_set_geometry(plat, ti, &ti_g), 0);

    test_callbacks_t cb;
    memset(&cb, 0, sizeof(cb));
    assert_eq(gui_widget_set_event_handler(plat, btn, on_btn_event, &cb), 0);
    gui_input_set_pointer_handler(input, on_pointer_event, &cb);
    gui_input_set_key_handler(input, on_key_event, &cb);

    /* First frame render + commit */
    uint32_t delay = 0;
    assert_eq(gui_platform_step(plat, &delay), GUI_STATUS_OK);
    assert_true(mock_wait_commits(&srv, 1u));

    pthread_mutex_lock(&srv.mu);
    assert_true(strcmp(srv.last_title, "Windowed Test") == 0);
    assert_true(srv.attach_count >= 2u);
    assert_true(srv.damage_count >= 1u);
    assert_eq(srv.commit_count, 1u);
    uint32_t slot0_id = srv.last_commit_buf_id;
    assert_true(srv.slots[slot0_id].attached);
    /* Verify non-empty rendered pixels in button area */
    bool has_nonzero = false;
    for (uint32_t y = 20; y < 60; y++) {
        for (uint32_t x = 20; x < 120; x++) {
            if (srv.slots[slot0_id].pixels[y * 240u + x] != 0u) {
                has_nonzero = true;
                break;
            }
        }
        if (has_nonzero) break;
    }
    assert_true(has_nonzero);
    /* Record corner background pixel to verify no software cursor is drawn later */
    uint32_t bg_corner = srv.slots[slot0_id].pixels[150u * 240u + 220u];
    pthread_mutex_unlock(&srv.mu);

    /* Drain the automatic buffer release for frame 1 */
    pump_until_idle(plat, input);

    /* ── Back-pressure (EAGAIN) + prev_dirty union sync ── */
    pthread_mutex_lock(&srv.mu);
    srv.hold_release = true;
    uint32_t base_commits = srv.commit_count;
    pthread_mutex_unlock(&srv.mu);

    /* Frame A (occupies 1st free slot) */
    assert_eq(gui_widget_set_text(plat, btn_lbl, "One"), 0);
    assert_eq(gui_platform_step(plat, &delay), GUI_STATUS_OK);
    assert_true(mock_wait_commits(&srv, base_commits + 1u));

    /* Frame B (occupies 2nd free slot; both slots now busy) */
    assert_eq(gui_widget_set_text(plat, btn_lbl, "Two"), 0);
    assert_eq(gui_platform_step(plat, &delay), GUI_STATUS_OK);
    assert_true(mock_wait_commits(&srv, base_commits + 2u));

    pthread_mutex_lock(&srv.mu);
    uint32_t held_id_0 = 0u;
    uint32_t held_gen_0 = srv.slots[0].gen;
    uint32_t held_id_1 = 1u;
    uint32_t held_gen_1 = srv.slots[1].gen;
    pthread_mutex_unlock(&srv.mu);

    /* Frame C: both slots busy -> must return GUI_STATUS_EAGAIN and keep pending_present */
    assert_eq(gui_widget_set_text(plat, btn_lbl, "Three"), 0);
    assert_eq(gui_platform_step(plat, &delay), GUI_STATUS_EAGAIN);

    /* Release one slot -> next dispatch + step must flush the pending frame */
    wm_evt_buffer_release_t rel0 = { .buffer_id = held_id_0, .buffer_gen = held_gen_0 };
    mock_send_event(&srv, WM_EVT_BUFFER_RELEASE, &rel0, sizeof(rel0));
    usleep(5000);
    assert_eq(gui_input_dispatch(input, NULL, 0), 0);
    assert_eq(gui_platform_step(plat, &delay), GUI_STATUS_OK);
    assert_true(mock_wait_commits(&srv, base_commits + 3u));

    /* Release second slot and restore auto-release */
    wm_evt_buffer_release_t rel1 = { .buffer_id = held_id_1, .buffer_gen = held_gen_1 };
    mock_send_event(&srv, WM_EVT_BUFFER_RELEASE, &rel1, sizeof(rel1));
    pthread_mutex_lock(&srv.mu);
    srv.hold_release = false;
    pthread_mutex_unlock(&srv.mu);
    pump_until_idle(plat, input);

    /* ── Absolute pointer input + no software cursor ── */
    wm_evt_pointer_t pe_enter = {
        .x = 220, .y = 150, .kind = WM_POINTER_ENTER,
        .buttons = 0, .changed_buttons = 0, .wheel = 0, .serial = 1
    };
    mock_send_event(&srv, WM_EVT_POINTER, &pe_enter, sizeof(pe_enter));
    pump_until_idle(plat, input);

    /* Verify corner pixel at (220, 150) is still clean background (no software cursor) */
    pthread_mutex_lock(&srv.mu);
    uint32_t cur_slot = srv.last_commit_buf_id;
    assert_eq(srv.slots[cur_slot].pixels[150u * 240u + 220u], bg_corner);
    pthread_mutex_unlock(&srv.mu);

    /* Move into button center (70, 40) and click */
    wm_evt_pointer_t pe_move = {
        .x = 70, .y = 40, .kind = WM_POINTER_MOTION,
        .buttons = 0, .changed_buttons = 0, .wheel = 0, .serial = 2
    };
    wm_evt_pointer_t pe_down = {
        .x = 70, .y = 40, .kind = WM_POINTER_BUTTON,
        .buttons = 1, .changed_buttons = 1, .wheel = 0, .serial = 3
    };
    wm_evt_pointer_t pe_up = {
        .x = 70, .y = 40, .kind = WM_POINTER_BUTTON,
        .buttons = 0, .changed_buttons = 1, .wheel = 0, .serial = 4
    };
    wm_evt_pointer_t pe_leave = {
        .x = 70, .y = 40, .kind = WM_POINTER_LEAVE,
        .buttons = 0, .changed_buttons = 0, .wheel = 0, .serial = 5
    };
    mock_send_event(&srv, WM_EVT_POINTER, &pe_move, sizeof(pe_move));
    mock_send_event(&srv, WM_EVT_POINTER, &pe_down, sizeof(pe_down));
    mock_send_event(&srv, WM_EVT_POINTER, &pe_up, sizeof(pe_up));
    mock_send_event(&srv, WM_EVT_POINTER, &pe_leave, sizeof(pe_leave));
    pump_until_idle(plat, input);

    assert_eq(cb.btn_activations, 1);
    assert_true(cb.pointer_events >= 3);
    assert_eq(cb.last_ptr_x, 70);
    assert_eq(cb.last_ptr_y, 40);

    /* ── Keyboard input -> focused TEXTINPUT + focus loss ── */
    assert_eq(gui_focus_register(input, ti, GUI_FOCUS_TAB), 0);
    assert_eq(gui_focus_set(input, ti), 0);

    wm_evt_key_t k_h_down = { .physical_key = 0x23, .modifiers = GUI_MOD_LSHIFT, .codepoint = 'H', .action = WM_KEY_DOWN };
    wm_evt_key_t k_h_up   = { .physical_key = 0x23, .modifiers = GUI_MOD_LSHIFT, .codepoint = 0,   .action = WM_KEY_UP };
    wm_evt_key_t k_i_down = { .physical_key = 0x17, .modifiers = 0,              .codepoint = 'i', .action = WM_KEY_DOWN };
    wm_evt_key_t k_i_up   = { .physical_key = 0x17, .modifiers = 0,              .codepoint = 0,   .action = WM_KEY_UP };
    mock_send_event(&srv, WM_EVT_KEY, &k_h_down, sizeof(k_h_down));
    mock_send_event(&srv, WM_EVT_KEY, &k_h_up, sizeof(k_h_up));
    mock_send_event(&srv, WM_EVT_KEY, &k_i_down, sizeof(k_i_down));
    mock_send_event(&srv, WM_EVT_KEY, &k_i_up, sizeof(k_i_up));
    pump_until_idle(plat, input);

    char text_buf[32];
    size_t text_len = 0;
    assert_eq(gui_widget_get_text(plat, ti, text_buf, sizeof(text_buf), &text_len), 0);
    assert_true(strcmp(text_buf, "Hi") == 0);
    assert_eq(text_len, 2u);
    assert_true(cb.key_events >= 4);

    /* Focus loss cancels active key cleanly */
    wm_evt_key_t k_x_down = { .physical_key = 0x2D, .modifiers = 0, .codepoint = 'x', .action = WM_KEY_DOWN };
    wm_evt_focus_t f_lost = { .focused = 0u, .reserved = 0u };
    mock_send_event(&srv, WM_EVT_KEY, &k_x_down, sizeof(k_x_down));
    mock_send_event(&srv, WM_EVT_FOCUS, &f_lost, sizeof(f_lost));
    pump_until_idle(plat, input);

    /* ── WM_EVT_CONFIGURE resize + ACK_CONFIGURE ── */
    pthread_mutex_lock(&srv.mu);
    uint32_t commits_before_resize = srv.commit_count;
    pthread_mutex_unlock(&srv.mu);

    wm_evt_configure_t cfg_evt = {
        .serial = 42u,
        .width = 320u,
        .height = 200u,
        .state_flags = WM_STATE_ACTIVATED,
    };
    mock_send_event(&srv, WM_EVT_CONFIGURE, &cfg_evt, sizeof(cfg_evt));
    pump_until_idle(plat, input);

    assert_true(mock_wait_ack(&srv, 42u));
    assert_eq(gui_platform_get_width(plat), 320u);
    assert_eq(gui_platform_get_height(plat), 200u);
    assert_true(mock_wait_commits(&srv, commits_before_resize + 1u));

    pthread_mutex_lock(&srv.mu);
    uint32_t resized_slot = srv.last_commit_buf_id;
    assert_eq(srv.slots[resized_slot].width, 320u);
    assert_eq(srv.slots[resized_slot].height, 200u);
    assert_true(srv.slots[resized_slot].gen >= 2u);
    pthread_mutex_unlock(&srv.mu);

    /* ── Graceful WM_EVT_CLOSE -> GUI_STATUS_CLOSED ── */
    mock_send_event(&srv, WM_EVT_CLOSE, NULL, 0u);
    usleep(5000);
    (void)gui_input_dispatch(input, NULL, 0);
    gui_status_t close_st = gui_platform_step(plat, &delay);
    assert_eq(close_st, GUI_STATUS_CLOSED);
    assert_true(strcmp(gui_platform_status_reason(GUI_STATUS_CLOSED), "window closed") == 0);

    gui_platform_destroy(plat);
    mock_server_stop(&srv);
    assert_eq(g_gfx_stub_calls, 0);
}

static void windowed_server_disconnect_returns_closed(void) {
    g_gfx_stub_calls = 0;
    mock_wm_server_t srv;
    assert_eq(mock_server_start(&srv, "disc"), 0);

    gui_config_t cfg = {
        .mode = GUI_MODE_WINDOWED,
        .width = 160,
        .height = 120,
        .window_title = "Disconnect Test",
        .wm_socket_path = srv.sock_path,
    };
    gui_platform_t *plat = gui_platform_create(&cfg);
    assert_not_null(plat);

    uint32_t delay = 0;
    assert_eq(gui_platform_step(plat, &delay), GUI_STATUS_OK);
    assert_true(mock_wait_commits(&srv, 1u));

    mock_force_disconnect(&srv);
    usleep(10000);

    gui_status_t st = gui_platform_step(plat, &delay);
    assert_eq(st, GUI_STATUS_CLOSED);

    gui_platform_destroy(plat);
    mock_server_stop(&srv);
    assert_eq(g_gfx_stub_calls, 0);
}

static bool mock_wait_active_count(mock_wm_multi_t *mock, int expected, int timeout_ms)
{
    int waited = 0;
    while (waited <= timeout_ms) {
        if (mock_wm_multi_active_count(mock) == expected) return true;
        usleep(5000);
        waited += 5;
    }
    return mock_wm_multi_active_count(mock) == expected;
}

static gui_config_t make_mock_cfg(const mock_wm_multi_t *mock, const char *title,
                                  uint32_t w, uint32_t h)
{
    gui_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.mode = GUI_MODE_WINDOWED;
    cfg.width = w;
    cfg.height = h;
    cfg.window_title = title;
    cfg.wm_socket_path = mock_wm_multi_socket(mock);
    cfg.window_flags = 0u;
    return cfg;
}

static gui_window_role_t make_role(gui_window_layer_t layer, uint32_t anchor,
                                   uint32_t zone, uint32_t zone_edge,
                                   uint32_t mt, uint32_t mb, uint32_t ml,
                                   uint32_t mr, gui_window_keyboard_t kb)
{
    gui_window_role_t r;
    memset(&r, 0, sizeof(r));
    r.layer = layer;
    r.anchor = anchor;
    r.exclusive_zone = zone;
    r.zone_edge = zone_edge;
    r.margin_top = mt;
    r.margin_bottom = mb;
    r.margin_left = ml;
    r.margin_right = mr;
    r.keyboard = kb;
    return r;
}

static void attach_windowed_input(gui_platform_t *p, gui_input_t **out,
                                  test_callbacks_t *cb)
{
    gui_input_config_t icfg = { .mode = GUI_INPUT_WINDOWED, .require_mouse = true };
    gui_input_t *in = gui_input_create(p, &icfg);
    assert_not_null(in);
    if (cb) {
        gui_input_set_pointer_handler(in, on_pointer_event, cb);
        gui_input_set_key_handler(in, on_key_event, cb);
    }
    *out = in;
}

static void windowed_hidpi_welcome_and_runtime_scale_switch(void) {
    g_gfx_stub_calls = 0;
    mock_wm_server_t srv;
    assert_eq(mock_server_start(&srv, "hidpi"), 0);
    pthread_mutex_lock(&srv.mu);
    srv.welcome_scale_pct = 150u;
    pthread_mutex_unlock(&srv.mu);

    gui_config_t cfg = {
        .mode = GUI_MODE_WINDOWED,
        .width = 200,
        .height = 100,
        .window_title = "HiDPI Window",
        .wm_socket_path = srv.sock_path,
    };
    gui_platform_t *plat = gui_platform_create(&cfg);
    assert_not_null(plat);
    assert_eq(gui_platform_get_scale_pct(plat), 150u);
    assert_eq(gui_platform_get_width(plat), 200u);
    assert_eq(gui_platform_get_height(plat), 100u);
    assert_eq(gui_platform_get_physical_width(plat), 300u);
    assert_eq(gui_platform_get_physical_height(plat), 150u);

    uint32_t delay = 0;
    assert_eq(gui_platform_step(plat, &delay), GUI_STATUS_OK);
    assert_true(mock_wait_commits(&srv, 1u));

    pthread_mutex_lock(&srv.mu);
    assert_true((srv.last_hello_caps & WM_CAP_SCALE) != 0u);
    assert_eq(srv.last_buffer_scale, 150u);
    uint32_t slot0 = srv.last_commit_buf_id;
    assert_eq(srv.slots[slot0].width, 300u);
    assert_eq(srv.slots[slot0].height, 150u);
    pthread_mutex_unlock(&srv.mu);

    /* Send runtime WM_EVT_OUTPUT_SCALE -> 200% */
    wm_evt_output_scale_t sc_evt = {
        .scale_pct = 200u,
        .logical_width = 640u,
        .logical_height = 360u,
        .phys_width = 1280u,
        .phys_height = 720u,
        .reserved = 0u,
    };
    pthread_mutex_lock(&srv.mu);
    mock_send_frame(srv.client_fd, WM_EVT_OUTPUT_SCALE, 0u, &sc_evt, sizeof(sc_evt));
    pthread_mutex_unlock(&srv.mu);
    usleep(5000);
    assert_eq(gui_platform_step(plat, &delay), GUI_STATUS_OK);
    assert_true(mock_wait_commits(&srv, 2u));

    assert_eq(gui_platform_get_scale_pct(plat), 200u);
    assert_eq(gui_platform_get_width(plat), 200u);
    assert_eq(gui_platform_get_height(plat), 100u);
    assert_eq(gui_platform_get_physical_width(plat), 400u);
    assert_eq(gui_platform_get_physical_height(plat), 200u);

    pthread_mutex_lock(&srv.mu);
    assert_eq(srv.last_buffer_scale, 200u);
    uint32_t slot1 = srv.last_commit_buf_id;
    assert_eq(srv.slots[slot1].width, 400u);
    assert_eq(srv.slots[slot1].height, 200u);
    pthread_mutex_unlock(&srv.mu);

    gui_platform_destroy(plat);
    mock_server_stop(&srv);
    assert_eq(g_gfx_stub_calls, 0);
}


static void test_windowed_multi_platform_lifecycle(void)
{
    g_gfx_stub_calls = 0;
    mock_wm_multi_t mock;
    assert_eq(mock_wm_multi_start(&mock, 800u, 600u, "multi"), 0);
    const char *sock = mock_wm_multi_socket(&mock);

    gui_screen_info_t scr;
    assert_eq(gui_query_screen(sock, &scr), 0);
    assert_eq(scr.width, 800u);
    assert_eq(scr.height, 600u);
    assert_true(scr.supports_layers);
    assert_true(scr.supports_layer_v2);

    gui_config_t cfg_top = make_mock_cfg(&mock, "TopBar", 800u, 32u);
    gui_config_t cfg_task = make_mock_cfg(&mock, "TaskBar", 800u, 96u);
    gui_config_t cfg_content = make_mock_cfg(&mock, "Content", 800u, 472u);
    gui_window_role_t top_role = make_role(GUI_WINDOW_LAYER_TOP,
        GUI_WINDOW_ANCHOR_TOP | GUI_WINDOW_ANCHOR_LEFT | GUI_WINDOW_ANCHOR_RIGHT,
        32u, GUI_WINDOW_ANCHOR_TOP, 0, 0, 0, 0,
        GUI_WINDOW_KEYBOARD_ON_DEMAND);
    gui_window_role_t task_role = make_role(GUI_WINDOW_LAYER_TOP,
        GUI_WINDOW_ANCHOR_BOTTOM | GUI_WINDOW_ANCHOR_LEFT | GUI_WINDOW_ANCHOR_RIGHT,
        96u, GUI_WINDOW_ANCHOR_BOTTOM, 0, 0, 0, 0,
        GUI_WINDOW_KEYBOARD_ON_DEMAND);
    gui_window_role_t content_role = make_role(GUI_WINDOW_LAYER_NORMAL,
        GUI_WINDOW_ANCHOR_TOP | GUI_WINDOW_ANCHOR_LEFT |
        GUI_WINDOW_ANCHOR_BOTTOM | GUI_WINDOW_ANCHOR_RIGHT,
        0u, 0u, 32u, 96u, 0u, 0u, GUI_WINDOW_KEYBOARD_ON_DEMAND);

    bool uncertain = true;
    gui_platform_t *p_top = gui_platform_create_windowed(&cfg_top, &top_role, &scr, &uncertain);
    assert_not_null(p_top);
    assert_false(uncertain);
    gui_platform_t *p_task = gui_platform_create_windowed(&cfg_task, &task_role, &scr, &uncertain);
    assert_not_null(p_task);
    assert_false(uncertain);
    gui_platform_t *p_content = gui_platform_create_windowed(&cfg_content, &content_role, &scr, &uncertain);
    assert_not_null(p_content);
    assert_false(uncertain);

    assert_eq(gui_platform_get_width(p_top), 800u);
    assert_eq(gui_platform_get_height(p_top), 32u);
    assert_eq(gui_platform_get_width(p_task), 800u);
    assert_eq(gui_platform_get_height(p_task), 96u);
    assert_eq(gui_platform_get_width(p_content), 800u);
    assert_eq(gui_platform_get_height(p_content), 472u);
    assert_eq(gui_platform_get_mode(p_top), GUI_MODE_WINDOWED);
    assert_eq(gui_platform_get_mode(p_task), GUI_MODE_WINDOWED);
    assert_eq(gui_platform_get_mode(p_content), GUI_MODE_WINDOWED);

    gui_widget_t root_content = GUI_WIDGET_NONE;
    assert_eq(gui_widget_create(p_content, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root_content), 0);
    gui_platform_stats_t st_top, st_content;
    assert_eq(gui_platform_get_stats(p_top, &st_top), 0);
    assert_eq(gui_platform_get_stats(p_content, &st_content), 0);
    assert_true(strcmp(st_top.renderer_name, "os01-wm") == 0);
    assert_true(strcmp(st_content.renderer_name, "os01-wm") == 0);
    assert_true(st_content.widget_count >= 1u);
    assert_true(st_content.widget_count != st_top.widget_count);

    gui_input_t *in_top = NULL, *in_task = NULL, *in_content = NULL;
    test_callbacks_t top_cb;
    memset(&top_cb, 0, sizeof(top_cb));
    attach_windowed_input(p_top, &in_top, &top_cb);
    attach_windowed_input(p_task, &in_task, NULL);
    test_callbacks_t content_cb;
    memset(&content_cb, 0, sizeof(content_cb));
    attach_windowed_input(p_content, &in_content, &content_cb);

    assert_eq(gui_platform_confirm_first_frame(p_top, 1000u), 0);
    assert_eq(gui_platform_confirm_first_frame(p_task, 1000u), 0);
    assert_eq(gui_platform_confirm_first_frame(p_content, 1000u), 0);

    mock_wm_multi_conn_snapshot_t snaps[MOCK_WM_MAX_CONN];
    int nsnap = mock_wm_multi_snapshot(&mock, snaps, MOCK_WM_MAX_CONN);
    assert_eq(nsnap, 3);
    int top_idx = -1, task_idx = -1, content_idx = -1;
    for (int i = 0; i < nsnap; i++) {
        if (strcmp(snaps[i].title, "TopBar") == 0) top_idx = i;
        if (strcmp(snaps[i].title, "TaskBar") == 0) task_idx = i;
        if (strcmp(snaps[i].title, "Content") == 0) content_idx = i;
        assert_true(snaps[i].surface_created);
        assert_eq(snaps[i].attach_count, 2u);
        assert_true(snaps[i].commit_count >= 1u);
        assert_true(snaps[i].ping_count >= 3u);
    }
    assert_true(top_idx >= 0 && task_idx >= 0 && content_idx >= 0);
    assert_eq(snaps[top_idx].layer, WM_LAYER_TOP);
    assert_eq(snaps[top_idx].exclusive_zone, 32u);
    assert_eq(snaps[top_idx].zone_edge, WM_LAYER_ANCHOR_TOP);
    assert_eq(snaps[top_idx].keyboard_interactivity, WM_KEYBOARD_ON_DEMAND);
    assert_eq(snaps[task_idx].layer, WM_LAYER_TOP);
    assert_eq(snaps[task_idx].exclusive_zone, 96u);
    assert_eq(snaps[task_idx].zone_edge, WM_LAYER_ANCHOR_BOTTOM);
    assert_eq(snaps[content_idx].layer, WM_LAYER_NORMAL);
    assert_eq(snaps[content_idx].exclusive_zone, 0u);
    assert_eq(snaps[content_idx].margin_top, 32u);
    assert_eq(snaps[content_idx].margin_bottom, 96u);
    assert_eq(snaps[content_idx].anchor,
              WM_LAYER_ANCHOR_TOP | WM_LAYER_ANCHOR_LEFT |
              WM_LAYER_ANCHOR_BOTTOM | WM_LAYER_ANCHOR_RIGHT);

    /* Inject keyboard to top panel and pointer to content independently. */
    assert_eq(mock_wm_multi_send_key(&mock, snaps[top_idx].conn_index, 0x1Eu, 'k'), 0);
    struct pollfd pfds[2];
    int np = gui_input_get_pollfds(in_top, pfds);
    assert_true(np > 0);
    (void)poll(pfds, (nfds_t)np, 200);
    (void)gui_input_dispatch(in_top, pfds, (unsigned)np);
    uint32_t delay = 0;
    assert_eq(gui_platform_step(p_top, &delay), GUI_STATUS_OK);
    assert_true(top_cb.key_events >= 1);
    assert_eq(top_cb.last_key_cp, (uint32_t)'k');

    assert_eq(mock_wm_multi_send_pointer(&mock, snaps[content_idx].conn_index,
                                        15, 25, 1u, 1u), 0);
    np = gui_input_get_pollfds(in_content, pfds);
    assert_true(np > 0);
    (void)poll(pfds, (nfds_t)np, 200);
    (void)gui_input_dispatch(in_content, pfds, (unsigned)np);
    assert_eq(gui_platform_step(p_content, &delay), GUI_STATUS_OK);
    assert_true(content_cb.pointer_events >= 1);
    assert_eq(content_cb.last_ptr_x, 15);
    assert_eq(content_cb.last_ptr_y, 25);

    assert_eq(gui_platform_destroy_confirmed(p_content, 1000u), 0);
    assert_eq(gui_platform_destroy_confirmed(p_top, 1000u), 0);
    assert_eq(gui_platform_destroy_confirmed(p_task, 1000u), 0);
    assert_true(mock_wait_active_count(&mock, 0, 1000));

    /* Mode exclusivity: OFFSCREEN exclusive, WINDOWED exclusive via ONSCREEN. */
    gui_config_t off_cfg = { .mode = GUI_MODE_OFFSCREEN, .width = 64u, .height = 48u };
    gui_platform_t *off = gui_platform_create(&off_cfg);
    assert_not_null(off);
    errno = 0;
    assert_null(gui_platform_create(&off_cfg));
    assert_eq(errno, EBUSY);
    gui_config_t win_cfg = make_mock_cfg(&mock, "W", 160u, 120u);
    errno = 0;
    assert_null(gui_platform_create(&win_cfg));
    assert_eq(errno, EBUSY);
    errno = 0;
    assert_null(gui_platform_create(NULL));
    assert_eq(errno, EBUSY);
    gui_platform_destroy(off);

    gui_window_role_t legacy_role = make_role(GUI_WINDOW_LAYER_TOP,
        GUI_WINDOW_ANCHOR_TOP | GUI_WINDOW_ANCHOR_LEFT, 0u, 0u, 0, 0, 0, 0,
        GUI_WINDOW_KEYBOARD_NONE);
    gui_platform_t *p_win = gui_platform_create_windowed(&win_cfg, &legacy_role, &scr, &uncertain);
    assert_not_null(p_win);
    errno = 0;
    assert_null(gui_platform_create(&off_cfg));
    assert_eq(errno, EBUSY);
    assert_eq(gui_platform_destroy_confirmed(p_win, 1000u), 0);
    off = gui_platform_create(&off_cfg);
    assert_not_null(off);
    gui_platform_destroy(off);

    /* Tick error isolation: destroying one platform must not clear the
     * latched global clock error for another platform. */
    gui_config_t cfg_a = make_mock_cfg(&mock, "TickA", 320u, 32u);
    gui_platform_t *pa = gui_platform_create_windowed(&cfg_a, &legacy_role, &scr, &uncertain);
    assert_not_null(pa);
    gui_config_t cfg_b = make_mock_cfg(&mock, "TickB", 320u, 32u);
    gui_platform_t *pb = gui_platform_create_windowed(&cfg_b, &legacy_role, &scr, &uncertain);
    assert_not_null(pb);
    g_inject_clock_fail_once = 1;
    errno = 0;
    delay = 0;
    assert_eq(gui_platform_step(pa, &delay), GUI_STATUS_ERROR);
    assert_eq(errno, EIO);
    assert_eq(gui_platform_destroy_confirmed(pb, 1000u), 0);
    errno = 0;
    assert_eq(gui_platform_step(pa, &delay), GUI_STATUS_ERROR);
    assert_eq(errno, EIO);
    assert_eq(gui_platform_destroy_confirmed(pa, 1000u), 0);
    assert_true(mock_wait_active_count(&mock, 0, 1000));

    mock_wm_multi_stop(&mock);
    assert_eq(g_gfx_stub_calls, 0);
}

static void test_windowed_create_confirm_and_errors(void)
{
    g_gfx_stub_calls = 0;
    mock_wm_multi_t mock;
    assert_eq(mock_wm_multi_start(&mock, 800u, 600u, "errs"), 0);
    const char *sock = mock_wm_multi_socket(&mock);
    gui_screen_info_t scr;
    assert_eq(gui_query_screen(sock, &scr), 0);

    gui_config_t cfg = make_mock_cfg(&mock, "Top", 800u, 32u);
    gui_window_role_t role = make_role(GUI_WINDOW_LAYER_TOP,
        GUI_WINDOW_ANCHOR_TOP | GUI_WINDOW_ANCHOR_LEFT | GUI_WINDOW_ANCHOR_RIGHT,
        32u, GUI_WINDOW_ANCHOR_TOP, 0, 0, 0, 0,
        GUI_WINDOW_KEYBOARD_ON_DEMAND);

    /* CREATE rejected -> NULL/EINVAL, no leaked connection. */
    mock_wm_multi_set_create_error(&mock, WM_ERR_INVALID_ARG);
    bool uncertain = true;
    errno = 0;
    assert_null(gui_platform_create_windowed(&cfg, &role, &scr, &uncertain));
    assert_eq(errno, EINVAL);
    assert_false(uncertain);
    mock_wm_multi_set_create_error(&mock, 0u);
    assert_true(mock_wait_active_count(&mock, 0, 1000));

    /* ATTACH failure -> confirmed DESTROY, ENOMEM, no uncertain link. */
    mock_wm_multi_set_attach_error(&mock, 2, WM_ERR_NO_MEMORY);
    uncertain = true;
    errno = 0;
    assert_null(gui_platform_create_windowed(&cfg, &role, &scr, &uncertain));
    assert_eq(errno, ENOMEM);
    assert_false(uncertain);
    mock_wm_multi_set_attach_error(&mock, 0, 0u);
    assert_true(mock_wait_active_count(&mock, 0, 1000));

    /* Screen/capability mismatch is rejected before CREATE. */
    gui_screen_info_t wrong = scr;
    wrong.width = 1024u;
    uncertain = true;
    errno = 0;
    assert_null(gui_platform_create_windowed(&cfg, &role, &wrong, &uncertain));
    assert_eq(errno, EINVAL);
    assert_false(uncertain);
    assert_true(mock_wait_active_count(&mock, 0, 1000));

    /* Valid create/confirm, then successful confirmed destroy. */
    gui_platform_t *p = gui_platform_create_windowed(&cfg, &role, &scr, &uncertain);
    assert_not_null(p);
    assert_false(uncertain);
    assert_eq(gui_platform_confirm_first_frame(p, 1000u), 0);
    assert_eq(gui_platform_destroy_confirmed(p, 1000u), 0);
    assert_true(mock_wait_active_count(&mock, 0, 1000));

    /* DESTROY without PONG -> bounded timeout, connection invalidated. */
    p = gui_platform_create_windowed(&cfg, &role, &scr, &uncertain);
    assert_not_null(p);
    assert_eq(gui_platform_confirm_first_frame(p, 1000u), 0);
    mock_wm_multi_set_drop_pong(&mock, true);
    struct timespec t0, t1;
    assert_eq(clock_gettime(CLOCK_MONOTONIC, &t0), 0);
    errno = 0;
    assert_eq(gui_platform_destroy_confirmed(p, 80u), -1);
    assert_eq(errno, ETIMEDOUT);
    assert_eq(clock_gettime(CLOCK_MONOTONIC, &t1), 0);
    int64_t elapsed = (int64_t)(t1.tv_sec - t0.tv_sec) * 1000 +
                      (int64_t)(t1.tv_nsec - t0.tv_nsec) / 1000000;
    assert_true(elapsed >= 60);
    assert_true(elapsed <= 1000);
    mock_wm_multi_set_drop_pong(&mock, false);
    assert_true(mock_wait_active_count(&mock, 0, 1000));

    /* DESTROY returns an explicit server error -> mapped errno and failure. */
    p = gui_platform_create_windowed(&cfg, &role, &scr, &uncertain);
    assert_not_null(p);
    assert_eq(gui_platform_confirm_first_frame(p, 1000u), 0);
    mock_wm_multi_set_destroy_error(&mock, WM_ERR_INVALID_OBJECT);
    errno = 0;
    assert_eq(gui_platform_destroy_confirmed(p, 1000u), -1);
    assert_eq(errno, ENOENT);
    mock_wm_multi_set_destroy_error(&mock, 0u);
    assert_true(mock_wait_active_count(&mock, 0, 1000));

    /* COMMIT rejected -> confirm returns EINVAL, step stays terminal. */
    p = gui_platform_create_windowed(&cfg, &role, &scr, &uncertain);
    assert_not_null(p);
    mock_wm_multi_set_commit_error(&mock, WM_ERR_INVALID_ARG);
    errno = 0;
    assert_eq(gui_platform_confirm_first_frame(p, 1000u), -1);
    assert_eq(errno, EINVAL);
    uint32_t delay = 0;
    errno = 0;
    assert_eq(gui_platform_step(p, &delay), GUI_STATUS_ERROR);
    assert_eq(errno, EINVAL);
    mock_wm_multi_set_commit_error(&mock, 0u);
    assert_eq(gui_platform_destroy_confirmed(p, 1000u), 0);
    assert_true(mock_wait_active_count(&mock, 0, 1000));

    /* Continuous unrelated events without PONG -> confirm deadline timeout. */
    p = gui_platform_create_windowed(&cfg, &role, &scr, &uncertain);
    assert_not_null(p);
    mock_wm_multi_set_drop_pong(&mock, true);
    mock_wm_multi_set_flood_events(&mock, true);
    assert_eq(clock_gettime(CLOCK_MONOTONIC, &t0), 0);
    errno = 0;
    assert_eq(gui_platform_confirm_first_frame(p, 80u), -1);
    assert_eq(errno, ETIMEDOUT);
    assert_eq(clock_gettime(CLOCK_MONOTONIC, &t1), 0);
    elapsed = (int64_t)(t1.tv_sec - t0.tv_sec) * 1000 +
              (int64_t)(t1.tv_nsec - t0.tv_nsec) / 1000000;
    assert_true(elapsed >= 60);
    assert_true(elapsed <= 1000);
    mock_wm_multi_set_flood_events(&mock, false);
    mock_wm_multi_set_drop_pong(&mock, false);
    assert_eq(gui_platform_destroy_confirmed(p, 1000u), 0);
    assert_true(mock_wait_active_count(&mock, 0, 1000));

    /* Enum conversion: GUI_WINDOW_LAYER_BACKGROUND (2) must map to
     * WM_LAYER_BACKGROUND (0), not a raw cast. */
    gui_config_t bg_cfg = make_mock_cfg(&mock, "Bg", 800u, 600u);
    gui_window_role_t bg_role = make_role(GUI_WINDOW_LAYER_BACKGROUND, 0u, 0u, 0u,
                                          0, 0, 0, 0, GUI_WINDOW_KEYBOARD_NONE);
    p = gui_platform_create_windowed(&bg_cfg, &bg_role, &scr, &uncertain);
    assert_not_null(p);
    assert_eq(gui_platform_confirm_first_frame(p, 1000u), 0);
    mock_wm_multi_conn_snapshot_t snap;
    assert_eq(mock_wm_multi_snapshot(&mock, &snap, 1), 1);
    assert_eq(snap.layer, WM_LAYER_BACKGROUND);
    assert_eq(snap.width, 800u);
    assert_eq(snap.height, 600u);
    assert_eq(gui_platform_destroy_confirmed(p, 1000u), 0);
    assert_true(mock_wait_active_count(&mock, 0, 1000));

    mock_wm_multi_stop(&mock);
    assert_eq(g_gfx_stub_calls, 0);
}


typedef struct gui6c_dismiss_rec {
    int count;
    gui_platform_t *last_platform;
    uint32_t last_reason;
} gui6c_dismiss_rec_t;

static void gui6c_on_dismiss_cb(gui_platform_t *platform, uint32_t reason, void *userdata)
{
    gui6c_dismiss_rec_t *rec = (gui6c_dismiss_rec_t *)userdata;
    rec->count++;
    rec->last_platform = platform;
    rec->last_reason = reason;
}

static void test_windowed_gui6c_auto_dismiss_and_input_rect(void)
{
    g_gfx_stub_calls = 0;

    /* Offscreen platform rejects gui_platform_set_input_rect with ENOTSUP. */
    gui_config_t off_cfg = {
        .mode = GUI_MODE_OFFSCREEN,
        .width = 64u,
        .height = 64u,
    };
    gui_platform_t *off = gui_platform_create(&off_cfg);
    assert_not_null(off);
    errno = 0;
    assert_eq(gui_platform_set_input_rect(off, true, 0u, 0u, 10u, 10u), -1);
    assert_eq(errno, ENOTSUP);
    gui_platform_destroy(off);

    mock_wm_multi_t mock;
    assert_eq(mock_wm_multi_start(&mock, 800u, 600u, "gui6c"), 0);
    gui_screen_info_t scr;
    assert_eq(gui_query_screen(mock_wm_multi_socket(&mock), &scr), 0);

    gui_config_t cfg = make_mock_cfg(&mock, "Popup", 240u, 160u);
    bool uncertain = false;

    /* Non-Overlay roles with auto_dismiss=true must fail locally with EINVAL. */
    gui_window_role_t bad_top = make_role(GUI_WINDOW_LAYER_TOP, GUI_WINDOW_ANCHOR_TOP,
                                          32u, GUI_WINDOW_ANCHOR_TOP, 0, 0, 0, 0,
                                          GUI_WINDOW_KEYBOARD_NONE);
    bad_top.auto_dismiss = true;
    errno = 0;
    assert_null(gui_platform_create_windowed(&cfg, &bad_top, &scr, &uncertain));
    assert_eq(errno, EINVAL);
    assert_false(uncertain);

    gui_window_role_t bad_norm = make_role(GUI_WINDOW_LAYER_NORMAL, 0u, 0u, 0u,
                                           0, 0, 0, 0, GUI_WINDOW_KEYBOARD_ON_DEMAND);
    bad_norm.auto_dismiss = true;
    errno = 0;
    assert_null(gui_platform_create_windowed(&cfg, &bad_norm, &scr, &uncertain));
    assert_eq(errno, EINVAL);

    /* Overlay with auto_dismiss=true succeeds and carries WM_SURFACE_FLAG_AUTO_DISMISS. */
    gui_window_role_t ov_role = make_role(GUI_WINDOW_LAYER_OVERLAY,
                                          GUI_WINDOW_ANCHOR_TOP | GUI_WINDOW_ANCHOR_LEFT,
                                          0u, 0u, 40, 0, 20, 0,
                                          GUI_WINDOW_KEYBOARD_ON_DEMAND);
    ov_role.auto_dismiss = true;
    gui_platform_t *p = gui_platform_create_windowed(&cfg, &ov_role, &scr, &uncertain);
    assert_not_null(p);
    assert_false(uncertain);
    assert_eq(gui_platform_confirm_first_frame(p, 1000u), 0);

    mock_wm_multi_conn_snapshot_t snap;
    assert_eq(mock_wm_multi_snapshot(&mock, &snap, 1), 1);
    assert_eq(snap.layer, WM_LAYER_OVERLAY);
    assert_true((snap.surface_flags & WM_SURFACE_FLAG_AUTO_DISMISS) != 0u);

    /* Invalid reset with non-zero args rejected locally. */
    errno = 0;
    assert_eq(gui_platform_set_input_rect(p, false, 1u, 0u, 0u, 0u), -1);
    assert_eq(errno, EINVAL);

    /* Valid custom input rect and reset are sent to server. */
    assert_eq(gui_platform_set_input_rect(p, true, 12u, 24u, 100u, 80u), 0);
    uint32_t delay = 0;
    assert_eq(gui_platform_step(p, &delay), GUI_STATUS_OK);
    for (int i = 0; i < 50; i++) {
        if (mock_wm_multi_snapshot(&mock, &snap, 1) == 1 && snap.input_rect_count >= 1u) {
            break;
        }
        usleep(5000);
    }
    assert_eq(snap.input_rect_count, 1u);
    assert_eq(snap.last_input_rect_flags, WM_INPUT_RECT_CUSTOM);
    assert_eq(snap.last_input_rect_x, 12u);
    assert_eq(snap.last_input_rect_y, 24u);
    assert_eq(snap.last_input_rect_w, 100u);
    assert_eq(snap.last_input_rect_h, 80u);

    assert_eq(gui_platform_set_input_rect(p, false, 0u, 0u, 0u, 0u), 0);
    assert_eq(gui_platform_step(p, &delay), GUI_STATUS_OK);
    for (int i = 0; i < 50; i++) {
        if (mock_wm_multi_snapshot(&mock, &snap, 1) == 1 && snap.input_rect_count >= 2u) {
            break;
        }
        usleep(5000);
    }
    assert_eq(snap.input_rect_count, 2u);
    assert_eq(snap.last_input_rect_flags, 0u);

    /* Dismiss callback invoked when WM_EVT_DISMISS arrives. */
    gui6c_dismiss_rec_t drec;
    memset(&drec, 0, sizeof(drec));
    gui_platform_set_dismiss_callback(p, gui6c_on_dismiss_cb, &drec);
    assert_eq(mock_wm_multi_send_dismiss(&mock, snap.conn_index, WM_DISMISS_OUTSIDE_CLICK), 0);
    for (int i = 0; i < 50 && drec.count == 0; i++) {
        assert_eq(gui_platform_step(p, &delay), GUI_STATUS_OK);
        if (drec.count == 0) usleep(5000);
    }
    assert_eq(drec.count, 1);
    assert_true(drec.last_platform == p);
    assert_eq(drec.last_reason, (uint32_t)WM_DISMISS_OUTSIDE_CLICK);

    assert_eq(gui_platform_destroy_confirmed(p, 1000u), 0);
    assert_true(mock_wait_active_count(&mock, 0, 1000));
    mock_wm_multi_stop(&mock);
    assert_eq(g_gfx_stub_calls, 0);
}

HOST_CASE(gui_windowed, mode_validation_and_mismatch_rejected, NULL, mode_validation_and_mismatch_rejected, NULL);
HOST_CASE(gui_windowed, windowed_lifecycle_render_backpressure_resize_input_close, NULL, windowed_lifecycle_render_backpressure_resize_input_close, NULL);
HOST_CASE(gui_windowed, windowed_server_disconnect_returns_closed, NULL, windowed_server_disconnect_returns_closed, NULL);
HOST_CASE(gui_windowed, windowed_multi_platform_lifecycle, NULL, test_windowed_multi_platform_lifecycle, NULL);
HOST_CASE(gui_windowed, windowed_create_confirm_and_errors, NULL, test_windowed_create_confirm_and_errors, NULL);
HOST_CASE(gui_windowed, windowed_gui6c_auto_dismiss_and_input_rect, NULL, test_windowed_gui6c_auto_dismiss_and_input_rect, NULL);
HOST_CASE(gui_windowed, windowed_hidpi_welcome_and_runtime_scale_switch, NULL, windowed_hidpi_welcome_and_runtime_scale_switch, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
