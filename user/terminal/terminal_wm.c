#include "terminal_wm.h"
#include "terminal_core.h"
#include "terminal_fonts.h"
#include "terminal_key.h"
#include "terminal_wm_render.h"
#include "terminal_wm_theme.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pty.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <wm/wm.h>
#include <wm/wm_scale.h>

extern char **environ;

#define BUSYBOX_PATH       "/bin/busybox"
#define SH_PATH            "/bin/sh"
#define DEFAULT_WM_SOCKET  "/tmp/wm.sock"
#define DEFAULT_WIDTH      640u
#define DEFAULT_HEIGHT     400u
#define FRAME_INTERVAL_MS  33u
#define PTY_TX_CAP         8192u
#define PTY_TX_BURST_MAX   256u
#define CHILD_FD_SWEEP_MAX        64
#define TERM_WM_SCROLLBACK_LINES  2000
#define TERM_WM_WHEEL_LINES       3
#define TERM_WM_ALT_WHEEL_MAX     5

#define TERM_WM_FG               0x00F0F0F0u
#define TERM_WM_BG               0x00101418u
#define TERM_WM_CURSOR_UNFOCUSED 0x00606870u

static volatile int g_wm_stop = 0;

static void on_wm_stop(int sig)
{
    (void)sig;
    g_wm_stop = 1;
}

static uint64_t monotonic_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0u;
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000L);
}

static bool write_file_atomic(const char *path, const char *content, size_t len)
{
    if (!path || !path[0]) return false;
    char tmp[320];
    int n = snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    if (n <= 0 || (size_t)n >= sizeof(tmp)) return false;

    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return false;

    size_t off = 0u;
    while (off < len) {
        ssize_t w = write(fd, content + off, len - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            close(fd);
            unlink(tmp);
            return false;
        }
        off += (size_t)w;
    }
    close(fd);
    if (rename(tmp, path) != 0) {
        unlink(tmp);
        return false;
    }
    return true;
}

/* ── --winch-probe auxiliary helper ───────────────────────────────── */

static volatile int g_probe_winch = 0;
static volatile int g_probe_stop  = 0;

static void on_probe_winch(int sig)
{
    (void)sig;
    g_probe_winch = 1;
}

static void on_probe_stop(int sig)
{
    (void)sig;
    g_probe_stop = 1;
}

static void write_winch_probe_file(const char *out_path, unsigned count,
                                   const struct winsize *ws)
{
    char buf[256];
    int n = snprintf(buf, sizeof(buf),
                     "ready=1\n"
                     "sigwinch_count=%u\n"
                     "ws_row=%u\n"
                     "ws_col=%u\n"
                     "ws_xpixel=%u\n"
                     "ws_ypixel=%u\n",
                     count,
                     (unsigned)ws->ws_row,
                     (unsigned)ws->ws_col,
                     (unsigned)ws->ws_xpixel,
                     (unsigned)ws->ws_ypixel);
    if (n > 0 && (size_t)n < sizeof(buf)) {
        (void)write_file_atomic(out_path, buf, (size_t)n);
    }
}

int terminal_winch_probe_run(const char *out_path, int secs)
{
    if (!out_path || !out_path[0]) return 2;
    if (secs < 1) secs = 1;
    if (secs > 60) secs = 60;

    g_probe_winch = 0;
    g_probe_stop  = 0;

    struct sigaction sa_w;
    memset(&sa_w, 0, sizeof(sa_w));
    sa_w.sa_handler = on_probe_winch;
    sigaction(SIGWINCH, &sa_w, NULL);

    struct sigaction sa_s;
    memset(&sa_s, 0, sizeof(sa_s));
    sa_s.sa_handler = on_probe_stop;
    sigaction(SIGINT, &sa_s, NULL);
    sigaction(SIGTERM, &sa_s, NULL);

    struct winsize ws;
    memset(&ws, 0, sizeof(ws));
    (void)ioctl(0, TIOCGWINSZ, &ws);

    unsigned winch_count = 0u;
    write_winch_probe_file(out_path, winch_count, &ws);

    uint64_t deadline = monotonic_ms() + (uint64_t)secs * 1000u;
    while (!g_probe_stop) {
        if (g_probe_winch) {
            g_probe_winch = 0;
            winch_count++;
            memset(&ws, 0, sizeof(ws));
            (void)ioctl(0, TIOCGWINSZ, &ws);
            write_winch_probe_file(out_path, winch_count, &ws);
        }
        uint64_t now = monotonic_ms();
        if (now >= deadline) break;
        (void)poll(NULL, 0, 100);
    }

    if (g_probe_winch) {
        g_probe_winch = 0;
        winch_count++;
        memset(&ws, 0, sizeof(ws));
        (void)ioctl(0, TIOCGWINSZ, &ws);
        write_winch_probe_file(out_path, winch_count, &ws);
    }
    return 0;
}

/* ── Windowed terminal application state ──────────────────────────── */

typedef struct {
    wm_client_t      *client;
    wm_surface_t     *surface;
    const term_font_t *font;
    term_core_t       core;
    term_wm_render_t  render;

    int               pty_fd;
    pid_t             ash_pid;
    char              pty_path[64];
    const char       *probe_path;

    uint32_t          width;
    uint32_t          height;
    uint32_t          phys_w;
    uint32_t          phys_h;
    uint32_t          wm_scale_pct;
    term_wm_theme_t   theme;
    bool              theme_pinned_by_cli;
    uint32_t          instance;
    int32_t           local_zoom_steps;
    bool              focused;
    bool              close_requested;
    bool              disconnected;
    bool              shell_exited;
    bool              dirty_pending;
    bool              commit_backpressure;
    bool              immediate_present;
    bool              pending_winsize;
    bool              probe_dirty;

    /* Scrollbar drag state */
    bool              sb_dragging;

    /* Mouse drag selection state */
    bool              sel_dragging;
    bool              sel_active;
    int               sel_anchor_row;
    int               sel_anchor_col;
    int               sel_end_row;
    int               sel_end_col;

    /* Async clipboard paste state */
    bool              paste_pending;
    uint32_t          paste_serial;

    uint64_t          key_events;
    uint64_t          resize_count;
    uint64_t          frames;
    uint64_t          clipboard_copies;
    uint64_t          clipboard_pastes;

    /* Heap-resident scratch for clipboard copy extraction */
    char              clip_scratch[WM_CLIPBOARD_MAX_BYTES + 1u];

    /* 8 KiB non-blocking ring buffer for outgoing PTY master writes */
    uint8_t           pty_tx_buf[PTY_TX_CAP];
    size_t            pty_tx_head;
    size_t            pty_tx_len;
} term_wm_app_t;

