/*
 * user/packages/pkg_main.c — Standalone /bin/packages WM client (GUI-6F)
 */
#include "pkg_cli.h"
#include "pkg_layout.h"
#include "pkg_model.h"
#include "pkg_parse.h"
#include "pkg_proc.h"
#include "pkg_render.h"

#include <gui/gui_m3_widgets.h>
#include <gui/gui_resource.h>
#include <wm/wm.h>

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static volatile int g_quit = 0;

static void on_signal(int sig) {
    (void)sig;
    g_quit = 1;
}

static uint64_t monotonic_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0ULL;
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

typedef struct {
    pkg_cli_config_t cfg;
    gui_m3_theme_t theme;
    pkg_model_t model;
    pkg_layout_t layout;
    pkg_proc_t proc;

    wm_client_t *client;
    wm_surface_t *surface;
    uint32_t surf_w;
    uint32_t surf_h;
    bool running;
    bool probe_written;
} pkg_app_t;

static void write_probe_atomic(const pkg_app_t *app) {
    if (!app || !app->cfg.probe_path[0]) return;
    char tmp[PKG_PATH_MAX + 16u];
    snprintf(tmp, sizeof(tmp), "%s.tmp", app->cfg.probe_path);
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    fprintf(f, "ready=1\napp=packages\nwidth=%u\nheight=%u\nscale=%u\ncount=%zu\n",
            (unsigned)app->surf_w, (unsigned)app->surf_h,
            (unsigned)app->theme.scale_pct, app->model.list.count);
    fclose(f);
    (void)rename(tmp, app->cfg.probe_path);
}

static void on_proc_line(void *user, const char *line, bool is_stderr) {
    pkg_app_t *app = (pkg_app_t *)user;
    pkg_model_on_proc_line(&app->model, line, is_stderr);
}

static void on_proc_done(void *user, pkg_job_kind_t kind, const char *target_pkg,
                         int exit_code, const char *stdout_buf, size_t stdout_len) {
    (void)stdout_len;
    pkg_app_t *app = (pkg_app_t *)user;
    pkg_model_on_proc_done(&app->model, kind, target_pkg, exit_code,
                           stdout_buf, monotonic_ms());
}

static void dispatch_pending_job(pkg_app_t *app) {
    if (!app->model.has_pending_job || app->proc.running) return;
    pkg_job_kind_t kind = app->model.pending_kind;
    char target[PKG_NAME_MAX];
    strncpy(target, app->model.pending_pkg, sizeof(target) - 1u);
    target[sizeof(target) - 1u] = '\0';
    app->model.has_pending_job = false;

    const char *root = app->cfg.has_root_dir ? app->cfg.root_dir : NULL;
    if (pkg_proc_spawn(&app->proc, app->cfg.ospkg_bin, root, kind, target) == 0) {
        pkg_model_on_proc_started(&app->model, kind, app->proc.cmd_label);
    } else {
        pkg_model_show_snackbar(&app->model, "Failed to spawn ospkg", true, monotonic_ms());
    }
}

static void render_and_commit(pkg_app_t *app) {
    if (!app->surface) return;
    pkg_layout_compute(&app->layout, app->surf_w, app->surf_h,
                       app->theme.scale_pct, app->model.log_expanded,
                       app->model.mobile_show_detail);

    wm_buffer_t buf;
    if (wm_surface_acquire_buffer(app->surface, &buf) != 0 || !buf.pixels) {
        return;
    }

    gfx_surface_t surf;
    gfx_surface_init(&surf, buf.pixels, (int32_t)buf.width, (int32_t)buf.height,
                     (int32_t)(buf.stride / 4u));
    pkg_render_frame(&surf, &app->theme, &app->model, &app->layout);

    wm_rect_t dmg = { 0, 0, buf.width, buf.height };
    (void)wm_surface_damage(app->surface, &dmg, 1u);
    (void)wm_surface_commit(app->surface, &buf);
    app->model.dirty = false;

    if (!app->probe_written) {
        app->probe_written = true;
        write_probe_atomic(app);
    }
}

