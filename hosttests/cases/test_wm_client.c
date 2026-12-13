/* @os01-test
 * id: test_wm_client
 * layer: host
 * subsystem: gui
 * timing: strict
 * tier: pr
 * scenarios: [gui.wm.client]
 */
#include <test_framework.h>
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
#include <unistd.h>

/* ── Host Mock WM Server ─────────────────────────────────────────────── */

typedef struct mock_slot {
    uint32_t *pixels;
    size_t byte_size;
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint32_t gen;
    char shm_name[WM_SHM_NAME_MAX];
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
    uint32_t last_ack_serial;
    uint32_t last_grab_mask;
    uint32_t damage_count;
    uint32_t commit_count;
    uint32_t last_commit_buf_id;
    uint32_t last_commit_buf_gen;
    uint32_t last_commit_pixel0;
    uint32_t last_commit_pixel_end;
    bool hold_release;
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
        wm_evt_welcome_t w = {
            .server_version = WM_PROTO_VERSION,
            .capabilities = 0u,
            .screen_width = 1024u,
            .screen_height = 768u,
            .format = WM_FORMAT_XRGB8888,
            .reserved = 0u,
        };
        mock_send_frame(cfd, WM_EVT_WELCOME, 0u, &w, sizeof(w));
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
        /* Server-side immediate shm_unlink contract (Spec §3.5). */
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
        memcpy(srv->slots[req.buffer_id].shm_name, req.shm_name, WM_SHM_NAME_MAX);
        srv->slots[req.buffer_id].attached = true;
        break;
    }
    case WM_REQ_DAMAGE: {
        wm_req_damage_t req;
        memcpy(&req, payload, sizeof(req));
        srv->damage_count += req.count;
        break;
    }
    case WM_REQ_COMMIT: {
        wm_req_commit_t req;
        memcpy(&req, payload, sizeof(req));
        srv->commit_count++;
        srv->last_commit_buf_id = req.buffer_id;
        srv->last_commit_buf_gen = req.buffer_gen;
        if (req.buffer_id < 2u && srv->slots[req.buffer_id].attached &&
            srv->slots[req.buffer_id].gen == req.buffer_gen) {
            mock_slot_t *s = &srv->slots[req.buffer_id];
            srv->last_commit_pixel0 = s->pixels[0];
            srv->last_commit_pixel_end = s->pixels[(s->byte_size / 4u) - 1u];
        }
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
    case WM_REQ_REQUEST_GRAB: {
        wm_req_grab_t req;
        memcpy(&req, payload, sizeof(req));
        srv->last_grab_mask = req.grab_mask;
        wm_evt_grab_state_t gs = { .grab_mask = req.grab_mask, .active = (req.grab_mask != 0u) ? 1u : 0u };
        mock_send_frame(cfd, WM_EVT_GRAB_STATE, hdr->object_id, &gs, sizeof(gs));
        break;
    }
    case WM_REQ_PING: {
        wm_req_ping_t req;
        memcpy(&req, payload, sizeof(req));
        wm_evt_pong_t pong = { .serial = req.serial, .reserved = 0u };
        mock_send_frame(cfd, WM_EVT_PONG, 0u, &pong, sizeof(pong));
        break;
    }
    case WM_REQ_DESTROY_SURFACE:
        mock_unmap_slot(&srv->slots[0]);
        mock_unmap_slot(&srv->slots[1]);
        break;
    default:
        break;
    }

    pthread_mutex_unlock(&srv->mu);
}