static void clear_selection(term_wm_app_t *app)
{
    if (!app) return;
    app->sel_dragging = false;
    if (app->sel_active) {
        app->sel_active = false;
        term_wm_render_set_selection(&app->render, false, 0, 0, 0, 0);
        app->dirty_pending = true;
        app->immediate_present = true;
    }
}

static void end_scrollbar_drag(term_wm_app_t *app)
{
    if (!app || !app->sb_dragging) return;
    app->sb_dragging = false;
    term_wm_render_set_sb_dragging(&app->render, false);
    app->dirty_pending = true;
    app->immediate_present = true;
}

static void apply_scroll_delta(term_wm_app_t *app, int delta)
{
    if (!app) return;
    if (term_core_scroll_view(&app->core, delta)) {
        clear_selection(app);
        app->dirty_pending = true;
        app->immediate_present = true;
        app->probe_dirty = true;
    }
}

static void apply_reset_view(term_wm_app_t *app)
{
    if (!app) return;
    if (term_core_reset_view(&app->core)) {
        clear_selection(app);
        app->dirty_pending = true;
        app->immediate_present = true;
        app->probe_dirty = true;
    }
}

static void pty_tx_enqueue(term_wm_app_t *app, const uint8_t *data, size_t n)
{
    bool raw_cr = false;
    struct termios tio;
    if (app->pty_fd >= 0 && tcgetattr(app->pty_fd, &tio) == 0 &&
        !(tio.c_iflag & ICRNL)) {
        raw_cr = true;
    }
    for (size_t i = 0u; i < n; ++i) {
        if (app->pty_tx_len >= PTY_TX_CAP) break;
        size_t tail = (app->pty_tx_head + app->pty_tx_len) % PTY_TX_CAP;
        uint8_t b = data[i];
        if (b == '\n' && raw_cr) b = '\r';
        app->pty_tx_buf[tail] = b;
        app->pty_tx_len++;
    }
}

/* Drain outgoing key bytes to pty_fd 1 byte at a time, re-checking POLLOUT
 * before each byte after the first so kernel pipe_write_impl() can never
 * block the WM event loop. */
static void pty_tx_drain(term_wm_app_t *app)
{
    if (app->pty_fd < 0 || app->pty_tx_len == 0u) return;

    size_t sent = 0u;
    while (app->pty_tx_len > 0u && sent < PTY_TX_BURST_MAX) {
        if (sent > 0u) {
            struct pollfd pfd;
            pfd.fd = app->pty_fd;
            pfd.events = POLLOUT;
            pfd.revents = 0;
            int pr = poll(&pfd, 1, 0);
            if (pr <= 0 || (pfd.revents & POLLOUT) == 0) break;
        }

        uint8_t ch = app->pty_tx_buf[app->pty_tx_head];
        ssize_t w = write(app->pty_fd, &ch, 1u);
        if (w == 1) {
            app->pty_tx_head = (app->pty_tx_head + 1u) % PTY_TX_CAP;
            app->pty_tx_len--;
            sent++;
        } else if (w < 0 && errno == EINTR) {
            continue;
        } else {
            break;
        }
    }
}

static bool send_pty_winsize(term_wm_app_t *app)
{
    if (app->pty_fd < 0 || app->core.rows <= 0 || app->core.cols <= 0) return false;
    struct winsize ws;
    ws.ws_row    = (unsigned short)app->core.rows;
    ws.ws_col    = (unsigned short)app->core.cols;
    ws.ws_xpixel = (unsigned short)app->phys_w;
    ws.ws_ypixel = (unsigned short)app->phys_h;
    if (ioctl(app->pty_fd, TIOCSWINSZ, &ws) < 0) {
        app->pending_winsize = true;
        return false;
    }
    app->pending_winsize = false;
    return true;
}

static void write_app_probe(term_wm_app_t *app)
{
    if (!app->probe_path || !app->probe_path[0]) return;
    char buf[640];
    int n = snprintf(buf, sizeof(buf),
                     "ready=1\n"
                     "surface_id=%u\n"
                     "scale_pct=%u\n"
                     "font_scale_pct=%u\n"
                     "phys_w=%u\n"
                     "phys_h=%u\n"
                     "width=%u\n"
                     "height=%u\n"
                     "rows=%d\n"
                     "cols=%d\n"
                     "focused=%d\n"
                     "alt_active=%d\n"
                     "view_offset=%d\n"
                     "scrollback_lines=%d\n"
                     "seed=%s\n"
                     "dark=%d\n"
                     "instance=%u\n"
                     "key_events=%llu\n"
                     "resize_count=%llu\n"
                     "frames=%llu\n"
                     "clipboard_copies=%llu\n"
                     "clipboard_pastes=%llu\n"
                     "close_received=%d\n"
                     "shell_pid=%d\n"
                     "pty_path=%s\n",
                     app->surface ? wm_surface_get_id(app->surface) : 0u,
                     app->wm_scale_pct,
                     wm_scale_step_n(app->wm_scale_pct, app->local_zoom_steps),
                     app->phys_w,
                     app->phys_h,
                     app->width,
                     app->height,
                     app->core.rows,
                     app->core.cols,
                     app->focused ? 1 : 0,
                     app->core.alt_active ? 1 : 0,
                     app->core.view_offset,
                     app->core.sb_count,
                     term_wm_theme_seed_name(app->theme.seed),
                     app->theme.dark ? 1 : 0,
                     (unsigned)app->instance,
                     (unsigned long long)app->key_events,
                     (unsigned long long)app->resize_count,
                     (unsigned long long)app->frames,
                     (unsigned long long)app->clipboard_copies,
                     (unsigned long long)app->clipboard_pastes,
                     app->close_requested ? 1 : 0,
                     (int)app->ash_pid,
                     app->pty_path);
    if (n > 0 && (size_t)n < sizeof(buf)) {
        (void)write_file_atomic(app->probe_path, buf, (size_t)n);
    }
    app->probe_dirty = false;
}

