#include "monitor_wm.h"
#include "monitor_wm_fmt.h"
#include "monitor_wm_theme.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <ui/canvas.h>
#include <ui/ui.h>
#include <ui/widgets.h>
#include <ui/wm_bridge.h>
#include <wm/wm.h>

#include <monitor/collect.h>
#include <monitor/model.h>

#define MONITOR_WM_PERIOD_NS      1000000000ULL
#define MONITOR_WM_DEFAULT_W      640u
#define MONITOR_WM_DEFAULT_H      460u

static volatile int g_wm_exit = 0;

static void monitor_wm_on_sig(int sig)
{
    (void)sig;
    g_wm_exit = 1;
}

static uint64_t mono_now_ns(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0ULL;
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

typedef struct {
    const struct monitor_history *history;
    uint32_t color;
} history_chart_t;

typedef struct {
    history_chart_t         cpu_chart;
    history_chart_t         mem_chart;
    ui_wm_app_t            *wm_app;
    ui_ctx_t               *ctx;
    const char             *probe_path;
    uint32_t                width;
    uint32_t                height;
    unsigned                rounds;
    monitor_wm_theme_t      theme;
    monitor_wm_tab_t        active_tab;
    uint32_t                instance;
    bool                    quit_requested;
    bool                    probe_dirty;
    int                     max_samples;
    struct monitor_model   *model;
} monitor_wm_app_t;

static void write_probe(const monitor_wm_app_t *app)
{
    if (!app || !app->probe_path || app->probe_path[0] == '\0') return;
    char tmp[320];
    int n = snprintf(tmp, sizeof(tmp), "%s.tmp", app->probe_path);
    if (n <= 0 || (size_t)n >= sizeof(tmp)) return;

    char buf[256];
    int len = snprintf(buf, sizeof(buf),
                       "ready=1\n"
                       "rounds=%u\n"
                       "ncpu=%u\n"
                       "nproc=%u\n"
                       "width=%u\n"
                       "height=%u\n"
                       "seed=%s\n"
                       "dark=%d\n"
                       "tab=%s\n"
                       "instance=%u\n",
                       app->rounds,
                       (unsigned)app->model->ncpu_rows,
                       (unsigned)app->model->nproc_rows,
                       (unsigned)app->width,
                       (unsigned)app->height,
                       monitor_wm_theme_seed_name(app->theme.seed),
                       app->theme.dark ? 1 : 0,
                       monitor_wm_tab_name(app->active_tab),
                       (unsigned)app->instance);
    if (len <= 0 || (size_t)len >= sizeof(buf)) return;

    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return;
    size_t off = 0u;
    while (off < (size_t)len) {
        ssize_t w = write(fd, buf + off, (size_t)len - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            close(fd);
            unlink(tmp);
            return;
        }
        off += (size_t)w;
    }
    close(fd);
    if (rename(tmp, app->probe_path) != 0) {
        unlink(tmp);
    }
}

static void handle_keys(monitor_wm_app_t *app, ui_ctx_t *ctx)
{
    uint32_t kcnt = ui_frame_key_count(ctx);
    for (uint32_t i = 0u; i < kcnt; ++i) {
        const ui_key_event_t *ev = ui_frame_key_at(ctx, i);
        if (!ev || ev->action != UI_KEY_ACTION_DOWN) continue;
        uint32_t cp = ev->codepoint;
        if (cp == 'q' || cp == 'Q') {
            app->quit_requested = true;
            ui_consume_frame_key(ctx, i);
        } else if (cp == '1') {
            if (app->active_tab != MONITOR_WM_TAB_OVERVIEW) {
                app->active_tab = MONITOR_WM_TAB_OVERVIEW;
                app->probe_dirty = true;
            }
            ui_consume_frame_key(ctx, i);
        } else if (cp == '2') {
            if (app->active_tab != MONITOR_WM_TAB_CPU) {
                app->active_tab = MONITOR_WM_TAB_CPU;
                app->probe_dirty = true;
            }
            ui_consume_frame_key(ctx, i);
        } else if (cp == '3') {
            if (app->active_tab != MONITOR_WM_TAB_PROCS) {
                app->active_tab = MONITOR_WM_TAB_PROCS;
                app->probe_dirty = true;
            }
            ui_consume_frame_key(ctx, i);
        } else if (cp == '\t' || ev->key == UI_KEY_TAB) {
            app->active_tab = (monitor_wm_tab_t)
                (((int)app->active_tab + 1) % (int)MONITOR_WM_TAB_COUNT);
            app->probe_dirty = true;
            ui_consume_frame_key(ctx, i);
        } else if (cp == 't' || cp == 'T') {
            ui_set_theme(ctx, ui_get_theme_seed(ctx), !ui_is_dark_theme(ctx));
            ui_consume_frame_key(ctx, i);
        }
    }
}

static ui_text_style_t text_style(int32_t size_dp, uint32_t color, bool mono)
{
    ui_text_style_t ts;
    memset(&ts, 0, sizeof(ts));
    ts.family = GFX_FONT_FAMILY_SANS;
    ts.size_dp = size_dp;
    ts.color_argb = color;
    ts.monospace = mono;
    return ts;
}

/* The newest sample is at the right edge. Missing samples leave gaps,
 * while a measured zero still draws a one-pixel baseline. */
static void draw_history(gfx_surface_t *surface, ui_rect_t bounds,
                         const ui_interact_t *interact, void *data)
{
    (void)interact;
    const history_chart_t *chart = data;
    const struct monitor_history *history = chart->history;
    if (bounds.w <= 0 || bounds.h <= 0) return;

    for (unsigned age = 0; age < history->count; ++age) {
        const struct monitor_hist_point *point = monitor_history_get(history, age);
        if (!point->valid) continue;
        int32_t right = bounds.w - (int32_t)age * bounds.w / MONITOR_MODEL_HISTORY;
        int32_t left = bounds.w - (int32_t)(age + 1) * bounds.w / MONITOR_MODEL_HISTORY;
        int32_t height = (int32_t)point->percent_10000 * bounds.h / 10000;
        if (height < 1) height = 1;
        int32_t width = right - left;
        if (width > 2) --width;
        gfx_m3_fill_rect(surface, bounds.x + left, bounds.y + bounds.h - height,
                         width, height, chart->color);
    }
}

static void history_card(ui_ctx_t *ctx, const char *id, const char *summary,
                         history_chart_t *history, unsigned rounds)
{
    const ui_color_scheme_t *cs = ui_get_theme(ctx);
    ui_style_t card = {
        .w = UI_SIZE_GROW(1), .h = UI_SIZE_FIT(), .padding = UI_EDGES_ALL(10),
        .gap_dp = 6, .radius_dp = 10, .bg_argb = cs->surface_container,
    };
    UI_COLUMN(ctx, id, card) {
        ui_text(ctx, "value", summary, text_style(UI_TEXT_TITLE, cs->on_surface, false));
        ui_style_t chart = {
            .w = UI_SIZE_GROW(1), .h = UI_SIZE_FIXED(54),
            .bg_argb = cs->surface_container_highest,
        };
        uint64_t version = ((uint64_t)rounds << 32) | history->color;
        ui_custom_canvas(ctx, "history", chart, draw_history, history, version);
    }
}

static void build_summary(ui_ctx_t *ctx, monitor_wm_app_t *app, bool compact)
{
    struct monitor_model *m = app->model;
    const ui_color_scheme_t *cs = ui_get_theme(ctx);
    char text[96];
    ui_style_t cards = {
        .dir = compact ? UI_DIR_COLUMN : UI_DIR_ROW,
        .w = UI_SIZE_GROW(1), .h = UI_SIZE_FIT(), .gap_dp = 8,
    };
    UI_BOX(ctx, "cards", cards) {
        monitor_wm_fmt_cpu_summary(m, text, sizeof(text));
        app->cpu_chart = (history_chart_t){ &m->total_history, cs->primary };
        history_card(ctx, "cpu", text, &app->cpu_chart, app->rounds);
        monitor_wm_fmt_mem_summary(m, text, sizeof(text));
        app->mem_chart = (history_chart_t){ &m->mem_history, cs->secondary };
        history_card(ctx, "memory", text, &app->mem_chart, app->rounds);
    }
    monitor_wm_fmt_thermal_summary(m, text, sizeof(text));
    ui_text(ctx, "status", text, text_style(UI_TEXT_BODY, cs->on_surface_variant, false));
}

static void build_cores(ui_ctx_t *ctx, const struct monitor_model *m)
{
    const ui_color_scheme_t *cs = ui_get_theme(ctx);
    ui_style_t row = {
        .w = UI_SIZE_GROW(1), .h = UI_SIZE_FIXED(28),
        .align = UI_ALIGN_CENTER, .gap_dp = 12,
    };
    ui_style_t track = {
        .w = UI_SIZE_GROW(1), .h = UI_SIZE_FIXED(8),
        .radius_dp = 4, .bg_argb = cs->surface_container_highest,
    };
    for (uint32_t i = 0; i < m->ncpu_rows; ++i) {
        const struct monitor_cpu_row *cpu = &m->cpu_rows[i];
        char label[64];
        monitor_wm_fmt_cpu_row(cpu, label, sizeof(label));
        UI_ID_INDEX(ctx, cpu->cpu_id) {
            UI_ROW(ctx, "core", row) {
                ui_text(ctx, "label", label, text_style(UI_TEXT_BODY, cs->on_surface, true));
                UI_BOX(ctx, "track", track) {
                    if (cpu->online && cpu->pct.valid) {
                        ui_rect(ctx, "fill", (ui_style_t){
                            .w = UI_SIZE_BPS(cpu->pct.percent_10000), .h = UI_SIZE_GROW(1),
                            .radius_dp = 4, .bg_argb = cs->primary,
                        });
                    }
                }
            }
        }
    }
}

static void process_row(ui_ctx_t *ctx, const struct monitor_process_row *proc, uint32_t index)
{
    const ui_color_scheme_t *cs = ui_get_theme(ctx);
    char label[96];
    monitor_wm_fmt_proc_row(proc, label, sizeof(label));
    ui_style_t row = {
        .w = UI_SIZE_GROW(1), .h = UI_SIZE_FIXED(24), .align = UI_ALIGN_CENTER,
        .bg_argb = index % 2 ? cs->surface_container : cs->surface,
    };
    UI_ROW(ctx, "process", row) {
        ui_text(ctx, "label", label, text_style(UI_TEXT_LABEL, cs->on_surface, true));
    }
}

static void build_processes(ui_ctx_t *ctx, const struct monitor_model *m, bool overview)
{
    const ui_color_scheme_t *cs = ui_get_theme(ctx);
    uint32_t count = m->nproc_rows;
    ui_text(ctx, "header", "  PID  S    CPU%     RSS  NAME",
            text_style(UI_TEXT_LABEL, cs->on_surface_variant, true));
    if (!count) {
        ui_text(ctx, "empty", "No processes", text_style(UI_TEXT_BODY, cs->on_surface_variant, false));
        return;
    }
    if (overview) {
        for (uint32_t i = 0; i < count && i < MONITOR_WM_MAX_PROC_ROWS; ++i) {
            UI_ID_INDEX(ctx, i) {
                process_row(ctx, &m->proc_rows[i], i);
            }
        }
    } else {
        ui_style_t list = { .w = UI_SIZE_GROW(1), .h = UI_SIZE_GROW(1) };
        UI_VIRTUAL_LIST(ctx, "processes", count, 24, list, i) {
            process_row(ctx, &m->proc_rows[i], i);
        }
    }
}

static void on_build_frame(ui_ctx_t *ctx, void *user_data)
{
    monitor_wm_app_t *app = (monitor_wm_app_t *)user_data;
    if (!app || !ctx) return;

    handle_keys(app, ctx);

    int32_t vw = 0, vh = 0;
    ui_get_viewport(ctx, &vw, &vh);
    if ((uint32_t)vw != app->width || (uint32_t)vh != app->height) {
        app->width = (uint32_t)vw;
        app->height = (uint32_t)vh;
        app->probe_dirty = true;
    }

    if (app->theme.seed != (gfx_seed_t)ui_get_theme_seed(ctx) ||
        app->theme.dark != ui_is_dark_theme(ctx)) {
        monitor_wm_theme_resolve((gfx_seed_t)ui_get_theme_seed(ctx), ui_is_dark_theme(ctx),
                                 &app->theme);
        app->probe_dirty = true;
    }
    const ui_color_scheme_t *cs = ui_get_theme(ctx);
    bool compact = ui_px_to_dp(vw, ui_get_scale_pct(ctx)) < 540;

    ui_style_t root_st;
    memset(&root_st, 0, sizeof(root_st));
    root_st.dir = UI_DIR_COLUMN;
    root_st.w = UI_SIZE_GROW(1);
    root_st.h = UI_SIZE_GROW(1);
    root_st.padding = UI_EDGES_ALL(UI_SPACE_3);
    root_st.gap_dp = UI_SPACE_2;
    root_st.bg_argb = cs->surface;

    UI_COLUMN(ctx, "mon_root", root_st) {
        static const char *const labels[3] = { "Overview", "CPUs", "Procs" };
        int32_t sel = (int32_t)app->active_tab;
        if (ui_tabs(ctx, "mon_tabs", labels, MONITOR_WM_TAB_COUNT, &sel)) {
            app->active_tab = (monitor_wm_tab_t)sel;
            app->probe_dirty = true;
        }

        UI_ID_INDEX(ctx, app->active_tab) {
            if (app->active_tab == MONITOR_WM_TAB_PROCS) {
                build_processes(ctx, app->model, false);
            } else {
                ui_style_t scroll = {
                    .dir = UI_DIR_COLUMN, .w = UI_SIZE_GROW(1), .h = UI_SIZE_GROW(1),
                    .gap_dp = 2,
                };
                UI_SCROLL_VIEW(ctx, "summary", scroll) {
                    build_summary(ctx, app, compact);
                    if (app->active_tab == MONITOR_WM_TAB_CPU) {
                        build_cores(ctx, app->model);
                    } else {
                        build_processes(ctx, app->model, true);
                    }
                }
            }
        }
    }
}

int monitor_wm_run(const struct monitor_wm_config *cfg)
{
    int rc = 1;
    struct monitor_model *model = NULL;
    struct monitor_sample *sample = NULL;
    monitor_wm_app_t *app = NULL;

    const char *sock_path = (cfg && cfg->socket_path && cfg->socket_path[0])
        ? cfg->socket_path : getenv("WM_SOCKET");
    if (!sock_path || !sock_path[0]) sock_path = WM_DEFAULT_SOCKET_PATH;

    char title_buf[96];
    uint32_t instance = cfg ? cfg->instance : 0u;
    monitor_wm_format_title(cfg ? cfg->title : NULL, instance, title_buf, sizeof(title_buf));
    uint32_t init_w = (cfg && cfg->width >= 240u) ? cfg->width : MONITOR_WM_DEFAULT_W;
    uint32_t init_h = (cfg && cfg->height >= 200u) ? cfg->height : MONITOR_WM_DEFAULT_H;

    g_wm_exit = 0;
    signal(SIGPIPE, SIG_IGN);
    signal(SIGINT, monitor_wm_on_sig);
    signal(SIGTERM, monitor_wm_on_sig);

    model = (struct monitor_model *)calloc(1, sizeof(*model));
    sample = (struct monitor_sample *)calloc(1, sizeof(*sample));
    app = (monitor_wm_app_t *)calloc(1, sizeof(*app));
    if (!model || !sample || !app) goto cleanup;

    monitor_model_init(model);
    monitor_sample_init(sample);

    app->probe_path = cfg ? cfg->probe_path : NULL;
    app->instance = instance;
    app->max_samples = cfg ? cfg->samples : -1;
    app->active_tab = (cfg && (uint32_t)cfg->initial_tab < (uint32_t)MONITOR_WM_TAB_COUNT)
                      ? cfg->initial_tab : MONITOR_WM_TAB_OVERVIEW;
    app->model = model;

    monitor_wm_theme_resolve(cfg ? cfg->seed : GFX_SEED_SAGE,
                             (cfg && cfg->dark == 0) ? 0 : 1,
                             &app->theme);

    ui_wm_app_config_t wcfg;
    memset(&wcfg, 0, sizeof(wcfg));
    wcfg.title = title_buf;
    wcfg.width = init_w;
    wcfg.height = init_h;
    wcfg.flags = WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE;
    wcfg.socket_path = sock_path;
    wcfg.extra_fd = -1;

    app->wm_app = ui_wm_app_create(&wcfg);
    if (!app->wm_app) {
        fprintf(stderr, "pulse: failed to create window (%s)\n",
                errno ? strerror(errno) : "unknown");
        goto cleanup;
    }
    if (ui_wm_app_set_app_id(app->wm_app, "pulse") != 0 && errno != ENOTSUP) {
        fprintf(stderr, "pulse: failed to declare application id (%s)\n",
                errno ? strerror(errno) : "unknown");
        goto cleanup;
    }
    app->ctx = ui_wm_app_ctx(app->wm_app);
    ui_set_theme(app->ctx, (ui_seed_t)app->theme.seed, app->theme.dark != 0);

    int32_t vw = 0, vh = 0;
    ui_get_viewport(app->ctx, &vw, &vh);
    app->width = (uint32_t)vw;
    app->height = (uint32_t)vh;

    /* Take initial sample immediately so first frame has real counts. */
    (void)monitor_collect(sample);
    (void)monitor_model_update(model, sample);
    monitor_sample_destroy(sample);
    app->rounds = 1u;
    ui_wm_app_mark_dirty(app->wm_app);

    int step = ui_wm_app_step_once(app->wm_app, 0, on_build_frame, app);
    if (step < 0) goto cleanup;
    write_probe(app);
    app->probe_dirty = false;

    uint64_t deadline = mono_now_ns() + MONITOR_WM_PERIOD_NS;
    while (step > 0 && !g_wm_exit && !app->quit_requested) {
        if (app->max_samples >= 0 && app->rounds >= (unsigned)app->max_samples) {
            break;
        }

        uint64_t now = mono_now_ns();
        int timeout_ms = 50;
        if (now < deadline) {
            uint64_t rem_ms = (deadline - now + 999999ULL) / 1000000ULL;
            if (rem_ms < 50ULL) timeout_ms = (int)rem_ms;
        } else {
            timeout_ms = 0;
        }

        step = ui_wm_app_step_once(app->wm_app, timeout_ms, on_build_frame, app);
        if (step < 0) goto cleanup;
        if (step == 0) break;
        if (app->probe_dirty) {
            write_probe(app);
            app->probe_dirty = false;
        }
        if (g_wm_exit || app->quit_requested) break;

        now = mono_now_ns();
        if (now >= deadline) {
            (void)monitor_collect(sample);
            (void)monitor_model_update(model, sample);
            monitor_sample_destroy(sample);
            app->rounds++;
            deadline += MONITOR_WM_PERIOD_NS;
            uint64_t after = mono_now_ns();
            while (after >= deadline) {
                deadline += MONITOR_WM_PERIOD_NS;
            }
            ui_wm_app_mark_dirty(app->wm_app);
            step = ui_wm_app_step_once(app->wm_app, 0, on_build_frame, app);
            if (step < 0) goto cleanup;
            write_probe(app);
            app->probe_dirty = false;
        }
    }

    write_probe(app);
    rc = 0;

cleanup:
    if (app && app->wm_app) ui_wm_app_destroy(app->wm_app);
    if (sample) {
        monitor_sample_destroy(sample);
        free(sample);
    }
    if (model) {
        monitor_model_destroy(model);
        free(model);
    }
    free(app);
    return rc;
}
