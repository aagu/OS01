#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <uapi/fb.h>
#include <uapi/gfx.h>
#include <wm/wm.h>

static volatile int g_stop = 0;

static void on_sig(int sig)
{
    (void)sig;
    g_stop = 1;
}

typedef struct {
    wm_client_t *client;
    wm_surface_t *surface;
    uint32_t color;
    bool grab_on_key;
    bool needs_redraw;
    bool should_quit;
    bool probe_dirty;
    const char *probe_path;
    uint32_t configure_count;
    uint32_t focus_count;
    uint32_t focused;
    uint32_t key_count;
    uint32_t last_key;
    uint32_t pointer_count;
    uint32_t buttons_count;
    uint32_t grab_state_count;
    uint32_t grab_mask;
    uint32_t close_count;
    uint32_t cur_w;
    uint32_t cur_h;
    uint32_t viewer_check_ok;
    bool error_seen;
} demo_app_t;

static void write_probe(const demo_app_t *app)
{
    if (!app || !app->probe_path || app->probe_path[0] == '\0') {
        return;
    }
    char tmp[256];
    snprintf(tmp, sizeof(tmp), "%s.tmp", app->probe_path);
    FILE *fp = fopen(tmp, "w");
    if (!fp) {
        return;
    }
    fprintf(fp,
            "ready=1\n"
            "configure=%u\n"
            "focus=%u\n"
            "focused=%u\n"
            "key=%u\n"
            "last_key=%u\n"
            "pointer=%u\n"
            "buttons=%u\n"
            "grab_state=%u\n"
            "grab_mask=%u\n"
            "close=%u\n"
            "width=%u\n"
            "height=%u\n"
            "viewer_check=%u\n",
            app->configure_count,
            app->focus_count,
            app->focused,
            app->key_count,
            app->last_key,
            app->pointer_count,
            app->buttons_count,
            app->grab_state_count,
            app->grab_mask,
            app->close_count,
            app->cur_w,
            app->cur_h,
            app->viewer_check_ok);
    fclose(fp);
    rename(tmp, app->probe_path);
}

static int run_probe_bypass(const char *out_path)
{
    int fb_mmap_errno = 0;
    int fb_surrender_errno = 0;
    int fb_setmode_errno = 0;
    int gfx_create_view_errno = 0;

    int fb_fd = open("/dev/fb", O_RDONLY);
    if (fb_fd >= 0) {
        void *p = mmap(NULL, 4096, PROT_READ, MAP_SHARED, fb_fd, 0);
        if (p == MAP_FAILED) {
            fb_mmap_errno = errno;
        } else {
            munmap(p, 4096);
            fb_mmap_errno = 0;
        }

        if (ioctl(fb_fd, FBIOSURRENDER, 0) < 0) {
            fb_surrender_errno = errno;
        }

        struct fb_set_mode_req m = { 800, 600, 32 };
        if (ioctl(fb_fd, FBIOSET_MODE, &m) < 0) {
            fb_setmode_errno = errno;
        }
        close(fb_fd);
    } else {
        fb_mmap_errno = errno;
        fb_surrender_errno = errno;
        fb_setmode_errno = errno;
    }

    int gfx_fd = open("/dev/gfx0", O_RDWR);
    if (gfx_fd >= 0) {
        gfx_view_desc_t desc = { 0, 0, 100, 100 };
        if (ioctl(gfx_fd, GFX_CREATE_VIEW, &desc) < 0) {
            gfx_create_view_errno = errno;
        }
        close(gfx_fd);
    } else {
        gfx_create_view_errno = errno;
    }

    bool ok = (fb_mmap_errno == EACCES &&
               fb_surrender_errno == EACCES &&
               fb_setmode_errno == EACCES &&
               gfx_create_view_errno == EACCES);

    if (out_path && out_path[0] != '\0') {
        char tmp[256];
        snprintf(tmp, sizeof(tmp), "%s.tmp", out_path);
        FILE *fp = fopen(tmp, "w");
        if (fp) {
            fprintf(fp,
                    "fb_mmap_errno=%d\n"
                    "fb_surrender_errno=%d\n"
                    "fb_setmode_errno=%d\n"
                    "gfx_create_view_errno=%d\n"
                    "all_eacces=%d\n",
                    fb_mmap_errno,
                    fb_surrender_errno,
                    fb_setmode_errno,
                    gfx_create_view_errno,
                    ok ? 1 : 0);
            fclose(fp);
            rename(tmp, out_path);
        }
    }

    return ok ? 0 : 1;
}