static void *mock_server_main(void *arg) {
    mock_wm_server_t *srv = (mock_wm_server_t *)arg;
    uint8_t rx[16384];
    size_t rx_len = 0;

    while (!srv->stop) {
        struct pollfd pfd;
        if (srv->client_fd < 0) {
            pfd.fd = srv->listen_fd;
            pfd.events = POLLIN;
            int rc = poll(&pfd, 1, 20);
            if (rc > 0 && (pfd.revents & POLLIN)) {
                int cfd = accept(srv->listen_fd, NULL, NULL);
                if (cfd >= 0) {
                    struct ucred cred;
                    socklen_t clen = sizeof(cred);
                    memset(&cred, 0, sizeof(cred));
                    if (getsockopt(cfd, SOL_SOCKET, SO_PEERCRED, &cred, &clen) == 0) {
                        pthread_mutex_lock(&srv->mu);
                        srv->peer_pid = (uint32_t)cred.pid;
                        srv->client_fd = cfd;
                        pthread_mutex_unlock(&srv->mu);
                    } else {
                        close(cfd);
                    }
                    rx_len = 0;
                }
            }
            continue;
        }

        pfd.fd = srv->client_fd;
        pfd.events = POLLIN;
        int rc = poll(&pfd, 1, 20);
        if (rc <= 0) {
            continue;
        }
        if (pfd.revents & (POLLIN | POLLHUP | POLLERR)) {
            ssize_t n = recv(srv->client_fd, rx + rx_len, sizeof(rx) - rx_len, MSG_DONTWAIT);
            if (n <= 0) {
                if (n < 0 && (errno == EINTR || errno == EAGAIN)) {
                    continue;
                }
                pthread_mutex_lock(&srv->mu);
                if (srv->client_fd >= 0) {
                    close(srv->client_fd);
                    srv->client_fd = -1;
                }
                pthread_mutex_unlock(&srv->mu);
                continue;
            }
            rx_len += (size_t)n;

            size_t off = 0;
            while (off < rx_len) {
                wm_msg_hdr_t hdr;
                const uint8_t *payload = NULL;
                size_t consumed = 0;
                int drc = wm_proto_try_decode_frame(rx + off, rx_len - off,
                                                    &hdr, &payload, &consumed);
                if (drc <= 0) {
                    break;
                }
                mock_handle_frame(srv, &hdr, payload);
                off += consumed;
            }
            if (off > 0u) {
                memmove(rx, rx + off, rx_len - off);
                rx_len -= off;
            }
        }
    }
    return NULL;
}