static void handle_click(pkg_app_t *app, int32_t x, int32_t y) {
    pkg_hit_result_t hit = pkg_layout_hit_test(&app->layout, x, y,
                                               app->model.dialog != PKG_DIALOG_NONE,
                                               app->model.list_scroll,
                                               app->model.filtered_count);
    switch (hit.kind) {
    case PKG_HIT_BTN_UPDATE:
        pkg_model_request_job(&app->model, PKG_JOB_UPDATE, "");
        break;
    case PKG_HIT_BTN_UPGRADE_ALL:
        if (app->model.list.upgradable_count > 0u) {
            pkg_model_open_dialog(&app->model, PKG_DIALOG_CONFIRM_UPGRADE_ALL, "");
        } else {
            pkg_model_show_snackbar(&app->model, "All packages are up to date", false, monotonic_ms());
        }
        break;
    case PKG_HIT_BTN_VERIFY:
        pkg_model_request_job(&app->model, PKG_JOB_VERIFY, "");
        break;
    case PKG_HIT_BTN_ROLLBACK:
        pkg_model_open_dialog(&app->model, PKG_DIALOG_CONFIRM_ROLLBACK, "");
        break;
    case PKG_HIT_FILTER_ALL:
        pkg_model_set_filter(&app->model, PKG_FILTER_ALL);
        break;
    case PKG_HIT_FILTER_INSTALLED:
        pkg_model_set_filter(&app->model, PKG_FILTER_INSTALLED);
        break;
    case PKG_HIT_FILTER_UPGRADABLE:
        pkg_model_set_filter(&app->model, PKG_FILTER_UPGRADABLE);
        break;
    case PKG_HIT_FILTER_AVAILABLE:
        pkg_model_set_filter(&app->model, PKG_FILTER_AVAILABLE);
        break;
    case PKG_HIT_SEARCH_BAR:
        app->model.search_focused = true;
        break;
    case PKG_HIT_LIST_ROW:
        app->model.search_focused = false;
        pkg_model_select_row(&app->model, hit.index);
        if (app->layout.form == PKG_FORM_MOBILE) {
            app->model.mobile_show_detail = true;
        }
        break;
    case PKG_HIT_MOBILE_BACK:
        app->model.mobile_show_detail = false;
        break;
    case PKG_HIT_DETAIL_PRIMARY: {
        const pkg_item_t *e = pkg_model_selected_item(&app->model);
        if (e) {
            if (e->status == PKG_STATUS_UPGRADABLE) {
                pkg_model_request_job(&app->model, PKG_JOB_UPGRADE, e->name);
            } else if (e->status == PKG_STATUS_AVAILABLE) {
                pkg_model_request_job(&app->model, PKG_JOB_INSTALL, e->name);
            } else if (e->status == PKG_STATUS_INSTALLED) {
                pkg_model_open_dialog(&app->model, PKG_DIALOG_CONFIRM_REMOVE, e->name);
            }
        }
        break;
    }
    case PKG_HIT_DETAIL_SECONDARY: {
        const pkg_item_t *e = pkg_model_selected_item(&app->model);
        if (e && e->status == PKG_STATUS_UPGRADABLE) {
            pkg_model_open_dialog(&app->model, PKG_DIALOG_CONFIRM_REMOVE, e->name);
        }
        break;
    }
    case PKG_HIT_LOG_TOGGLE:
        app->model.log_expanded = !app->model.log_expanded;
        break;
    case PKG_HIT_DIALOG_CONFIRM:
        pkg_model_dialog_confirm(&app->model);
        break;
    case PKG_HIT_DIALOG_CANCEL:
        pkg_model_dialog_cancel(&app->model);
        break;
    default:
        break;
    }
    app->model.dirty = true;
}

static void cb_key(wm_surface_t *s, const wm_evt_key_t *ev, void *user) {
    (void)s;
    pkg_app_t *app = (pkg_app_t *)user;
    if (!app || !ev) return;
    if (ev->action != WM_KEY_DOWN && ev->action != WM_KEY_REPEAT) return;

    uint32_t keycode = ev->physical_key;
    char ascii = (ev->codepoint >= 0x20u && ev->codepoint <= 0x7Eu) ? (char)ev->codepoint : 0;
    if (ev->codepoint == '\r' || ev->codepoint == '\n' || ev->codepoint == '\b' || ev->codepoint == 27u) {
        ascii = (char)ev->codepoint;
    }

    if (app->model.dialog != PKG_DIALOG_NONE) {
        if (keycode == 0x1Bu || ascii == 27) {
            pkg_model_dialog_cancel(&app->model);
        } else if (keycode == 0x0Du || ascii == '\r' || ascii == '\n') {
            pkg_model_dialog_confirm(&app->model);
        }
        return;
    }

    if (app->model.search_focused) {
        pkg_model_search_key(&app->model, keycode, ascii);
        return;
    }

    if (ascii == 'q' || ascii == 'Q') {
        app->running = false;
    } else if (ascii == '/') {
        app->model.search_focused = true;
        app->model.dirty = true;
    } else if (ascii == 'l' || ascii == 'L') {
        app->model.log_expanded = !app->model.log_expanded;
        app->model.dirty = true;
    } else if (ascii == 'r' || ascii == 'R') {
        pkg_model_request_job(&app->model, PKG_JOB_LIST, "");
    }
}

