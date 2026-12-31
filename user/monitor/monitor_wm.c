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
    ui_wm_app_t            *wm_app;
    ui_ctx_t               *ctx;
    const char             *probe_path;
    uint32_t                width;
    uint32_t                height;
    unsigned                rounds;
    uint32_t                ncpu;
    uint32_t                nproc;
    monitor_wm_theme_t      theme;
    monitor_wm_tab_t        active_tab;
    uint32_t                instance;
    bool                    quit_requested;
    bool                    probe_dirty;
    int                     max_samples;
    struct monitor_model   *model;
    struct monitor_sample  *sample;
    char                    cpu_summary[96];
    char                    mem_summary[96];
    char                    therm_summary[96];
    char                    cpu_rows[MONITOR_WM_MAX_CPU_LABELS][64];
    char                    cpu_more[64];
    char                    proc_rows[MONITOR_WM_MAX_PROC_ROWS][96];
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
                       (unsigned)app->ncpu,
                       (unsigned)app->nproc,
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

static void refresh_content(monitor_wm_app_t *app, const struct monitor_model *model)
{
    if (!app || !model) return;

    monitor_wm_fmt_cpu_summary(model, app->cpu_summary, sizeof(app->cpu_summary));
    monitor_wm_fmt_mem_summary(model, app->mem_summary, sizeof(app->mem_summary));
    monitor_wm_fmt_thermal_summary(model, app->therm_summary, sizeof(app->therm_summary));

    for (uint32_t i = 0u; i < MONITOR_WM_MAX_CPU_LABELS; ++i) {
        if (i < model->ncpu_rows) {
            monitor_wm_fmt_cpu_row(&model->cpu_rows[i], app->cpu_rows[i],
                                   sizeof(app->cpu_rows[i]));
        } else {
            app->cpu_rows[i][0] = '\0';
        }
    }

    monitor_wm_fmt_cpu_overflow(model->ncpu_rows, app->cpu_more, sizeof(app->cpu_more));

    for (uint32_t i = 0u; i < MONITOR_WM_MAX_PROC_ROWS; ++i) {
        if (i < model->nproc_rows && model->proc_rows) {
            monitor_wm_fmt_proc_row(&model->proc_rows[i], app->proc_rows[i],
                                    sizeof(app->proc_rows[i]));
        } else {
            app->proc_rows[i][0] = '\0';
        }
    }

    app->ncpu = model->ncpu_rows;
    app->nproc = model->nproc_rows;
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
            monitor_wm_theme_resolve(app->theme.seed, app->theme.dark ? 0 : 1, &app->theme);
            ui_set_theme(ctx, (ui_seed_t)app->theme.seed, app->theme.dark != 0);
            app->probe_dirty = true;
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

static void build_content(ui_ctx_t *ctx, monitor_wm_app_t *app,
                          const ui_color_scheme_t *cs,
                          bool show_summary, bool show_cores, bool show_procs)
{
    ui_style_t sv_st;
    memset(&sv_st, 0, sizeof(sv_st));
    sv_st.dir = UI_DIR_COLUMN;
    sv_st.w = UI_SIZE_GROW(1);
    sv_st.h = UI_SIZE_GROW(1);
    sv_st.gap_dp = 2;

    UI_SCROLL_VIEW(ctx, "mon_scroll", sv_st) {
        if (show_summary) {
            ui_text(ctx, "sum_cpu", app->cpu_summary,
                    text_style(UI_TEXT_BODY, cs->on_surface, false));
            ui_text(ctx, "sum_mem", app->mem_summary,
                    text_style(UI_TEXT_BODY, cs->on_surface, false));
            ui_text(ctx, "sum_therm", app->therm_summary,
                    text_style(UI_TEXT_BODY, cs->on_surface_variant, false));
        }

        if (show_cores) {
            ui_style_t row_st;
            memset(&row_st, 0, sizeof(row_st));
            row_st.dir = UI_DIR_ROW;
            row_st.w = UI_SIZE_GROW(1);
            row_st.h = UI_SIZE_FIT();
            row_st.gap_dp = UI_SPACE_2;

            ui_style_t cell_st;
            memset(&cell_st, 0, sizeof(cell_st));
            cell_st.w = UI_SIZE_GROW(1);
            cell_st.h = UI_SIZE_FIT();

            for (uint32_t row = 0u; row < MONITOR_WM_MAX_CPU_LABELS / 2u; ++row) {
                uint32_t a = row * 2u;
                uint32_t b = a + 1u;
                if (app->cpu_rows[a][0] == '\0' && app->cpu_rows[b][0] == '\0') break;
                UI_ID_INDEX(ctx, (uint64_t)row) {
                    UI_ROW(ctx, "cpu_row", row_st) {
                        UI_BOX(ctx, "cpu_l", cell_st) {
                            if (app->cpu_rows[a][0] != '\0') {
                                ui_text(ctx, "cpu_t", app->cpu_rows[a],
                                        text_style(UI_TEXT_LABEL, cs->on_surface, true));
                            }
                        }
                        UI_BOX(ctx, "cpu_r", cell_st) {
                            if (app->cpu_rows[b][0] != '\0') {
                                ui_text(ctx, "cpu_t", app->cpu_rows[b],
                                        text_style(UI_TEXT_LABEL, cs->on_surface, true));
                            }
                        }
                    }
                }
            }
            if (app->cpu_more[0] != '\0') {
                ui_text(ctx, "cpu_more", app->cpu_more,
                        text_style(UI_TEXT_LABEL, cs->on_surface_variant, true));
            }
        }

        if (show_procs) {
            ui_text(ctx, "proc_hdr", "  PID  S    CPU%     RSS  NAME",
                    text_style(UI_TEXT_LABEL, cs->on_surface_variant, true));
            for (uint32_t i = 0u; i < MONITOR_WM_MAX_PROC_ROWS; ++i) {
                if (app->proc_rows[i][0] == '\0') break;
                UI_ID_INDEX(ctx, (uint64_t)i) {
                    ui_text(ctx, "proc_row", app->proc_rows[i],
                            text_style(UI_TEXT_LABEL, cs->on_surface, true));
                }
            }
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

    const ui_color_scheme_t *cs = ui_get_theme(ctx);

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

        char hint[64];
        snprintf(hint, sizeof(hint), "Theme: %s | [1/2/3/Tab] View | [t] Theme | [q] Quit",
                 app->theme.dark ? "Dark" : "Light");
        ui_text(ctx, "mon_hint", hint,
                text_style(UI_TEXT_LABEL, cs->on_surface_variant, false));

        bool show_summary = (app->active_tab == MONITOR_WM_TAB_OVERVIEW ||
                             app->active_tab == MONITOR_WM_TAB_CPU);
        bool show_procs = (app->active_tab == MONITOR_WM_TAB_OVERVIEW ||
                           app->active_tab == MONITOR_WM_TAB_PROCS);
        build_content(ctx, app, cs, show_summary, show_summary, show_procs);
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
    app->sample = sample;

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
        fprintf(stderr, "monitor: failed to create window (%s)\n",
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
    refresh_content(app, model);
    app->rounds = 1u;
    ui_wm_app_mark_dirty(app->wm_app);

    int step = ui_wm_app_step_once(app->wm_app, 0, on_build_frame, app);
    if (step < 0) goto cleanup;
    write_probe(app);
    app->probe_dirty = false;

    uint64_t deadline = mono_now_ns() + MONITOR_WM_PERIOD_NS;
    while (!g_wm_exit && !app->quit_requested) {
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
        if (step <= 0) break;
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
            refresh_content(app, model);
            app->rounds++;
            write_probe(app);
            app->probe_dirty = false;

            deadline += MONITOR_WM_PERIOD_NS;
            uint64_t after = mono_now_ns();
            while (after >= deadline) {
                deadline += MONITOR_WM_PERIOD_NS;
            }
            ui_wm_app_mark_dirty(app->wm_app);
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