/* ── OSC 52 callback ──────────────────────────────────────────────── */

static void on_term_osc52(const uint8_t *data, size_t len, void *ctx)
{
    term_wm_app_t *app = (term_wm_app_t *)ctx;
    if (!app || !app->client) return;
    if (!wm_client_has_capability(app->client, WM_CAP_CLIPBOARD)) return;

    size_t safe_len = term_utf8_truncate_len((const char *)data, len, WM_CLIPBOARD_MAX_BYTES);
    if (wm_clipboard_set_text(app->client, (const char *)data, safe_len) == 0) {
        (void)wm_client_flush(app->client);
        app->clipboard_copies++;
        app->probe_dirty = true;
    }
}

/* ── libwm callbacks ──────────────────────────────────────────────── */

static void on_wm_focus(wm_surface_t *surface, const wm_evt_focus_t *ev, void *user_data)
{
    (void)surface;
    term_wm_app_t *app = (term_wm_app_t *)user_data;
    if (!app || !ev) return;

    bool next_focus = (ev->focused != 0u);
    if (next_focus != app->focused) {
        app->focused = next_focus;
        if (!next_focus) {
            end_scrollbar_drag(app);
        }
        term_wm_render_set_focused(&app->render, next_focus);
        if (term_wm_render_cursor_update(&app->render)) {
            app->dirty_pending = true;
            app->immediate_present = true;
        }
        app->probe_dirty = true;
    }
}

static void on_wm_pointer(wm_surface_t *surface, const wm_evt_pointer_t *ev, void *user_data)
{
    (void)surface;
    term_wm_app_t *app = (term_wm_app_t *)user_data;
    if (!app || !ev || !app->font || app->core.rows <= 0 || app->core.cols <= 0) return;

    if (ev->kind == WM_POINTER_LEAVE) {
        end_scrollbar_drag(app);
        return;
    }

    if (ev->kind == WM_POINTER_WHEEL) {
        if (ev->wheel == 0) return;
        if (!app->core.alt_active) {
            apply_scroll_delta(app, (int)ev->wheel * TERM_WM_WHEEL_LINES);
        } else {
            int steps = (ev->wheel > 0) ? (int)ev->wheel : -(int)ev->wheel;
            if (steps > TERM_WM_ALT_WHEEL_MAX) steps = TERM_WM_ALT_WHEEL_MAX;
            const uint8_t *seq = (ev->wheel > 0) ? (const uint8_t *)"\x1b[A" : (const uint8_t *)"\x1b[B";
            for (int i = 0; i < steps * TERM_WM_WHEEL_LINES; ++i) {
                pty_tx_enqueue(app, seq, 3u);
            }
            pty_tx_drain(app);
        }
        return;
    }

    uint32_t text_w = term_wm_render_text_width(app->phys_w, app->font->width);
    bool sb_active = (!app->core.alt_active && app->core.sb_count > 0 && text_w < app->phys_w);
    int32_t px = ev->x;
    int32_t py = ev->y;
    int col = (px > 0) ? (int)((uint32_t)px / app->font->width) : 0;
    int row = (py > 0) ? (int)((uint32_t)py / app->font->height) : 0;
    if (col < 0) col = 0;
    if (col >= app->core.cols) col = app->core.cols - 1;
    if (row < 0) row = 0;
    if (row >= app->core.rows) row = app->core.rows - 1;

    if (ev->kind == WM_POINTER_BUTTON && (ev->changed_buttons & 0x01u) != 0u) {
        if ((ev->buttons & 0x01u) != 0u) {
            if (sb_active && px >= (int)text_w) {
                clear_selection(app);
                app->sb_dragging = true;
                term_wm_render_set_sb_dragging(&app->render, true);
                int target = term_wm_render_scrollbar_offset_for_y(&app->render, py);
                apply_scroll_delta(app, target - app->core.view_offset);
                app->dirty_pending = true;
                app->immediate_present = true;
                return;
            }
            /* Left button press in text area: anchor new drag, clear prior highlight. */
            clear_selection(app);
            int col = (px > 0) ? (int)((uint32_t)px / app->font->width) : 0;
            int row = (py > 0) ? (int)((uint32_t)py / app->font->height) : 0;
            if (col < 0) col = 0;
            if (col >= app->core.cols) col = app->core.cols - 1;
            if (row < 0) row = 0;
            if (row >= app->core.rows) row = app->core.rows - 1;
            app->sel_anchor_row = row;
            app->sel_anchor_col = col;
            app->sel_end_row = row;
            app->sel_end_col = col;
            app->sel_dragging = true;
        } else {
            /* Left button release: finish scrollbar drag or text selection drag. */
            if (app->sb_dragging) {
                end_scrollbar_drag(app);
            }
            app->sel_dragging = false;
        }
        return;
    }

    if (ev->kind == WM_POINTER_MOTION) {
        if (app->sb_dragging) {
            if ((ev->buttons & 0x01u) == 0u || !sb_active) {
                end_scrollbar_drag(app);
                return;
            }
            int target = term_wm_render_scrollbar_offset_for_y(&app->render, py);
            apply_scroll_delta(app, target - app->core.view_offset);
            return;
        }
        if (app->sel_dragging) {
            int col = (px > 0) ? (int)((uint32_t)px / app->font->width) : 0;
            int row = (py > 0) ? (int)((uint32_t)py / app->font->height) : 0;
            if (col < 0) col = 0;
            if (col >= app->core.cols) col = app->core.cols - 1;
            if (row < 0) row = 0;
            if (row >= app->core.rows) row = app->core.rows - 1;
            if (row != app->sel_end_row || col != app->sel_end_col) {
                app->sel_end_row = row;
                app->sel_end_col = col;
                app->sel_active = true;
                term_wm_render_set_selection(&app->render, true,
                                             app->sel_anchor_row, app->sel_anchor_col,
                                             app->sel_end_row, app->sel_end_col);
                app->dirty_pending = true;
                app->immediate_present = true;
            }
        }
    }
}

