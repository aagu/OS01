#include "monitor_wm.h"
#include "monitor_wm_fmt.h"
#include "monitor_wm_theme.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <gui/gui_event.h>
#include <gui/gui_input.h>
#include <gui/gui_layout.h>
#include <gui/gui_platform.h>
#include <gui/gui_widget.h>
#include <wm/wm_proto.h>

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
    gui_platform_t *platform;
    gui_widget_t    root;
    gui_widget_t    lbl_tabs;
    gui_widget_t    lbl_cpu;
    gui_widget_t    lbl_mem;
    gui_widget_t    lbl_therm;
    gui_widget_t    lbl_cores[MONITOR_WM_MAX_CPU_LABELS];
    gui_widget_t    lbl_more;
    gui_widget_t    lbl_proc_hdr;
    gui_widget_t    lbl_procs[MONITOR_WM_MAX_PROC_ROWS];
    gui_widget_t    lbl_footer;
    const char     *probe_path;
    uint32_t        width;
    uint32_t        height;
    unsigned        rounds;
    uint32_t        ncpu;
    uint32_t        nproc;
    monitor_wm_theme_t theme;
    monitor_wm_tab_t   active_tab;
    uint32_t           instance;
    bool               tab_dirty;
    bool               quit_requested;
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

static bool on_wm_key(const gui_key_event_t *event, void *userdata)
{
    monitor_wm_app_t *app = (monitor_wm_app_t *)userdata;
    if (!app || !event) return false;
    if (event->action == GUI_KEY_DOWN) {
        if (event->codepoint == 'q' || event->codepoint == 'Q') {
            app->quit_requested = true;
            return true;
        }
        if (event->codepoint == '1') {
            app->active_tab = MONITOR_WM_TAB_OVERVIEW;
            app->tab_dirty = true;
            return true;
        }
        if (event->codepoint == '2') {
            app->active_tab = MONITOR_WM_TAB_CPU;
            app->tab_dirty = true;
            return true;
        }
        if (event->codepoint == '3') {
            app->active_tab = MONITOR_WM_TAB_PROCS;
            app->tab_dirty = true;
            return true;
        }
        if (event->codepoint == '\t') {
            app->active_tab = (monitor_wm_tab_t)(((int)app->active_tab + 1) % (int)MONITOR_WM_TAB_COUNT);
            app->tab_dirty = true;
            return true;
        }
        if (event->codepoint == 't' || event->codepoint == 'T') {
            monitor_wm_theme_resolve(app->theme.seed, app->theme.dark ? 0 : 1, &app->theme);
            app->tab_dirty = true;
            return true;
        }
    }
    return false;
}