static int mock_server_start(mock_wm_server_t *srv) {
    memset(srv, 0, sizeof(*srv));
    srv->listen_fd = -1;
    srv->client_fd = -1;
    pthread_mutex_init(&srv->mu, NULL);

    snprintf(srv->sock_path, sizeof(srv->sock_path), "/tmp/os01_wm_client_test_%d.sock",
             (int)getpid());
    unlink(srv->sock_path);

    srv->listen_fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (srv->listen_fd < 0) return -1;

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, srv->sock_path, sizeof(addr.sun_path) - 1u);
    if (bind(srv->listen_fd, (const struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(srv->listen_fd);
        return -1;
    }
    if (listen(srv->listen_fd, 4) < 0) {
        close(srv->listen_fd);
        unlink(srv->sock_path);
        return -1;
    }
    srv->running = true;
    if (pthread_create(&srv->thread, NULL, mock_server_main, srv) != 0) {
        close(srv->listen_fd);
        unlink(srv->sock_path);
        return -1;
    }
    return 0;
}

static void mock_server_stop(mock_wm_server_t *srv) {
    srv->stop = true;
    if (srv->running) {
        pthread_join(srv->thread, NULL);
        srv->running = false;
    }
    mock_unmap_slot(&srv->slots[0]);
    mock_unmap_slot(&srv->slots[1]);
    if (srv->client_fd >= 0) close(srv->client_fd);
    if (srv->listen_fd >= 0) close(srv->listen_fd);
    unlink(srv->sock_path);
    pthread_mutex_destroy(&srv->mu);
}

/* ── Client Callback Recorder ────────────────────────────────────────── */

typedef struct cb_log {
    int configure_calls;
    wm_evt_configure_t last_cfg;
    int key_calls;
    wm_evt_key_t last_key;
    int pointer_calls;
    wm_evt_pointer_t last_ptr;
    int focus_calls;
    uint32_t last_focused;
    int grab_calls;
    wm_evt_grab_state_t last_grab;
    int close_calls;
    int error_calls;
    wm_evt_error_t last_err;
    int disconnect_calls;
    int last_disconnect_err;
} cb_log_t;

static void cb_configure(wm_surface_t *s, const wm_evt_configure_t *ev, void *ud) {
    (void)s;
    cb_log_t *log = (cb_log_t *)ud;
    log->configure_calls++;
    log->last_cfg = *ev;
}
static void cb_key(wm_surface_t *s, const wm_evt_key_t *ev, void *ud) {
    (void)s;
    cb_log_t *log = (cb_log_t *)ud;
    log->key_calls++;
    log->last_key = *ev;
}
static void cb_pointer(wm_surface_t *s, const wm_evt_pointer_t *ev, void *ud) {
    (void)s;
    cb_log_t *log = (cb_log_t *)ud;
    log->pointer_calls++;
    log->last_ptr = *ev;
}
static void cb_focus(wm_surface_t *s, const wm_evt_focus_t *ev, void *ud) {
    (void)s;
    cb_log_t *log = (cb_log_t *)ud;
    log->focus_calls++;
    log->last_focused = ev->focused;
}
static void cb_grab(wm_surface_t *s, const wm_evt_grab_state_t *ev, void *ud) {
    (void)s;
    cb_log_t *log = (cb_log_t *)ud;
    log->grab_calls++;
    log->last_grab = *ev;
}
static void cb_close(wm_surface_t *s, void *ud) {
    (void)s;
    cb_log_t *log = (cb_log_t *)ud;
    log->close_calls++;
}
static void cb_error(wm_client_t *c, uint32_t obj, const wm_evt_error_t *ev, void *ud) {
    (void)c; (void)obj;
    cb_log_t *log = (cb_log_t *)ud;
    log->error_calls++;
    log->last_err = *ev;
}
static void cb_disconnect(wm_client_t *c, int err, void *ud) {
    (void)c;
    cb_log_t *log = (cb_log_t *)ud;
    log->disconnect_calls++;
    log->last_disconnect_err = err;
}

int main(void) {
    printf("=== test_wm_client ===\n");

    mock_wm_server_t srv;
    assert_eq(mock_server_start(&srv), 0);

    cb_log_t log;
    memset(&log, 0, sizeof(log));
    wm_callbacks_t cbs = {
        .on_configure = cb_configure,
        .on_key = cb_key,
        .on_pointer = cb_pointer,
        .on_focus = cb_focus,
        .on_grab_state = cb_grab,
        .on_close = cb_close,
        .on_error = cb_error,
        .on_disconnect = cb_disconnect,
    };

    TEST_SUITE("handshake & screen info");
    wm_client_t *client = wm_connect(srv.sock_path, &cbs, &log);
    assert_not_null(client);
    assert_true(wm_client_is_connected(client));
    assert_true(wm_client_get_fd(client) >= 0);

    wm_screen_info_t info;
    assert_eq(wm_client_get_screen_info(client, &info), 0);
    assert_eq(info.width, 1024u);
    assert_eq(info.height, 768u);
    assert_eq(info.format, WM_FORMAT_XRGB8888);
    assert_eq(info.server_version, WM_PROTO_VERSION);
    assert_eq(srv.peer_pid, (uint32_t)getpid());

    TEST_SUITE("surface create, server-side shm_unlink & pixel commit");
    wm_surface_t *surf = wm_surface_create(client, 64u, 48u,
                                           WM_SURFACE_FLAG_RESIZABLE | WM_SURFACE_FLAG_DECORATED,
                                           "Hello WM");
    assert_not_null(surf);
    assert_eq(wm_surface_get_width(surf), 64u);
    assert_eq(wm_surface_get_height(surf), 48u);
    assert_eq(wm_client_roundtrip(client, 1000), 0);

    /* Verify server attached both slots and unlinked shm immediately (re-open -> ENOENT). */
    pthread_mutex_lock(&srv.mu);
    assert_true(srv.slots[0].attached);
    assert_true(srv.slots[1].attached);
    assert_true(strcmp(srv.last_title, "Hello WM") == 0);
    char check_name0[WM_SHM_NAME_MAX + 2];
    char check_name1[WM_SHM_NAME_MAX + 2];
    snprintf(check_name0, sizeof(check_name0), "/%s", srv.slots[0].shm_name);
    snprintf(check_name1, sizeof(check_name1), "/%s", srv.slots[1].shm_name);
    uint32_t old_gen0 = srv.slots[0].gen;
    pthread_mutex_unlock(&srv.mu);

    errno = 0;
    assert_eq(shm_open(check_name0, O_RDONLY, 0), -1);
    assert_eq(errno, ENOENT);
    errno = 0;
    assert_eq(shm_open(check_name1, O_RDONLY, 0), -1);
    assert_eq(errno, ENOENT);

    wm_buffer_t buf0;
    assert_eq(wm_surface_acquire_buffer(surf, &buf0), 0);
    assert_eq(buf0.width, 64u);
    assert_eq(buf0.height, 48u);
    assert_eq(buf0.stride, 64u * 4u);
    buf0.pixels[0] = 0x00112233u;
    buf0.pixels[(64u * 48u) - 1u] = 0x00AABBCCu;

    wm_rect_t dmg = { 0u, 0u, 64u, 48u };
    assert_eq(wm_surface_damage(surf, &dmg, 1u), 0);
    assert_eq(wm_surface_commit(surf, &buf0), 0);
    assert_eq(wm_client_roundtrip(client, 1000), 0);

    pthread_mutex_lock(&srv.mu);
    assert_eq(srv.commit_count, 1u);
    assert_eq(srv.damage_count, 1u);
    assert_eq(srv.last_commit_pixel0, 0x00112233u);
    assert_eq(srv.last_commit_pixel_end, 0x00AABBCCu);
    pthread_mutex_unlock(&srv.mu);

    TEST_SUITE("double-buffer EAGAIN backpressure & release recovery");
    pthread_mutex_lock(&srv.mu);
    srv.hold_release = true;
    pthread_mutex_unlock(&srv.mu);

    wm_buffer_t b1, b2, b3;
    assert_eq(wm_surface_acquire_buffer(surf, &b1), 0);
    assert_eq(wm_surface_commit(surf, &b1), 0);
    assert_eq(wm_surface_acquire_buffer(surf, &b2), 0);
    assert_eq(wm_surface_commit(surf, &b2), 0);
    assert_true(b1.buffer_id != b2.buffer_id);

    errno = 0;
    assert_eq(wm_surface_acquire_buffer(surf, &b3), -1);
    assert_eq(errno, EAGAIN);

    /* Server releases b1 -> client recovers. */
    pthread_mutex_lock(&srv.mu);
    wm_evt_buffer_release_t rel1 = { .buffer_id = b1.buffer_id, .buffer_gen = b1.buffer_gen };
    mock_send_frame(srv.client_fd, WM_EVT_BUFFER_RELEASE, wm_surface_get_id(surf), &rel1, sizeof(rel1));
    pthread_mutex_unlock(&srv.mu);
    assert_eq(wm_client_roundtrip(client, 1000), 0);

    assert_eq(wm_surface_acquire_buffer(surf, &b3), 0);
    assert_eq(b3.buffer_id, b1.buffer_id);

    TEST_SUITE("configure -> resize -> ack_configure & stale buffer_gen ABA protection");
    pthread_mutex_lock(&srv.mu);
    wm_evt_configure_t cfg = {
        .serial = 77u, .width = 128u, .height = 96u, .state_flags = WM_STATE_ACTIVATED
    };
    mock_send_frame(srv.client_fd, WM_EVT_CONFIGURE, wm_surface_get_id(surf), &cfg, sizeof(cfg));
    pthread_mutex_unlock(&srv.mu);
    assert_eq(wm_client_roundtrip(client, 1000), 0);
    assert_eq(log.configure_calls, 1);
    assert_eq(log.last_cfg.serial, 77u);
    assert_eq(log.last_cfg.width, 128u);
    assert_eq(log.last_cfg.height, 96u);

    assert_eq(wm_surface_resize(surf, 128u, 96u), 0);
    assert_eq(wm_surface_get_width(surf), 128u);
    assert_eq(wm_surface_get_height(surf), 96u);
    assert_eq(wm_surface_ack_configure(surf, 77u), 0);
    assert_eq(wm_client_roundtrip(client, 1000), 0);
    assert_eq(srv.last_ack_serial, 77u);

    /* Occupy both resized slots (hold_release is still true). */
    wm_buffer_t nb0, nb1, nb_fail;
    assert_eq(wm_surface_acquire_buffer(surf, &nb0), 0);
    assert_eq(wm_surface_commit(surf, &nb0), 0);
    assert_eq(wm_surface_acquire_buffer(surf, &nb1), 0);
    assert_eq(wm_surface_commit(surf, &nb1), 0);

    /* Inject stale release with old_gen0 for slot 0 -> MUST be ignored! */
    pthread_mutex_lock(&srv.mu);
    wm_evt_buffer_release_t stale_rel = { .buffer_id = 0u, .buffer_gen = old_gen0 };
    mock_send_frame(srv.client_fd, WM_EVT_BUFFER_RELEASE, wm_surface_get_id(surf),
                    &stale_rel, sizeof(stale_rel));
    pthread_mutex_unlock(&srv.mu);
    assert_eq(wm_client_roundtrip(client, 1000), 0);

    errno = 0;
    assert_eq(wm_surface_acquire_buffer(surf, &nb_fail), -1);
    assert_eq(errno, EAGAIN);

    /* Now release with the current gen -> succeeds. */
    pthread_mutex_lock(&srv.mu);
    wm_evt_buffer_release_t cur_rel = { .buffer_id = nb0.buffer_id, .buffer_gen = nb0.buffer_gen };
    mock_send_frame(srv.client_fd, WM_EVT_BUFFER_RELEASE, wm_surface_get_id(surf),
                    &cur_rel, sizeof(cur_rel));
    srv.hold_release = false;
    pthread_mutex_unlock(&srv.mu);
    assert_eq(wm_client_roundtrip(client, 1000), 0);
    assert_eq(wm_surface_acquire_buffer(surf, &nb_fail), 0);

    TEST_SUITE("input, focus, grab_state, close callbacks & server disconnect");
    assert_eq(wm_surface_set_title(surf, "Updated Title"), 0);
    assert_eq(wm_surface_request_grab(surf, WM_GRAB_POINTER, 0u), 0);

    pthread_mutex_lock(&srv.mu);
    wm_evt_key_t kev = { .physical_key = 30u, .modifiers = 1u, .codepoint = 'A', .action = WM_KEY_DOWN };
    wm_evt_pointer_t pev = { .x = 50, .y = 40, .kind = WM_POINTER_BUTTON, .buttons = 1u, .changed_buttons = 1u };
    wm_evt_focus_t fev = { .focused = 1u };
    mock_send_frame(srv.client_fd, WM_EVT_KEY, wm_surface_get_id(surf), &kev, sizeof(kev));
    mock_send_frame(srv.client_fd, WM_EVT_POINTER, wm_surface_get_id(surf), &pev, sizeof(pev));
    mock_send_frame(srv.client_fd, WM_EVT_FOCUS, wm_surface_get_id(surf), &fev, sizeof(fev));
    mock_send_frame(srv.client_fd, WM_EVT_CLOSE, wm_surface_get_id(surf), NULL, 0u);
    pthread_mutex_unlock(&srv.mu);

    assert_eq(wm_client_roundtrip(client, 1000), 0);
    assert_true(strcmp(srv.last_title, "Updated Title") == 0);
    assert_eq(log.grab_calls, 1);
    assert_eq(log.last_grab.grab_mask, WM_GRAB_POINTER);
    assert_eq(log.last_grab.active, 1u);
    assert_eq(log.key_calls, 1);
    assert_eq(log.last_key.codepoint, (uint32_t)'A');
    assert_eq(log.pointer_calls, 1);
    assert_eq(log.last_ptr.x, 50);
    assert_eq(log.last_ptr.y, 40);
    assert_eq(log.focus_calls, 1);
    assert_eq(log.last_focused, 1u);
    assert_eq(log.close_calls, 1);

    /* Server abruptly closes connection -> client detects EPIPE disconnect. */
    pthread_mutex_lock(&srv.mu);
    if (srv.client_fd >= 0) {
        close(srv.client_fd);
        srv.client_fd = -1;
    }
    pthread_mutex_unlock(&srv.mu);

    /* Wait for POLLIN/POLLHUP on client fd and dispatch. */
    struct pollfd cpfd = { .fd = wm_client_get_fd(client), .events = POLLIN };
    assert_true(poll(&cpfd, 1, 1000) > 0);
    errno = 0;
    assert_eq(wm_client_dispatch(client), -1);
    assert_eq(errno, EPIPE);
    assert_false(wm_client_is_connected(client));
    assert_eq(log.disconnect_calls, 1);

    wm_surface_destroy(surf);
    wm_disconnect(client);
    mock_server_stop(&srv);

    TEST_RESULTS();
    return (__test_stats.failed == 0) ? 0 : 1;
}