static void cb_pointer(wm_surface_t *s, const wm_evt_pointer_t *ev, void *user) {
    (void)s;
    pkg_app_t *app = (pkg_app_t *)user;
    if (!app || !ev) return;

    if (ev->kind == WM_POINTER_WHEEL && ev->wheel != 0) {
        int32_t ns = app->model.list_scroll - (int32_t)ev->wheel * 3;
        if (ns < 0) ns = 0;
        if ((size_t)ns >= app->model.filtered_count && app->model.filtered_count > 0u) {
            ns = (int32_t)app->model.filtered_count - 1;
        }
        if (ns != app->model.list_scroll) {
            app->model.list_scroll = ns;
            app->model.dirty = true;
        }
        return;
    }
    if (ev->kind == WM_POINTER_BUTTON && (ev->changed_buttons & 1u) != 0u &&
        (ev->buttons & 1u) != 0u) {
        handle_click(app, ev->x, ev->y);
    }
}

static void cb_configure(wm_surface_t *s, const wm_evt_configure_t *ev, void *user) {
    pkg_app_t *app = (pkg_app_t *)user;
    if (!app || !ev) return;
    (void)wm_surface_ack_configure(s, ev->serial);
    if (ev->width >= PKG_MIN_WIDTH && ev->height >= PKG_MIN_HEIGHT &&
        (ev->width != app->surf_w || ev->height != app->surf_h)) {
        uint64_t bytes = (uint64_t)ev->width * (uint64_t)ev->height * 4ULL;
        if (bytes <= GUI_SURFACE_BUDGET_BYTES &&
            wm_surface_resize(s, ev->width, ev->height) == 0) {
            app->surf_w = ev->width;
            app->surf_h = ev->height;
            app->model.dirty = true;
        }
    }
}

static void cb_close(wm_surface_t *s, void *user) {
    (void)s;
    pkg_app_t *app = (pkg_app_t *)user;
    if (app) app->running = false;
}

static void cb_disconnect(wm_client_t *c, int err, void *user) {
    (void)c;
    (void)err;
    pkg_app_t *app = (pkg_app_t *)user;
    if (app) app->running = false;
}

static gfx_seed_t map_seed_argb(uint32_t seed_argb, bool is_set) {
    if (!is_set) return GFX_SEED_SAGE;
    if (seed_argb == 0xFF3E6373u || seed_argb == 1u) return GFX_SEED_SLATE;
    if (seed_argb == 0xFF6B4C7Au || seed_argb == 2u) return GFX_SEED_ORCHID;
    if (seed_argb == 0xFF8C5346u || seed_argb == 3u) return GFX_SEED_CLAY;
    return GFX_SEED_SAGE;
}