static void layout_widgets(monitor_wm_app_t *app, uint32_t w, uint32_t h)
{
    if (!app || !app->platform) return;
    app->width = w;
    app->height = h;

    int32_t pad = 12;
    int32_t inner_w = (w > 24u) ? (int32_t)(w - 24u) : 100;
    int32_t col_w = inner_w / 2;
    int32_t row_h = 18;
    int32_t y = pad;

    /* M3 Tab bar */
    gui_geometry_t g = { pad, y, GUI_SIZE_PX((uint32_t)inner_w), GUI_SIZE_PX((uint32_t)row_h) };
    gui_widget_set_geometry(app->platform, app->lbl_tabs, &g);
    y += row_h + 6;

    /* Summary bar: 3 labels */
    g.y = y;
    gui_widget_set_geometry(app->platform, app->lbl_cpu, &g);
    y += row_h + 2;

    g.y = y;
    gui_widget_set_geometry(app->platform, app->lbl_mem, &g);
    y += row_h + 2;

    g.y = y;
    gui_widget_set_geometry(app->platform, app->lbl_therm, &g);
    y += row_h + 8;

    /* Per-CPU grid: 2 columns x 8 rows = 16 core labels */
    for (uint32_t i = 0u; i < MONITOR_WM_MAX_CPU_LABELS; ++i) {
        int32_t col = (int32_t)(i & 1u);
        int32_t r   = (int32_t)(i >> 1);
        gui_geometry_t cg = {
            pad + col * col_w,
            y + r * row_h,
            GUI_SIZE_PX((uint32_t)(col_w > 8 ? col_w - 8 : col_w)),
            GUI_SIZE_PX((uint32_t)row_h),
        };
        gui_widget_set_geometry(app->platform, app->lbl_cores[i], &cg);
    }
    y += 8 * row_h + 2;

    /* Overflow summary label */
    g.y = y;
    gui_widget_set_geometry(app->platform, app->lbl_more, &g);
    y += row_h + 6;

    /* Process table header + 12 rows */
    g.y = y;
    gui_widget_set_geometry(app->platform, app->lbl_proc_hdr, &g);
    y += row_h + 2;

    for (uint32_t i = 0u; i < MONITOR_WM_MAX_PROC_ROWS; ++i) {
        g.y = y + (int32_t)i * row_h;
        gui_widget_set_geometry(app->platform, app->lbl_procs[i], &g);
    }

    int32_t footer_y = (h > (uint32_t)(row_h + pad))
        ? (int32_t)(h - (uint32_t)(row_h + pad))
        : (y + (int32_t)MONITOR_WM_MAX_PROC_ROWS * row_h + 4);
    g.y = footer_y;
    gui_widget_set_geometry(app->platform, app->lbl_footer, &g);
}

static void apply_tab_visibility(monitor_wm_app_t *app)
{
    if (!app || !app->platform) return;
    char tab_line[96];
    monitor_wm_fmt_tab_bar(app->active_tab, app->theme.dark != 0, tab_line, sizeof(tab_line));
    gui_widget_set_text(app->platform, app->lbl_tabs, tab_line);

    bool show_summary = (app->active_tab == MONITOR_WM_TAB_OVERVIEW || app->active_tab == MONITOR_WM_TAB_CPU);
    bool show_cores   = (app->active_tab == MONITOR_WM_TAB_OVERVIEW || app->active_tab == MONITOR_WM_TAB_CPU);
    bool show_procs   = (app->active_tab == MONITOR_WM_TAB_OVERVIEW || app->active_tab == MONITOR_WM_TAB_PROCS);

    gui_widget_set_visible(app->platform, app->lbl_cpu, show_summary);
    gui_widget_set_visible(app->platform, app->lbl_mem, show_summary);
    gui_widget_set_visible(app->platform, app->lbl_therm, show_summary);
    for (uint32_t i = 0u; i < MONITOR_WM_MAX_CPU_LABELS; ++i) {
        gui_widget_set_visible(app->platform, app->lbl_cores[i], show_cores);
    }
    gui_widget_set_visible(app->platform, app->lbl_more, show_cores);
    gui_widget_set_visible(app->platform, app->lbl_proc_hdr, show_procs);
    for (uint32_t i = 0u; i < MONITOR_WM_MAX_PROC_ROWS; ++i) {
        gui_widget_set_visible(app->platform, app->lbl_procs[i], show_procs);
    }
}

static void refresh_widgets(monitor_wm_app_t *app, const struct monitor_model *model)
{
    if (!app || !app->platform || !model) return;
    char line[96];
    apply_tab_visibility(app);

    monitor_wm_fmt_cpu_summary(model, line, sizeof(line));
    gui_widget_set_text(app->platform, app->lbl_cpu, line);

    monitor_wm_fmt_mem_summary(model, line, sizeof(line));
    gui_widget_set_text(app->platform, app->lbl_mem, line);

    monitor_wm_fmt_thermal_summary(model, line, sizeof(line));
    gui_widget_set_text(app->platform, app->lbl_therm, line);

    for (uint32_t i = 0u; i < MONITOR_WM_MAX_CPU_LABELS; ++i) {
        if (i < model->ncpu_rows) {
            monitor_wm_fmt_cpu_row(&model->cpu_rows[i], line, sizeof(line));
            gui_widget_set_text(app->platform, app->lbl_cores[i], line);
        } else {
            gui_widget_set_text(app->platform, app->lbl_cores[i], "");
        }
    }

    monitor_wm_fmt_cpu_overflow(model->ncpu_rows, line, sizeof(line));
    gui_widget_set_text(app->platform, app->lbl_more, line);

    for (uint32_t i = 0u; i < MONITOR_WM_MAX_PROC_ROWS; ++i) {
        if (i < model->nproc_rows && model->proc_rows) {
            monitor_wm_fmt_proc_row(&model->proc_rows[i], line, sizeof(line));
            gui_widget_set_text(app->platform, app->lbl_procs[i], line);
        } else {
            gui_widget_set_text(app->platform, app->lbl_procs[i], "");
        }
    }

    app->ncpu = model->ncpu_rows;
    app->nproc = model->nproc_rows;
}

