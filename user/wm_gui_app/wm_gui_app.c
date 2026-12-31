#include <errno.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <ui/ui.h>
#include <ui/widgets.h>
#include <ui/wm_bridge.h>
#include <wm/wm.h>

static volatile int g_stop = 0;

static void on_sig(int sig)
{
    (void)sig;
    g_stop = 1;
}

typedef struct {
    ui_wm_app_t *wm_app;
    ui_ctx_t    *ctx;
    const char  *probe_path;
    uint32_t     clicks;
    uint32_t     keys;
    uint32_t     last_w;
    uint32_t     last_h;
    bool         probe_dirty;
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

static void on_build_frame(ui_ctx_t *ctx, void *user_data)
{
    gui_app_t *app = (gui_app_t *)user_data;
    if (!app || !ctx) return;

    uint32_t kcnt = ui_frame_key_count(ctx);
    for (uint32_t i = 0u; i < kcnt; ++i) {
        const ui_key_event_t *ev = ui_frame_key_at(ctx, i);
        if (ev && ev->action == UI_KEY_ACTION_DOWN) {
            app->keys++;
            app->probe_dirty = true;
        }
    }

    int32_t vw = 0, vh = 0;
    ui_get_viewport(ctx, &vw, &vh);
    if ((uint32_t)vw != app->last_w || (uint32_t)vh != app->last_h) {
        app->last_w = (uint32_t)vw;
        app->last_h = (uint32_t)vh;
        app->probe_dirty = true;
    }

    const ui_color_scheme_t *cs = ui_get_theme(ctx);

    ui_style_t root_st;
    memset(&root_st, 0, sizeof(root_st));
    root_st.dir = UI_DIR_COLUMN;
    root_st.w = UI_SIZE_GROW(1);
    root_st.h = UI_SIZE_GROW(1);
    root_st.padding = UI_EDGES_ALL(UI_SPACE_6);
    root_st.gap_dp = UI_SPACE_4;
    root_st.bg_argb = cs->surface;

    UI_COLUMN(ctx, "app_root", root_st) {
        if (ui_query_interact(ctx, "action").clicked) {
            app->clicks++;
            app->probe_dirty = true;
        }

        ui_text_style_t ts;
        memset(&ts, 0, sizeof(ts));
        ts.family = GFX_FONT_FAMILY_SANS;
        ts.size_dp = UI_TEXT_TITLE;
        ts.color_argb = cs->on_surface;

        ui_text(ctx, "app_heading", "OS01 libui Window", ts);

        char buf[64];
        snprintf(buf, sizeof(buf), "Clicks: %u", (unsigned)app->clicks);
        ui_text_style_t body;
        memset(&body, 0, sizeof(body));
        body.family = GFX_FONT_FAMILY_SANS;
        body.size_dp = UI_TEXT_BODY;
        body.color_argb = cs->on_surface_variant;
        ui_text(ctx, "app_clicks", buf, body);

        (void)ui_button(ctx, "action", "Action", GFX_ICON_COUNT, UI_BTN_FILLED, true);
    }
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

    gui_app_t app;
    memset(&app, 0, sizeof(app));
    app.probe_path = probe_path;

    ui_wm_app_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.title = title;
    cfg.width = width;
    cfg.height = height;
    cfg.flags = WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE;
    cfg.socket_path = sock_path;
    cfg.extra_fd = -1;

    app.wm_app = ui_wm_app_create(&cfg);
    if (!app.wm_app) {
        fprintf(stderr, "wm_gui_app: failed to connect to WM: %s\n",
                errno ? strerror(errno) : "unknown");
        return 1;
    }
    app.ctx = ui_wm_app_ctx(app.wm_app);

    int32_t vw = 0, vh = 0;
    ui_get_viewport(app.ctx, &vw, &vh);
    app.last_w = (uint32_t)vw;
    app.last_h = (uint32_t)vh;
    write_probe(&app);

    int rc = 0;
    while (!g_stop) {
        int step = ui_wm_app_step_once(app.wm_app, 20, on_build_frame, &app);
        if (step < 0) {
            rc = 1;
            break;
        }
        if (step == 0) {
            break;
        }
        if (app.probe_dirty) {
            write_probe(&app);
            app.probe_dirty = false;
        }
    }

    write_probe(&app);
    ui_wm_app_destroy(app.wm_app);
    return rc;
}