static void do_clipboard_copy(term_wm_app_t *app)
{
    if (!app || !app->client) return;
    if (!wm_client_has_capability(app->client, WM_CAP_CLIPBOARD)) return;

    int r0, c0, r1, c1;
    if (app->sel_active) {
        r0 = app->sel_anchor_row;
        c0 = app->sel_anchor_col;
        r1 = app->sel_end_row;
        c1 = app->sel_end_col;
    } else {
        /* Fallback: copy current visual cursor row (no-op if cursor is scrolled off-screen). */
        int vis_row = app->core.alt_active
            ? app->core.row
            : (app->core.row + app->core.view_offset);
        if (vis_row < 0 || vis_row >= app->core.rows) return;
        r0 = vis_row;
        c0 = 0;
        r1 = vis_row;
        c1 = (app->core.cols > 0) ? (app->core.cols - 1) : 0;
    }

    size_t raw_len = term_core_extract_selection(&app->core, r0, c0, r1, c1,
                                                 app->clip_scratch,
                                                 WM_CLIPBOARD_MAX_BYTES);
    size_t safe_len = term_utf8_truncate_len(app->clip_scratch, raw_len,
                                             WM_CLIPBOARD_MAX_BYTES);
    if (wm_clipboard_set_text(app->client, app->clip_scratch, safe_len) == 0) {
        (void)wm_client_flush(app->client);
        app->clipboard_copies++;
        app->probe_dirty = true;
    }
}

static void do_clipboard_paste_request(term_wm_app_t *app)
{
    if (!app || !app->client) return;
    if (!wm_client_has_capability(app->client, WM_CAP_CLIPBOARD)) return;

    uint32_t serial = 0u;
    if (wm_clipboard_request(app->client, &serial) == 0) {
        app->paste_pending = true;
        app->paste_serial = serial;
        (void)wm_client_flush(app->client);
    }
}

static void on_wm_clipboard_data(wm_client_t *client,
                                 const wm_evt_clipboard_data_t *ev,
                                 const uint8_t *data,
                                 void *user_data)
{
    (void)client;
    term_wm_app_t *app = (term_wm_app_t *)user_data;
    if (!app || !ev) return;
    if (!app->paste_pending || ev->serial != app->paste_serial) return;

    app->paste_pending = false;

    if (ev->byte_len > 0u && data) {
        /* Filter 0x00 and normalize \r\n -> \n before enqueuing to PTY TX ring. */
        size_t i = 0u;
        while (i < ev->byte_len && app->pty_tx_len < PTY_TX_CAP) {
            uint8_t b = data[i++];
            if (b == 0x00u) continue;
            if (b == '\r' && i < ev->byte_len && data[i] == '\n') {
                b = '\n';
                i++;
            }
            pty_tx_enqueue(app, &b, 1u);
        }
        pty_tx_drain(app);
    }

    app->clipboard_pastes++;
    app->probe_dirty = true;
}

static void on_wm_error(wm_client_t *client, uint32_t object_id,
                        const wm_evt_error_t *ev, void *user_data)
{
    (void)client;
    (void)object_id;
    term_wm_app_t *app = (term_wm_app_t *)user_data;
    if (!app || !ev) return;
    if (ev->req_type == WM_REQ_CLIPBOARD_GET) {
        app->paste_pending = false;
    }
}

static void reconfigure_window(term_wm_app_t *app,
                               uint32_t new_logical_w,
                               uint32_t new_logical_h,
                               uint32_t new_wm_scale,
                               int32_t new_zoom_steps)
{
    if (!app || !app->surface || new_logical_w == 0u || new_logical_h == 0u) return;
    if (!wm_scale_is_valid(new_wm_scale)) new_wm_scale = WM_SCALE_PCT_100;
    if (new_zoom_steps < -3) new_zoom_steps = -3;
    if (new_zoom_steps > 3)  new_zoom_steps = 3;

    if (new_logical_w > WM_MAX_SURFACE_DIM) new_logical_w = WM_MAX_SURFACE_DIM;
    if (new_logical_h > WM_MAX_SURFACE_DIM) new_logical_h = WM_MAX_SURFACE_DIM;

    uint32_t new_phys_w = wm_scale_to_phys_u32(new_logical_w, new_wm_scale);
    uint32_t new_phys_h = wm_scale_to_phys_u32(new_logical_h, new_wm_scale);
    if (new_phys_w > WM_MAX_SURFACE_DIM) new_phys_w = WM_MAX_SURFACE_DIM;
    if (new_phys_h > WM_MAX_SURFACE_DIM) new_phys_h = WM_MAX_SURFACE_DIM;

    uint32_t font_scale = wm_scale_step_n(new_wm_scale, new_zoom_steps);
    const term_font_t *new_font = term_font_for_scale(font_scale);
    if (!new_font) new_font = app->font;
    if (!new_font || new_font->width == 0u || new_font->height == 0u) return;

    bool dims_changed = (new_phys_w != app->phys_w || new_phys_h != app->phys_h);
    bool font_changed = (new_font != app->font);
    bool scale_changed = (new_wm_scale != app->wm_scale_pct);
    if (!dims_changed && !font_changed && !scale_changed &&
        new_logical_w == app->width && new_logical_h == app->height) {
        return;
    }

    uint32_t new_text_w = term_wm_render_text_width(new_phys_w, new_font->width);
    int new_cols = (int)(new_text_w / new_font->width);
    int new_rows = (int)(new_phys_h / new_font->height);
    if (new_cols < 1) new_cols = 1;
    if (new_rows < 1) new_rows = 1;

    if (dims_changed) {
        uint32_t *new_shadow = term_wm_render_alloc_shadow(new_phys_w, new_phys_h, app->render.bg);
        if (!new_shadow) return;

        if (wm_surface_resize(app->surface, new_phys_w, new_phys_h) != 0) {
            free(new_shadow);
            return;
        }
        if (term_core_resize(&app->core, new_rows, new_cols) != 0) {
            free(new_shadow);
            (void)wm_surface_resize(app->surface, app->phys_w, app->phys_h);
            return;
        }
        (void)wm_surface_set_buffer_scale(app->surface, new_wm_scale);
        term_wm_render_commit_shadow(&app->render, new_shadow, new_phys_w, new_phys_h);
        if (font_changed) {
            term_wm_render_set_font(&app->render, new_font);
        }
    } else {
        if (new_rows != app->core.rows || new_cols != app->core.cols) {
            if (term_core_resize(&app->core, new_rows, new_cols) != 0) {
                return;
            }
        }
        if (scale_changed) {
            (void)wm_surface_set_buffer_scale(app->surface, new_wm_scale);
        }
        if (font_changed) {
            term_wm_render_set_font(&app->render, new_font);
        }
    }

    app->sel_dragging = false;
    app->sel_active = false;
    app->font = new_font;
    app->width = new_logical_w;
    app->height = new_logical_h;
    app->phys_w = new_phys_w;
    app->phys_h = new_phys_h;
    app->wm_scale_pct = new_wm_scale;
    app->local_zoom_steps = new_zoom_steps;
    term_core_mark_all_dirty(&app->core);
    app->resize_count++;
    app->dirty_pending = true;
    app->immediate_present = true;
    app->probe_dirty = true;

    (void)send_pty_winsize(app);
}