int main(int argc, char **argv) {
    pkg_app_t app;
    memset(&app, 0, sizeof(app));

    char err[128] = {0};
    if (pkg_cli_parse(argc, argv, &app.cfg, err, sizeof(err)) != 0) {
        fprintf(stderr, "packages: %s\n", err);
        return 1;
    }
    if (app.cfg.show_help) {
        printf("Usage: packages [--socket PATH] [--probe PATH] [--ospkg-bin PATH] [--root DIR]\n"
               "                [--width N] [--height N] [--scale PCT] [--seed HEX] [--dark|--light]\n");
        return 0;
    }

    (void)signal(SIGINT, on_signal);
    (void)signal(SIGTERM, on_signal);
    (void)signal(SIGPIPE, SIG_IGN);

    gfx_seed_t seed = map_seed_argb(app.cfg.theme_seed, app.cfg.theme_seed_set);
    int dark = (app.cfg.dark_mode_set && app.cfg.dark_mode) ? 1 : 0;
    gui_m3_theme_init(&app.theme, seed, dark, app.cfg.scale_pct);

    pkg_model_init(&app.model);
    pkg_proc_init(&app.proc, on_proc_line, on_proc_done, &app);

    wm_callbacks_t cbs;
    memset(&cbs, 0, sizeof(cbs));
    cbs.on_configure  = cb_configure;
    cbs.on_key        = cb_key;
    cbs.on_pointer    = cb_pointer;
    cbs.on_close      = cb_close;
    cbs.on_disconnect = cb_disconnect;

    app.client = wm_connect(app.cfg.socket_path, &cbs, &app);
    if (!app.client) {
        fprintf(stderr, "packages: failed to connect to WM at %s\n", app.cfg.socket_path);
        pkg_proc_destroy(&app.proc);
        return 1;
    }

    uint32_t init_phys_w = (uint32_t)pkg_dp((int32_t)app.cfg.width, app.theme.scale_pct);
    uint32_t init_phys_h = (uint32_t)pkg_dp((int32_t)app.cfg.height, app.theme.scale_pct);
    uint32_t req_log_w = app.cfg.width;
    uint32_t req_log_h = app.cfg.height;
    if ((uint64_t)init_phys_w * (uint64_t)init_phys_h * 4ULL > GUI_SURFACE_BUDGET_BYTES) {
        req_log_w = PKG_DEFAULT_WIDTH;
        req_log_h = PKG_DEFAULT_HEIGHT;
    }

    char title[PKG_PATH_MAX + 32];
    pkg_cli_format_title(&app.cfg, title, sizeof(title));
    app.surface = wm_surface_create_scaled(app.client, req_log_w, req_log_h,
                                           app.theme.scale_pct,
                                           WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE,
                                           title);
    if (!app.surface) {
        wm_disconnect(app.client);
        pkg_proc_destroy(&app.proc);
        return 1;
    }
    app.surf_w = wm_surface_get_width(app.surface);
    app.surf_h = wm_surface_get_height(app.surface);

    app.running = true;
    /* Auto-load package list on startup (Spec §4.3) */
    pkg_model_request_job(&app.model, PKG_JOB_LIST, "");
    dispatch_pending_job(&app);
    render_and_commit(&app);

    while (app.running && !g_quit && wm_client_is_connected(app.client)) {
        dispatch_pending_job(&app);

        if (app.model.dirty) {
            render_and_commit(&app);
        }
        if (wm_client_has_pending_tx(app.client)) {
            (void)wm_client_flush(app.client);
        }

        struct pollfd pfds[3];
        nfds_t nfds = 0;
        int wm_fd = wm_client_get_fd(app.client);
        int idx_wm = -1, idx_out = -1, idx_err = -1;

        if (wm_fd >= 0) {
            idx_wm = (int)nfds;
            pfds[nfds].fd = wm_fd;
            pfds[nfds].events = POLLIN | (wm_client_has_pending_tx(app.client) ? POLLOUT : 0);
            pfds[nfds].revents = 0;
            nfds++;
        }
        if (app.proc.running && app.proc.stdout_fd >= 0) {
            idx_out = (int)nfds;
            pfds[nfds].fd = app.proc.stdout_fd;
            pfds[nfds].events = POLLIN;
            pfds[nfds].revents = 0;
            nfds++;
        }
        if (app.proc.running && app.proc.stderr_fd >= 0) {
            idx_err = (int)nfds;
            pfds[nfds].fd = app.proc.stderr_fd;
            pfds[nfds].events = POLLIN;
            pfds[nfds].revents = 0;
            nfds++;
        }

        /* 100 ms animation tick only when job running or snackbar active;
         * infinite wait (-1) when idle for zero CPU usage (Spec §4.1). */
        int timeout_ms = -1;
        if (app.proc.running) {
            timeout_ms = 100;
        } else if (app.model.snackbar_text[0]) {
            uint64_t now = monotonic_ms();
            if (app.model.snackbar_until_ms > now) {
                uint64_t rem = app.model.snackbar_until_ms - now;
                timeout_ms = (rem > 500ULL) ? 500 : (int)rem;
            } else {
                timeout_ms = 10;
            }
        }

        int r = poll(pfds, nfds, timeout_ms);
        if (r < 0 && errno != EINTR) {
            break;
        }
        if (r > 0) {
            if (idx_wm >= 0) {
                if ((pfds[idx_wm].revents & POLLIN) != 0) {
                    if (wm_client_dispatch(app.client) < 0) {
                        break;
                    }
                }
                if ((pfds[idx_wm].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
                    break;
                }
            }
            if ((idx_out >= 0 && pfds[idx_out].revents) ||
                (idx_err >= 0 && pfds[idx_err].revents)) {
                (void)pkg_proc_poll_io(&app.proc);
            }
        } else if (r == 0 && app.proc.running) {
            app.model.anim_tick++;
            app.model.dirty = true;
            (void)pkg_proc_poll_io(&app.proc);
        }

        pkg_model_tick_snackbar(&app.model, monotonic_ms());
    }

    pkg_proc_destroy(&app.proc);
    wm_surface_destroy(app.surface);
    wm_disconnect(app.client);
    return 0;
}
