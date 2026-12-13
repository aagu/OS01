#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <gui/gui_event.h>
#include <gui/gui_focus.h>
#include <gui/gui_input.h>
#include <gui/gui_layout.h>
#include <gui/gui_platform.h>
#include <gui/gui_widget.h>
#include <wm/wm_proto.h>

static volatile int g_stop = 0;

static void on_sig(int sig)
{
    (void)sig;
    g_stop = 1;
}

typedef struct {
    gui_platform_t *platform;
    gui_widget_t label;
    const char *probe_path;
    uint32_t clicks;
    uint32_t keys;
    uint32_t last_w;
    uint32_t last_h;
    bool probe_dirty;
} gui_app_t;

static void write_probe(const gui_app_t *app)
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
            "clicks=%u\n"
            "keys=%u\n"
            "width=%u\n"
            "height=%u\n",
            app->clicks,
            app->keys,
            app->last_w,
            app->last_h);
    fclose(fp);
    rename(tmp, app->probe_path);
}

static void on_button_activate(const gui_event_t *event, void *userdata)
{
    (void)event;
    gui_app_t *app = (gui_app_t *)userdata;
    if (!app) {
        return;
    }
    app->clicks++;
    char buf[64];
    snprintf(buf, sizeof(buf), "Clicks: %u", app->clicks);
    gui_widget_set_text(app->platform, app->label, buf);
    app->probe_dirty = true;
}

static bool on_native_key(const gui_key_event_t *event, void *userdata)
{
    gui_app_t *app = (gui_app_t *)userdata;
    if (!app || !event) {
        return false;
    }
    if (event->action == GUI_KEY_DOWN) {
        app->keys++;
        app->probe_dirty = true;
    }
    return false;
}

int main(int argc, char **argv)
{
    const char *sock_path = getenv("WM_SOCKET");
    const char *title = "WM GUI App";
    const char *probe_path = NULL;
    uint32_t width = 300;
    uint32_t height = 200;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--socket") == 0 && i + 1 < argc) {
            sock_path = argv[++i];
        } else if (strcmp(argv[i], "--title") == 0 && i + 1 < argc) {
            title = argv[++i];
        } else if (strcmp(argv[i], "--width") == 0 && i + 1 < argc) {
            width = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--height") == 0 && i + 1 < argc) {
            height = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--probe") == 0 && i + 1 < argc) {
            probe_path = argv[++i];
        }
    }

    if (!sock_path || sock_path[0] == '\0') {
        sock_path = WM_DEFAULT_SOCKET_PATH;
    }

    signal(SIGPIPE, SIG_IGN);
    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);

    gui_config_t pcfg = {
        .mode = GUI_MODE_WINDOWED,
        .width = width,
        .height = height,
        .buffer_lines = 0,
        .window_title = title,
        .wm_socket_path = sock_path,
        .window_flags = WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE,
    };

    gui_platform_t *platform = gui_platform_create(&pcfg);
    if (!platform) {
        fprintf(stderr, "wm_gui_app: gui_platform_create failed: %s\n", strerror(errno));
        return 1;
    }

    gui_input_config_t icfg = {
        .mode = GUI_INPUT_WINDOWED,
        .require_mouse = false,
    };
    gui_input_t *input = gui_input_create(platform, &icfg);
    if (!input) {
        fprintf(stderr, "wm_gui_app: gui_input_create failed: %s\n", strerror(errno));
        gui_platform_destroy(platform);
        return 1;
    }

    gui_app_t app;
    memset(&app, 0, sizeof(app));
    app.platform = platform;
    app.probe_path = probe_path;
    app.last_w = gui_platform_get_width(platform);
    app.last_h = gui_platform_get_height(platform);

    gui_widget_t root = GUI_WIDGET_NONE;
    gui_widget_t btn = GUI_WIDGET_NONE;
    gui_widget_t btn_lbl = GUI_WIDGET_NONE;
    if (gui_widget_create(platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root) != 0 ||
        gui_widget_create(platform, root, GUI_WIDGET_LABEL, &app.label) != 0 ||
        gui_widget_create(platform, root, GUI_WIDGET_BUTTON, &btn) != 0 ||
        gui_widget_create(platform, btn, GUI_WIDGET_LABEL, &btn_lbl) != 0) {
        fprintf(stderr, "wm_gui_app: widget creation failed\n");
        gui_input_destroy(input);
        gui_platform_destroy(platform);
        return 1;
    }

    gui_widget_set_text(platform, app.label, "OS01 libgui Window");
    gui_widget_set_text(platform, btn_lbl, "Action");

    gui_geometry_t lbl_geom = { 24, 24, GUI_SIZE_PX(220), GUI_SIZE_PX(32) };
    gui_widget_set_geometry(platform, app.label, &lbl_geom);
    gui_geometry_t btn_geom = { 24, 72, GUI_SIZE_PX(140), GUI_SIZE_PX(40) };
    gui_widget_set_geometry(platform, btn, &btn_geom);

    gui_widget_set_event_handler(platform, btn, on_button_activate, &app);
    gui_focus_register(input, btn, GUI_FOCUS_CLICK);
    gui_input_set_key_handler(input, on_native_key, &app);

    write_probe(&app);

    int rc = 0;
    struct pollfd fds[2];
    while (!g_stop) {
        int want = gui_input_get_pollfds(input, fds);
        if (want > 0) {
            int ready = poll(fds, (nfds_t)want, 20);
            if (ready > 0) {
                gui_input_dispatch(input, fds, (size_t)want);
            } else if (ready < 0 && errno != EINTR) {
                rc = 1;
                break;
            }
        }

        uint32_t next_delay = 0;
        gui_status_t st = gui_platform_step(platform, &next_delay);
        if (st == GUI_STATUS_EAGAIN) {
            continue;
        }
        if (st == GUI_STATUS_CLOSED) {
            rc = 0;
            break;
        }
        if (st != GUI_STATUS_OK) {
            rc = 1;
            break;
        }

        uint32_t cw = gui_platform_get_width(platform);
        uint32_t ch = gui_platform_get_height(platform);
        if (cw != app.last_w || ch != app.last_h) {
            app.last_w = cw;
            app.last_h = ch;
            app.probe_dirty = true;
        }
        if (app.probe_dirty) {
            write_probe(&app);
            app.probe_dirty = false;
        }
    }

    write_probe(&app);
    gui_input_destroy(input);
    gui_platform_destroy(platform);
    return rc;
}