static void on_term_osc_scale(term_scale_req_kind_t kind, uint32_t pct, void *ctx)
{
    term_wm_app_t *app = (term_wm_app_t *)ctx;
    if (!app) return;
    int32_t next_zoom = app->local_zoom_steps;
    switch (kind) {
    case TERM_SCALE_REQ_UP:
        next_zoom = app->local_zoom_steps + 1;
        break;
    case TERM_SCALE_REQ_DOWN:
        next_zoom = app->local_zoom_steps - 1;
        break;
    case TERM_SCALE_REQ_RESET:
        next_zoom = 0;
        break;
    case TERM_SCALE_REQ_SET: {
        int32_t base_idx = (int32_t)wm_scale_index(app->wm_scale_pct);
        int32_t tgt_idx = (int32_t)wm_scale_index(pct);
        next_zoom = tgt_idx - base_idx;
        break;
    }
    }
    reconfigure_window(app, app->width, app->height, app->wm_scale_pct, next_zoom);
}

static void on_wm_output_scale(wm_client_t *client,
                               const wm_evt_output_scale_t *ev,
                               void *user_data)
{
    (void)client;
    term_wm_app_t *app = (term_wm_app_t *)user_data;
    if (!app || !ev) return;
    reconfigure_window(app, app->width, app->height, ev->scale_pct, app->local_zoom_steps);
}

static void on_wm_theme_changed(wm_client_t *client,
                                const wm_evt_theme_changed_t *ev,
                                void *user_data)
{
    (void)client;
    term_wm_app_t *app = (term_wm_app_t *)user_data;
    if (!app || !ev || app->theme_pinned_by_cli) {
        return;
    }
    ui_seed_t next_seed = (ev->theme_seed < (uint32_t)UI_SEED_COUNT)
                              ? (ui_seed_t)ev->theme_seed
                              : UI_SEED_SAGE;
    int next_dark = (ev->dark_mode != 0u) ? 1 : 0;
    if (next_seed == app->theme.seed && next_dark == app->theme.dark) {
        return;
    }
    term_wm_theme_resolve(next_seed, next_dark, &app->theme);
    if (app->render.shadow) {
        term_wm_render_set_theme(&app->render, &app->theme);
        app->dirty_pending = true;
        app->immediate_present = true;
    }
}

static void on_wm_key(wm_surface_t *surface, const wm_evt_key_t *ev, void *user_data)
{
    (void)surface;
    term_wm_app_t *app = (term_wm_app_t *)user_data;
    if (!app || !ev) return;

    term_key_result_t kr;
    if (!term_key_translate(ev, app->focused, &kr)) return;

    app->key_events++;
    app->probe_dirty = true;

    if (kr.action == TERM_KEY_ACTION_COPY) {
        do_clipboard_copy(app);
        return;
    }
    if (kr.action == TERM_KEY_ACTION_PASTE) {
        if (!app->core.alt_active && app->core.view_offset > 0) {
            apply_reset_view(app);
        }
        do_clipboard_paste_request(app);
        return;
    }
    if (kr.action == TERM_KEY_ACTION_ZOOM_IN) {
        reconfigure_window(app, app->width, app->height, app->wm_scale_pct,
                           app->local_zoom_steps + 1);
        return;
    }
    if (kr.action == TERM_KEY_ACTION_ZOOM_OUT) {
        reconfigure_window(app, app->width, app->height, app->wm_scale_pct,
                           app->local_zoom_steps - 1);
        return;
    }
    if (kr.action == TERM_KEY_ACTION_ZOOM_RESET) {
        reconfigure_window(app, app->width, app->height, app->wm_scale_pct, 0);
        return;
    }
    if (!app->core.alt_active) {
        int page = (app->core.rows > 1) ? (app->core.rows - 1) : 1;
        if (kr.action == TERM_KEY_ACTION_SCROLL_PAGE_UP) {
            apply_scroll_delta(app, page);
            return;
        }
        if (kr.action == TERM_KEY_ACTION_SCROLL_PAGE_DOWN) {
            apply_scroll_delta(app, -page);
            return;
        }
        if (kr.action == TERM_KEY_ACTION_SCROLL_TOP) {
            apply_scroll_delta(app, app->core.sb_count);
            return;
        }
        if (kr.action == TERM_KEY_ACTION_SCROLL_BOTTOM) {
            apply_reset_view(app);
            return;
        }
    }

    if ((kr.len > 0u || kr.send_sigint) && !app->core.alt_active && app->core.view_offset > 0) {
        apply_reset_view(app);
    }

    /* Control characters (^C/^\/^Z) are dispatched by kernel PTY ISIG. */

    if (kr.len > 0u) {
        pty_tx_enqueue(app, kr.bytes, kr.len);
    }
}