int monitor_wm_run(const struct monitor_wm_config *cfg)
{
    int rc = 1;
    gui_platform_t *platform = NULL;
    gui_input_t *input = NULL;
    struct monitor_model *model = NULL;
    struct monitor_sample *sample = NULL;
    monitor_wm_app_t *app = NULL;

    const char *sock_path = (cfg && cfg->socket_path && cfg->socket_path[0])
        ? cfg->socket_path : getenv("WM_SOCKET");
    if (!sock_path || !sock_path[0]) sock_path = WM_DEFAULT_SOCKET_PATH;

    char title_buf[96];
    uint32_t instance = cfg ? cfg->instance : 0u;
    monitor_wm_format_title(cfg ? cfg->title : NULL, instance, title_buf, sizeof(title_buf));
    const char *title = title_buf;
    uint32_t init_w = (cfg && cfg->width >= 240u) ? cfg->width : MONITOR_WM_DEFAULT_W;
    uint32_t init_h = (cfg && cfg->height >= 200u) ? cfg->height : MONITOR_WM_DEFAULT_H;
    int max_samples = cfg ? cfg->samples : -1;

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

    gui_config_t pcfg = {
        .mode = GUI_MODE_WINDOWED,
        .width = init_w,
        .height = init_h,
        .buffer_lines = 0,
        .window_title = title,
        .wm_socket_path = sock_path,
        .window_flags = WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE,
    };
    platform = gui_platform_create(&pcfg);
    if (!platform) goto cleanup;

    gui_input_config_t icfg = {
        .mode = GUI_INPUT_WINDOWED,
        .require_mouse = false,
    };
    input = gui_input_create(platform, &icfg);
    if (!input) goto cleanup;

    app->platform = platform;
    app->probe_path = cfg ? cfg->probe_path : NULL;
    app->instance = instance;
    app->active_tab = (cfg && (uint32_t)cfg->initial_tab < (uint32_t)MONITOR_WM_TAB_COUNT)
                      ? cfg->initial_tab : MONITOR_WM_TAB_OVERVIEW;
    monitor_wm_theme_resolve(cfg ? cfg->seed : GFX_SEED_SAGE,
                             (cfg && cfg->dark == 0) ? 0 : 1,
                             &app->theme);

    /* Create fixed <= 36 widget tree once; never destroy/recreate per frame. */
    if (gui_widget_create(platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &app->root) != 0 ||
        gui_widget_create(platform, app->root, GUI_WIDGET_LABEL, &app->lbl_tabs) != 0 ||
        gui_widget_create(platform, app->root, GUI_WIDGET_LABEL, &app->lbl_cpu) != 0 ||
        gui_widget_create(platform, app->root, GUI_WIDGET_LABEL, &app->lbl_mem) != 0 ||
        gui_widget_create(platform, app->root, GUI_WIDGET_LABEL, &app->lbl_therm) != 0 ||
        gui_widget_create(platform, app->root, GUI_WIDGET_LABEL, &app->lbl_more) != 0 ||
        gui_widget_create(platform, app->root, GUI_WIDGET_LABEL, &app->lbl_proc_hdr) != 0 ||
        gui_widget_create(platform, app->root, GUI_WIDGET_LABEL, &app->lbl_footer) != 0) {
        goto cleanup;
    }
    for (uint32_t i = 0u; i < MONITOR_WM_MAX_CPU_LABELS; ++i) {
        if (gui_widget_create(platform, app->root, GUI_WIDGET_LABEL, &app->lbl_cores[i]) != 0) {
            goto cleanup;
        }
    }
    for (uint32_t i = 0u; i < MONITOR_WM_MAX_PROC_ROWS; ++i) {
        if (gui_widget_create(platform, app->root, GUI_WIDGET_LABEL, &app->lbl_procs[i]) != 0) {
            goto cleanup;
        }
    }

    gui_widget_set_text(platform, app->lbl_proc_hdr, "  PID  S    CPU%     RSS  NAME");
    gui_widget_set_text(platform, app->lbl_footer, "[1/2/3/Tab] View | [t] Theme | [q] Quit");
    layout_widgets(app, gui_platform_get_width(platform), gui_platform_get_height(platform));
    gui_input_set_key_handler(input, on_wm_key, app);

    /* Take initial sample immediately so first frame has real counts. */
    (void)monitor_collect(sample);
    (void)monitor_model_update(model, sample);
    monitor_sample_destroy(sample);
    refresh_widgets(app, model);
    app->rounds = 1u;

    uint32_t next_delay = 0u;
    gui_status_t st = gui_platform_step(platform, &next_delay);
    if (st == GUI_STATUS_CLOSED) {
        rc = 0;
        goto cleanup;
    }
    write_probe(app);

    uint64_t deadline = mono_now_ns() + MONITOR_WM_PERIOD_NS;
    struct pollfd fds[4];

    while (!g_wm_exit && !app->quit_requested) {
        if (max_samples >= 0 && app->rounds >= (unsigned)max_samples) {
            break;
        }

        uint64_t now = mono_now_ns();
        int timeout_ms = 50;
        if (now < deadline) {
            uint64_t rem_ms = (deadline - now + 999999ULL) / 1000000ULL;
            if (rem_ms > 50ULL) rem_ms = 50ULL;
            timeout_ms = (int)rem_ms;
        } else {
            timeout_ms = 0;
        }

        int want = gui_input_get_pollfds(input, fds);
        if (want > 0) {
            int pr = poll(fds, (nfds_t)want, timeout_ms);
            if (pr > 0) {
                gui_input_dispatch(input, fds, (size_t)want);
            } else if (pr < 0 && errno != EINTR) {
                rc = 1;
                goto cleanup;
            }
        } else if (timeout_ms > 0) {
            (void)poll(NULL, 0, timeout_ms);
        }

        if (g_wm_exit || app->quit_requested) break;

        if (app->tab_dirty) {
            app->tab_dirty = false;
            apply_tab_visibility(app);
            write_probe(app);
        }

        now = mono_now_ns();
        if (now >= deadline) {
            (void)monitor_collect(sample);
            (void)monitor_model_update(model, sample);
            monitor_sample_destroy(sample);
            refresh_widgets(app, model);
            app->rounds++;
            write_probe(app);

            deadline += MONITOR_WM_PERIOD_NS;
            uint64_t after = mono_now_ns();
            while (after >= deadline) {
                deadline += MONITOR_WM_PERIOD_NS;
            }
        }

        next_delay = 0u;
        st = gui_platform_step(platform, &next_delay);
        if (st == GUI_STATUS_EAGAIN) {
            continue;
        }
        if (st == GUI_STATUS_CLOSED) {
            break;
        }
        if (st != GUI_STATUS_OK) {
            rc = 1;
            goto cleanup;
        }

        uint32_t cw = gui_platform_get_width(platform);
        uint32_t ch = gui_platform_get_height(platform);
        if (cw != app->width || ch != app->height) {
            layout_widgets(app, cw, ch);
            write_probe(app);
        }
    }

    write_probe(app);
    rc = 0;

cleanup:
    if (input) gui_input_destroy(input);
    if (platform) gui_platform_destroy(platform);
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