static void on_configure(wm_surface_t *surface, const wm_evt_configure_t *ev, void *user_data)
{
    demo_app_t *app = (demo_app_t *)user_data;
    if (!app || !surface || !ev) {
        return;
    }
    app->configure_count++;
    wm_surface_ack_configure(surface, ev->serial);
    if (ev->width > 0 && ev->height > 0 &&
        (ev->width != wm_surface_get_width(surface) ||
         ev->height != wm_surface_get_height(surface))) {
        if (wm_surface_resize(surface, ev->width, ev->height) == 0) {
            app->cur_w = ev->width;
            app->cur_h = ev->height;
        }
    } else {
        app->cur_w = wm_surface_get_width(surface);
        app->cur_h = wm_surface_get_height(surface);
    }
    app->needs_redraw = true;
    app->probe_dirty = true;
}

static void on_key(wm_surface_t *surface, const wm_evt_key_t *ev, void *user_data)
{
    demo_app_t *app = (demo_app_t *)user_data;
    if (!app || !surface || !ev) {
        return;
    }
    app->key_count++;
    app->last_key = ev->codepoint ? ev->codepoint : ev->physical_key;
    app->probe_dirty = true;

    if (app->grab_on_key && ev->action == WM_KEY_DOWN) {
        if (ev->codepoint == 'g') {
            wm_surface_request_grab(surface, WM_GRAB_POINTER | WM_GRAB_KEYBOARD, 0);
        } else if (ev->codepoint == 'u') {
            wm_surface_request_grab(surface, 0, 0);
        }
    }
}

static void on_pointer(wm_surface_t *surface, const wm_evt_pointer_t *ev, void *user_data)
{
    (void)surface;
    demo_app_t *app = (demo_app_t *)user_data;
    if (!app) {
        return;
    }
    app->pointer_count++;
    if (ev && ev->kind == WM_POINTER_BUTTON) {
        app->buttons_count++;
    }
    app->probe_dirty = true;
}

static void on_error(wm_client_t *client, uint32_t object_id,
                     const wm_evt_error_t *ev, void *user_data)
{
    (void)client;
    (void)object_id;
    (void)ev;
    demo_app_t *app = (demo_app_t *)user_data;
    if (app) {
        app->error_seen = true;
        app->should_quit = true;
        app->probe_dirty = true;
    }
}

static void on_focus(wm_surface_t *surface, const wm_evt_focus_t *ev, void *user_data)
{
    (void)surface;
    demo_app_t *app = (demo_app_t *)user_data;
    if (!app || !ev) {
        return;
    }
    app->focus_count++;
    app->focused = ev->focused ? 1u : 0u;
    app->probe_dirty = true;
}

static void on_grab_state(wm_surface_t *surface, const wm_evt_grab_state_t *ev, void *user_data)
{
    (void)surface;
    demo_app_t *app = (demo_app_t *)user_data;
    if (!app || !ev) {
        return;
    }
    app->grab_state_count++;
    app->grab_mask = (ev->active ? ev->grab_mask : 0u);
    app->probe_dirty = true;
}

static void on_close(wm_surface_t *surface, void *user_data)
{
    (void)surface;
    demo_app_t *app = (demo_app_t *)user_data;
    if (!app) {
        return;
    }
    app->close_count++;
    app->should_quit = true;
    app->probe_dirty = true;
}

static void on_disconnect(wm_client_t *client, int err, void *user_data)
{
    (void)client;
    (void)err;
    demo_app_t *app = (demo_app_t *)user_data;
    if (app) {
        app->should_quit = true;
    }
}