static void on_wm_configure(wm_surface_t *surface, const wm_evt_configure_t *ev, void *user_data)
{
    term_wm_app_t *app = (term_wm_app_t *)user_data;
    if (!app || !surface || !ev) return;

    /* Protocol requirement: always acknowledge configure serial. */
    (void)wm_surface_ack_configure(surface, ev->serial);

    uint32_t new_phys_w = ev->width;
    uint32_t new_phys_h = ev->height;
    if (new_phys_w == 0u || new_phys_h == 0u) return;
    if (new_phys_w > WM_MAX_SURFACE_DIM) new_phys_w = WM_MAX_SURFACE_DIM;
    if (new_phys_h > WM_MAX_SURFACE_DIM) new_phys_h = WM_MAX_SURFACE_DIM;
    uint32_t new_logical_w = wm_scale_to_logical_round_u32(new_phys_w, app->wm_scale_pct);
    uint32_t new_logical_h = wm_scale_to_logical_round_u32(new_phys_h, app->wm_scale_pct);
    reconfigure_window(app, new_logical_w, new_logical_h,
                       app->wm_scale_pct, app->local_zoom_steps);
}

static void on_wm_close(wm_surface_t *surface, void *user_data)
{
    (void)surface;
    term_wm_app_t *app = (term_wm_app_t *)user_data;
    if (!app) return;
    app->close_requested = true;
    app->probe_dirty = true;
}

static void on_wm_disconnect(wm_client_t *client, int err, void *user_data)
{
    (void)client;
    (void)err;
    term_wm_app_t *app = (term_wm_app_t *)user_data;
    if (!app) return;
    app->paste_pending = false;
    app->disconnected = true;
}

/* ── Present helper ───────────────────────────────────────────────── */

static void try_present_frame(term_wm_app_t *app, uint64_t *last_present_ms)
{
    if (!app->surface || app->disconnected) return;

    term_wm_render_flush(&app->render);
    if (!term_wm_render_has_damage(&app->render)) {
        app->dirty_pending = false;
        app->commit_backpressure = false;
        app->immediate_present = false;
        return;
    }

    wm_buffer_t buf;
    memset(&buf, 0, sizeof(buf));
    if (wm_surface_acquire_buffer(app->surface, &buf) != 0) {
        if (errno == EAGAIN) {
            app->commit_backpressure = true;
            app->immediate_present = false;
        }
        return;
    }

    wm_rect_t rects[WM_MAX_DAMAGE_RECTS];
    uint32_t rcount = 0u;
    if (!term_wm_render_copy_to_buffer(&app->render, &buf, rects, WM_MAX_DAMAGE_RECTS, &rcount)) {
        return;
    }
    if (rcount == 0u) {
        term_wm_render_ack_slot(&app->render, buf.buffer_id);
        app->dirty_pending = false;
        app->commit_backpressure = false;
        app->immediate_present = false;
        return;
    }

    if (wm_surface_damage(app->surface, rects, rcount) != 0) {
        app->commit_backpressure = true;
        return;
    }
    if (wm_surface_commit(app->surface, &buf) != 0) {
        app->commit_backpressure = true;
        return;
    }

    term_wm_render_ack_slot(&app->render, buf.buffer_id);
    (void)wm_client_flush(app->client);

    app->frames++;
    app->dirty_pending = false;
    app->commit_backpressure = false;
    app->immediate_present = false;
    app->probe_dirty = true;
    if (last_present_ms) *last_present_ms = monotonic_ms();
}

/* ── Bounded child teardown ───────────────────────────────────────── */

static bool wait_child_bounded(pid_t pid, uint32_t timeout_ms)
{
    uint64_t deadline = monotonic_ms() + timeout_ms;
    for (;;) {
        int wst = 0;
        pid_t r = waitpid(pid, &wst, WNOHANG);
        if (r == pid || (r < 0 && errno == ECHILD)) return true;
        if (monotonic_ms() >= deadline) return false;
        (void)poll(NULL, 0, 10);
    }
}

static void teardown_child_and_pty(term_wm_app_t *app)
{
    if (app->ash_pid <= 0) {
        if (app->pty_fd >= 0) {
            close(app->pty_fd);
            app->pty_fd = -1;
        }
        return;
    }

    if (app->shell_exited) {
        if (app->pty_fd >= 0) {
            close(app->pty_fd);
            app->pty_fd = -1;
        }
        int wst = 0;
        (void)waitpid(app->ash_pid, &wst, 0);
        app->ash_pid = -1;
        return;
    }

    pid_t fg_pgrp = -1;
    pid_t self_pgrp = getpgrp();
    if (app->pty_fd >= 0) {
        if (ioctl(app->pty_fd, TIOCGPGRP, &fg_pgrp) != 0 ||
            fg_pgrp <= 0 || fg_pgrp == self_pgrp) {
            fg_pgrp = -1;
        }
        close(app->pty_fd);
        app->pty_fd = -1;
    }

    /* Phase 1: SIGHUP (500 ms) */
    if (fg_pgrp > 0) (void)killpg(fg_pgrp, SIGHUP);
    (void)kill(app->ash_pid, SIGHUP);
    if (wait_child_bounded(app->ash_pid, 500u)) {
        app->ash_pid = -1;
        return;
    }

    /* Phase 2: SIGTERM (200 ms) */
    if (fg_pgrp > 0) (void)killpg(fg_pgrp, SIGTERM);
    (void)kill(app->ash_pid, SIGTERM);
    if (wait_child_bounded(app->ash_pid, 200u)) {
        app->ash_pid = -1;
        return;
    }

    /* Phase 3: SIGKILL + blocking waitpid */
    if (fg_pgrp > 0) (void)killpg(fg_pgrp, SIGKILL);
    (void)kill(app->ash_pid, SIGKILL);
    int wst = 0;
    (void)waitpid(app->ash_pid, &wst, 0);
    app->ash_pid = -1;
}

/* ── Main windowed runtime entry ──────────────────────────────────── */

int terminal_wm_run(const terminal_wm_config_t *cfg, const term_font_t *font)
{
    if (!font || font->width == 0u || font->height == 0u) return 1;

    term_wm_app_t *app = (term_wm_app_t *)calloc(1, sizeof(*app));
    if (!app) return 1;

    int rc = 1;
    app->font = font;
    app->pty_fd = -1;
    app->ash_pid = -1;
    app->probe_path = cfg ? cfg->probe_path : NULL;

    uint32_t init_w = (cfg && cfg->width  > 0u) ? cfg->width  : DEFAULT_WIDTH;
    uint32_t init_h = (cfg && cfg->height > 0u) ? cfg->height : DEFAULT_HEIGHT;
    if (init_w < font->width)       init_w = font->width;
    if (init_h < font->height)      init_h = font->height;
    if (init_w > WM_MAX_SURFACE_DIM) init_w = WM_MAX_SURFACE_DIM;
    if (init_h > WM_MAX_SURFACE_DIM) init_h = WM_MAX_SURFACE_DIM;
    app->width = init_w;
    app->height = init_h;

    const char *sock_path = (cfg && cfg->socket_path && cfg->socket_path[0])
        ? cfg->socket_path : getenv("WM_SOCKET");
    if (!sock_path || !sock_path[0]) sock_path = DEFAULT_WM_SOCKET;

    char title_buf[96];
    uint32_t instance = cfg ? cfg->instance : 0u;
    term_wm_format_title(cfg ? cfg->title : NULL, instance, title_buf, sizeof(title_buf));
    const char *title = title_buf;
    app->instance = instance;
    ui_seed_t seed = cfg ? cfg->seed : UI_SEED_SAGE;
    int dark = (cfg && cfg->dark == 0) ? 0 : 1;
    app->theme_pinned_by_cli = cfg ? cfg->theme_pinned_by_cli : false;
    term_wm_theme_resolve(seed, dark, &app->theme);

    g_wm_stop = 0;
    signal(SIGPIPE, SIG_IGN);
    signal(SIGINT, on_wm_stop);
    signal(SIGTERM, on_wm_stop);

    wm_callbacks_t cbs;
    memset(&cbs, 0, sizeof(cbs));
    cbs.on_configure      = on_wm_configure;
    cbs.on_key            = on_wm_key;
    cbs.on_pointer        = on_wm_pointer;
    cbs.on_focus          = on_wm_focus;
    cbs.on_close          = on_wm_close;
    cbs.on_error          = on_wm_error;
    cbs.on_disconnect     = on_wm_disconnect;
    cbs.on_clipboard_data = on_wm_clipboard_data;
    cbs.on_output_scale   = on_wm_output_scale;
    cbs.on_theme_changed  = on_wm_theme_changed;

    app->client = wm_connect(sock_path, &cbs, app);
    if (!app->client) {
        goto cleanup;
    }

    wm_screen_info_t sinfo;
    memset(&sinfo, 0, sizeof(sinfo));
    (void)wm_client_get_screen_info(app->client, &sinfo);
    app->wm_scale_pct = wm_scale_is_valid(sinfo.scale_pct) ? sinfo.scale_pct : WM_SCALE_PCT_100;
    app->local_zoom_steps = 0;

    const term_font_t *init_font = term_font_for_scale(app->wm_scale_pct);
    if (init_font) {
        app->font = init_font;
    }
    app->phys_w = wm_scale_to_phys_u32(init_w, app->wm_scale_pct);
    app->phys_h = wm_scale_to_phys_u32(init_h, app->wm_scale_pct);
    if (app->phys_w > WM_MAX_SURFACE_DIM) app->phys_w = WM_MAX_SURFACE_DIM;
    if (app->phys_h > WM_MAX_SURFACE_DIM) app->phys_h = WM_MAX_SURFACE_DIM;

    app->surface = wm_surface_create_scaled(app->client, init_w, init_h,
                                            app->wm_scale_pct,
                                            WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE,
                                            title);
    if (!app->surface) {
        goto cleanup;
    }

    uint32_t init_text_w = term_wm_render_text_width(app->phys_w, app->font->width);
    int init_cols = (int)(init_text_w / app->font->width);
    int init_rows = (int)(app->phys_h / app->font->height);
    if (init_cols < 1) init_cols = 1;
    if (init_rows < 1) init_rows = 1;

    term_core_init(&app->core, init_rows, init_cols);
    if (!app->core.main_buf || !app->core.alt_buf || !app->core.dirty) {
        goto cleanup;
    }
    if (term_core_set_scrollback_cap(&app->core, TERM_WM_SCROLLBACK_LINES) != 0) {
        goto cleanup;
    }
    term_core_set_osc52_cb(&app->core, on_term_osc52, app);
    term_core_set_scale_cb(&app->core, on_term_osc_scale, app);

    if (!term_wm_render_init(&app->render, app->font, &app->core, app->phys_w, app->phys_h,
                             app->theme.fg, app->theme.bg, app->theme.cursor_unfocused_fg)) {
        goto cleanup;
    }
    term_wm_render_set_theme(&app->render, &app->theme);
    app->focused = true;
    term_wm_render_set_focused(&app->render, true);

    /* Allocate PTY master and resolve unique slave path via ptsname_r(). */
    app->pty_fd = open("/dev/ptmx", O_RDWR);
    if (app->pty_fd < 0 || ptsname_r(app->pty_fd, app->pty_path, sizeof(app->pty_path)) != 0) {
        goto cleanup;
    }

    (void)send_pty_winsize(app);

    /* Create sync_pipe so child opens slave AFTER setsid() + TIOCSCTTY before
     * parent reads/writes PTY master or queries TIOCGPGRP. */
    int sync_pipe[2] = { -1, -1 };
    if (pipe(sync_pipe) != 0) {
        goto cleanup;
    }

    struct stat st;
    bool has_busybox = (stat(BUSYBOX_PATH, &st) == 0);
    const char *exec_cmd = (cfg && cfg->exec_cmd && cfg->exec_cmd[0]) ? cfg->exec_cmd : NULL;

    pid_t pid = fork();
    if (pid < 0) {
        close(sync_pipe[0]);
        close(sync_pipe[1]);
        goto cleanup;
    }

    if (pid == 0) {
        close(sync_pipe[0]);
        (void)setsid();
        int slave = open(app->pty_path, O_RDWR);
        if (slave < 0) {
            char err_tag = 'E';
            (void)write(sync_pipe[1], &err_tag, 1u);
            _exit(127);
        }
        (void)ioctl(slave, TIOCSCTTY, 0);
        (void)dup2(slave, 0);
        (void)dup2(slave, 1);
        (void)dup2(slave, 2);

        char ok_tag = 'O';
        (void)write(sync_pipe[1], &ok_tag, 1u);

        /* Explicitly sweep fd 3..63 because kernel exec does not enforce FD_CLOEXEC. */
        for (int fd = 3; fd < CHILD_FD_SWEEP_MAX; ++fd) {
            close(fd);
        }

        signal(SIGINT, SIG_DFL);
        signal(SIGQUIT, SIG_DFL);
        signal(SIGTSTP, SIG_DFL);
        signal(SIGTTIN, SIG_DFL);
        signal(SIGTTOU, SIG_DFL);
        signal(SIGTERM, SIG_DFL);
        signal(SIGPIPE, SIG_DFL);

        if (exec_cmd) {
            char *argv_cmd[] = { (char *)"sh", (char *)"-c", (char *)exec_cmd, NULL };
            exec(SH_PATH, argv_cmd, environ);
        } else {
            const char *shell_path = has_busybox ? BUSYBOX_PATH : SH_PATH;
            char *argv_sh[] = { (char *)(has_busybox ? "-ash" : "-sh"), NULL };
            exec(shell_path, argv_sh, environ);
        }
        _exit(127);
    }

    /* Parent: wait for child setsid() + TIOCSCTTY handshake. */
    close(sync_pipe[1]);
    char sync_tag = 0;
    ssize_t sr = -1;
    do {
        sr = read(sync_pipe[0], &sync_tag, 1u);
    } while (sr < 0 && errno == EINTR);
    close(sync_pipe[0]);

    if (sr != 1 || sync_tag != 'O') {
        int wst = 0;
        (void)waitpid(pid, &wst, 0);
        goto cleanup;
    }

    app->ash_pid = pid;

    int fl = fcntl(app->pty_fd, F_GETFL, 0);
    if (fl >= 0) {
        (void)fcntl(app->pty_fd, F_SETFL, fl | O_NONBLOCK);
    }

    /* Initial full-frame present + flush so WM maps the window immediately. */
    uint64_t last_present_ms = 0u;
    app->dirty_pending = true;
    app->immediate_present = true;
    try_present_frame(app, &last_present_ms);
    write_app_probe(app);

    uint8_t pty_rx_buf[2048];
    int wm_fd = wm_client_get_fd(app->client);

    while (!app->close_requested && !app->disconnected && !app->shell_exited && !g_wm_stop) {
        if (wm_client_has_pending_tx(app->client)) {
            (void)wm_client_flush(app->client);
        }

        struct pollfd fds[2];
        fds[0].fd = wm_fd;
        fds[0].events = POLLIN | (wm_client_has_pending_tx(app->client) ? POLLOUT : 0);
        fds[0].revents = 0;

        fds[1].fd = app->pty_fd;
        fds[1].events = POLLIN | (app->pty_tx_len > 0u ? POLLOUT : 0);
        fds[1].revents = 0;

        int timeout_ms = 250;
        if (app->immediate_present) {
            timeout_ms = 0;
        } else if (app->dirty_pending || app->commit_backpressure) {
            uint64_t now = monotonic_ms();
            uint64_t elapsed = (now >= last_present_ms) ? (now - last_present_ms) : FRAME_INTERVAL_MS;
            timeout_ms = (elapsed >= FRAME_INTERVAL_MS) ? 0 : (int)(FRAME_INTERVAL_MS - elapsed);
        }

        int pr = poll(fds, 2, timeout_ms);
        if (pr < 0 && errno != EINTR) {
            break;
        }

        if (pr > 0) {
            if (fds[0].revents & POLLOUT) {
                (void)wm_client_flush(app->client);
            }
            if (fds[0].revents & (POLLIN | POLLHUP | POLLERR)) {
                if (wm_client_dispatch(app->client) < 0 && !wm_client_is_connected(app->client)) {
                    app->disconnected = true;
                }
                if (app->commit_backpressure) {
                    app->immediate_present = true;
                }
            }
            if (fds[1].revents & POLLOUT) {
                pty_tx_drain(app);
            }
            if (fds[1].revents & (POLLIN | POLLHUP | POLLERR)) {
                for (int reads = 0; reads < 8; ++reads) {
                    ssize_t n = read(app->pty_fd, pty_rx_buf, sizeof(pty_rx_buf));
                    if (n > 0) {
                        bool prev_alt = app->core.alt_active;
                        for (ssize_t i = 0; i < n; ++i) {
                            if (term_core_input(&app->core, pty_rx_buf[i])) {
                                app->dirty_pending = true;
                            }
                        }
                        if (app->core.alt_active != prev_alt) {
                            clear_selection(app);
                            end_scrollbar_drag(app);
                            app->immediate_present = true;
                            app->probe_dirty = true;
                        }
                    } else if (n == 0) {
                        app->shell_exited = true;
                        break;
                    } else {
                        if (errno == EAGAIN) break;
                        if (errno == EINTR) continue;
                        app->shell_exited = true;
                        break;
                    }
                }
            }
        }

        if (app->pending_winsize) {
            (void)send_pty_winsize(app);
        }

        /* Always check cursor/focus state before frame-commit gate (Spec §6.2). */
        if (term_wm_render_cursor_update(&app->render)) {
            app->dirty_pending = true;
        }

        if (app->dirty_pending || app->commit_backpressure) {
            uint64_t now = monotonic_ms();
            uint64_t elapsed = (now >= last_present_ms) ? (now - last_present_ms) : FRAME_INTERVAL_MS;
            if (app->immediate_present || elapsed >= FRAME_INTERVAL_MS) {
                try_present_frame(app, &last_present_ms);
            }
        }

        if (app->probe_dirty) {
            write_app_probe(app);
        }
    }

    if (app->shell_exited && !app->disconnected && (app->dirty_pending || term_wm_render_has_damage(&app->render))) {
        try_present_frame(app, &last_present_ms);
    }

    write_app_probe(app);
    rc = 0;

cleanup:
    teardown_child_and_pty(app);
    if (app->surface) {
        wm_surface_destroy(app->surface);
        app->surface = NULL;
    }
    if (app->client) {
        (void)wm_client_flush(app->client);
        wm_disconnect(app->client);
        app->client = NULL;
    }
    term_wm_render_free(&app->render);
    term_core_free(&app->core);
    free(app);
    return rc;
}