static void draw_and_commit(demo_app_t *app)
{
    wm_buffer_t buf;
    if (wm_surface_acquire_buffer(app->surface, &buf) != 0) {
        return;
    }
    uint32_t stride_px = buf.stride / 4u;
    for (uint32_t y = 0; y < buf.height; ++y) {
        uint32_t *row = buf.pixels + y * stride_px;
        for (uint32_t x = 0; x < buf.width; ++x) {
            bool border = (x < 2 || y < 2 || x + 2 >= buf.width || y + 2 >= buf.height);
            bool diag = (x == y && x < buf.width && y < buf.height);
            if (border) {
                row[x] = 0x00FFFFFFu;
            } else if (diag) {
                row[x] = 0x00FFD54Fu;
            } else {
                row[x] = app->color;
            }
        }
    }
    wm_rect_t r = { 0, 0, (int32_t)buf.width, (int32_t)buf.height };
    wm_surface_damage(app->surface, &r, 1);
    wm_surface_commit(app->surface, &buf);
    app->needs_redraw = false;
}

int main(int argc, char **argv)
{
    const char *sock_path = getenv("WM_SOCKET");
    const char *title = "WM Demo";
    const char *probe_path = NULL;
    const char *bypass_out = NULL;
    uint32_t color = 0x003478F6u;
    uint32_t width = 280;
    uint32_t height = 180;
    bool grab_on_key = false;
    bool use_layer = false;
    uint32_t layer = WM_LAYER_NORMAL;
    uint32_t exclusive_zone = 0;
    bool viewer_check = false;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--socket") == 0 && i + 1 < argc) {
            sock_path = argv[++i];
        } else if (strcmp(argv[i], "--title") == 0 && i + 1 < argc) {
            title = argv[++i];
        } else if (strcmp(argv[i], "--color") == 0 && i + 1 < argc) {
            color = (uint32_t)strtoul(argv[++i], NULL, 0) & 0x00FFFFFFu;
        } else if (strcmp(argv[i], "--width") == 0 && i + 1 < argc) {
            width = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--height") == 0 && i + 1 < argc) {
            height = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--layer") == 0 && i + 1 < argc) {
            const char *lname = argv[++i];
            if (strcmp(lname, "top") == 0) {
                use_layer = true;
                layer = WM_LAYER_TOP;
            } else if (strcmp(lname, "overlay") == 0) {
                use_layer = true;
                layer = WM_LAYER_OVERLAY;
            } else {
                fprintf(stderr, "wm_demo: invalid --layer '%s'\n", lname);
                return 1;
            }
        } else if (strcmp(argv[i], "--exclusive-zone") == 0 && i + 1 < argc) {
            const char *zstr = argv[++i];
            char *endp = NULL;
            errno = 0;
            unsigned long zv = strtoul(zstr, &endp, 10);
            if (errno != 0 || zstr[0] == '\0' || !endp || *endp != '\0' ||
                zv > UINT32_MAX) {
                fprintf(stderr, "wm_demo: invalid --exclusive-zone '%s'\n", zstr);
                return 1;
            }
            exclusive_zone = (uint32_t)zv;
        } else if (strcmp(argv[i], "--viewer-check") == 0) {
            viewer_check = true;
        } else if (strcmp(argv[i], "--grab-on-key") == 0) {
            grab_on_key = true;
        } else if (strcmp(argv[i], "--probe") == 0 && i + 1 < argc) {
            probe_path = argv[++i];
        } else if (strcmp(argv[i], "--probe-bypass") == 0 && i + 1 < argc) {
            bypass_out = argv[++i];
        }
    }

    if (bypass_out) {
        return run_probe_bypass(bypass_out);
    }

    if (!sock_path || sock_path[0] == '\0') {
        sock_path = WM_DEFAULT_SOCKET_PATH;
    }

    signal(SIGPIPE, SIG_IGN);
    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);

    demo_app_t app;
    memset(&app, 0, sizeof(app));
    app.color = color;
    app.grab_on_key = grab_on_key;
    app.probe_path = probe_path;
    app.cur_w = width;
    app.cur_h = height;
    app.needs_redraw = true;

    wm_callbacks_t cbs;
    memset(&cbs, 0, sizeof(cbs));
    cbs.on_configure = on_configure;
    cbs.on_key = on_key;
    cbs.on_pointer = on_pointer;
    cbs.on_focus = on_focus;
    cbs.on_grab_state = on_grab_state;
    cbs.on_close = on_close;
    cbs.on_error = on_error;
    cbs.on_disconnect = on_disconnect;

    app.client = wm_connect(sock_path, &cbs, &app);
    if (!app.client) {
        fprintf(stderr, "wm_demo: wm_connect(%s) failed: %s\n", sock_path, strerror(errno));
        return 1;
    }

    if (viewer_check) {
        if (wm_client_has_capability(app.client, WM_CAP_LAYERS)) {
            fprintf(stderr, "wm_demo: viewer unexpectedly advertised WM_CAP_LAYERS\n");
            wm_disconnect(app.client);
            return 1;
        }
        errno = 0;
        if (wm_surface_create_layer(app.client, 16u, 16u, 0u,
                                    WM_LAYER_OVERLAY, 0u, "Check") != NULL ||
            errno != ENOTSUP) {
            fprintf(stderr, "wm_demo: expected ENOTSUP from wm_surface_create_layer (errno=%d)\n", errno);
            wm_disconnect(app.client);
            return 1;
        }
        app.viewer_check_ok = 1u;
    }

    if (use_layer) {
        uint32_t lw = width;
        if (layer == WM_LAYER_TOP) {
            wm_screen_info_t info;
            if (wm_client_get_screen_info(app.client, &info) != 0 || info.width == 0u) {
                fprintf(stderr, "wm_demo: failed to get screen info for TOP layer\n");
                wm_disconnect(app.client);
                return 1;
            }
            lw = info.width;
        }
        app.cur_w = lw;
        app.cur_h = height;
        app.surface = wm_surface_create_layer(app.client, lw, height,
                                              0u, layer, exclusive_zone, title);
        if (!app.surface) {
            fprintf(stderr, "wm_demo: wm_surface_create_layer failed: %s\n", strerror(errno));
            wm_disconnect(app.client);
            return 1;
        }
        if (wm_client_roundtrip(app.client, 5000) != 0 || app.error_seen) {
            fprintf(stderr, "wm_demo: layer surface creation rejected\n");
            wm_surface_destroy(app.surface);
            wm_disconnect(app.client);
            return 1;
        }
    } else {
        app.surface = wm_surface_create(app.client, width, height,
                                        WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE,
                                        title);
        if (!app.surface) {
            fprintf(stderr, "wm_demo: wm_surface_create failed: %s\n", strerror(errno));
            wm_disconnect(app.client);
            return 1;
        }
    }

    draw_and_commit(&app);
    wm_client_flush(app.client);
    write_probe(&app);

    while (!g_stop && !app.should_quit && wm_client_is_connected(app.client)) {
        struct pollfd pfd;
        pfd.fd = wm_client_get_fd(app.client);
        pfd.events = POLLIN | (wm_client_has_pending_tx(app.client) ? POLLOUT : 0);
        pfd.revents = 0;

        int ready = poll(&pfd, 1, 20);
        if (ready < 0 && errno != EINTR) {
            break;
        }
        if (ready > 0) {
            if (pfd.revents & (POLLIN | POLLERR | POLLHUP)) {
                wm_client_dispatch(app.client);
            }
            if (pfd.revents & POLLOUT) {
                wm_client_flush(app.client);
            }
        }
        if (app.needs_redraw) {
            draw_and_commit(&app);
        }
        if (wm_client_has_pending_tx(app.client)) {
            wm_client_flush(app.client);
        }
        if (app.probe_dirty) {
            write_probe(&app);
            app.probe_dirty = false;
        }
    }

    write_probe(&app);
    wm_surface_destroy(app.surface);
    wm_disconnect(app.client);
    return app.error_seen ? 1 : 0;
}
