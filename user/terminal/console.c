/* console.elf — OS01 userspace fullscreen TUI console (libterm + libgfx)
 *
 * Keyboard path: open /dev/tty BEFORE ctty set -> CTTY_NONE -> phys TTY
 *   kbd IRQ -> kbd_tty ring buffer -> /dev/tty fd -> console.elf -> PTY master -> ash
 *
 * Ash output path: ash -> PTY slave -> pipe -> PTY master fd -> console.elf -> libgfx
 *
 * Zero libwm / libui_theme dependency: links only libterm.a, libgfx.so, libm.so, libc.so.
 */

#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <unistd.h>
#include <stdlib.h>     // environ
#include <string.h>
#include <signal.h>
#include <errno.h>
#include <poll.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <termios.h>
#include <time.h>
#include <gfx.h>
#include <uapi/fb.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>

#include "terminal_core.h"
#include "terminal_display.h"
#include "terminal_fonts.h"
#include "terminal_pty.h"
#include "terminal_render.h"
#include "terminal_scale.h"
#include "user_log.h"

#define BUSYBOX_PATH "/bin/busybox"
#define SH_PATH      "/bin/sh"
#define FRAME_INTERVAL_MS 33
#define MAX_PRESENT_FAILURES 5

#define DEFAULT_TTY_CTL_SOCKET "/tmp/terminal-tty1.sock"

// ── Console state ───────────────────────────────────────────
// console.c owns: fb_fd (parent lifetime), the PTY session (via libterm.a),
// the core storage, and final cleanup. terminal_display.c only drives the
// gfx view/renderer.
static struct fb_state fb_st;
static const term_font_t *font;
static uint32_t cur_scale_pct = TERM_SCALE_PCT_100;
static uint32_t fg = 0xFFFFFFFF, bg = 0x00000000;
static term_core_t core;
static terminal_display_t disp;
static term_pty_t g_pty;
static uint64_t g_now_ms_for_scale = 0;

static uint64_t term_now_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000ull + (uint64_t)(ts.tv_nsec / 1000000L);
}

// ═══════════════════════════════════════════════════════════
//  Input handler (dual-mode: cooked / raw)
// ═══════════════════════════════════════════════════════════

static void handle_input(char *buf, int n, term_pty_t *pty)
{
    if (!pty || pty->master_fd < 0) return;
    bool raw_cr = false;
    struct termios tio;
    if (tcgetattr(pty->master_fd, &tio) == 0 && !(tio.c_iflag & ICRNL))
        raw_cr = true;

    for (int i = 0; i < n; i++) {
        char c = buf[i];
        if (c == '\n' && raw_cr)
            c = '\r';
        (void)term_pty_write(pty, &c, 1u);
    }
}

static void serial_msg(int serial_fd, const char *msg)
{
    if (serial_fd >= 0) write(serial_fd, msg, strlen(msg));
}

// exec() must not hand the console's SIG_IGN disposition to the fallback shell:
// POSIX keeps ignored signals across exec, and BusyBox ash treats an
// inherited SIG_IGN on SIGINT as permanent (S_HARD_IGN), disabling ^C.
static int exec_shell(const char *path, char **argv)
{
    signal(SIGINT, SIG_DFL);
    signal(SIGQUIT, SIG_DFL);
    signal(SIGTSTP, SIG_DFL);
    signal(SIGTTIN, SIG_DFL);
    signal(SIGTTOU, SIG_DFL);
    return exec(path, argv, environ);
}

// Child pre-exec hook: close parent's gfx handle before execing the shell.
static void on_child_before_exec(void *ctx)
{
    terminal_display_t *d = (terminal_display_t *)ctx;
    if (d && d->gfx) {
        gfx_close(d->gfx);
        d->gfx = NULL;
    }
}

// Deliver the current view geometry to the PTY master (4 winsize fields).
// Returns 0 on success (pending cleared) or -1 (still pending, caller retries).
static int send_winsize(term_pty_t *pty)
{
    unsigned short r, c, x, y;
    if (!terminal_display_winsize(&disp, &r, &c, &x, &y)) return 0;
    if (term_pty_resize(pty, (uint16_t)c, (uint16_t)r, (uint16_t)x, (uint16_t)y) != 0)
        return -1;
    disp.pending_winsize = false;
    return 0;
}

static int apply_fullscreen_scale(uint32_t target_pct, uint64_t now_ms, term_pty_t *pty)
{
    if (!term_scale_is_valid(target_pct)) {
        errno = EINVAL;
        return -1;
    }
    const term_font_t *nf = term_font_for_scale(target_pct);
    if (!nf) {
        errno = EINVAL;
        return -1;
    }
    if (terminal_display_set_font(&disp, nf, now_ms) != 0) {
        return -1;
    }
    font = nf;
    cur_scale_pct = target_pct;
    if (pty && pty->master_fd >= 0) {
        (void)send_winsize(pty);
    }
    return 0;
}

static void on_fullscreen_osc_scale(term_scale_req_kind_t kind, uint32_t pct, void *ctx)
{
    (void)ctx;
    uint32_t target = cur_scale_pct;
    switch (kind) {
    case TERM_SCALE_REQ_SET:   target = pct; break;
    case TERM_SCALE_REQ_UP:    target = term_scale_step(cur_scale_pct, 1); break;
    case TERM_SCALE_REQ_DOWN:  target = term_scale_step(cur_scale_pct, -1); break;
    case TERM_SCALE_REQ_RESET: target = TERM_SCALE_PCT_100; break;
    }
    (void)apply_fullscreen_scale(target, g_now_ms_for_scale, &g_pty);
}

static int open_ctl_socket(const char *path)
{
    if (!path || !path[0]) return -1;
    struct sockaddr_un addr;
    size_t plen = strlen(path);
    if (plen >= sizeof(addr.sun_path)) return -1;
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    unlink(path);
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, path, plen + 1u);
    if (bind(fd, (const struct sockaddr *)&addr, sizeof(addr)) != 0 ||
        listen(fd, 4) != 0) {
        close(fd);
        return -1;
    }
    (void)chmod(path, 0600);
    return fd;
}

static void handle_ctl_connection(int listen_fd, uint64_t now_ms, term_pty_t *pty)
{
    for (;;) {
        int cfd = accept(listen_fd, NULL, NULL);
        if (cfd < 0) {
            break;
        }
        /* Bounded non-blocking / short-poll read of one command line. */
        struct pollfd pfd = { .fd = cfd, .events = POLLIN };
        char req[64];
        size_t rlen = 0;
        while (rlen + 1u < sizeof(req)) {
            int pr = poll(&pfd, 1, 50);
            if (pr <= 0 || !(pfd.revents & POLLIN)) break;
            ssize_t n = read(cfd, req + rlen, sizeof(req) - 1u - rlen);
            if (n <= 0) break;
            rlen += (size_t)n;
            if (memchr(req, '\n', rlen) != NULL) break;
        }
        req[rlen] = '\0';
        while (rlen > 0 && (req[rlen - 1u] == '\n' || req[rlen - 1u] == '\r' || req[rlen - 1u] == ' ')) {
            req[--rlen] = '\0';
        }

        char resp[96];
        int rsz = 0;
        if (strcmp(req, "get") == 0) {
            rsz = snprintf(resp, sizeof(resp), "ok %u %dx%d\n",
                           cur_scale_pct, core.cols, core.rows);
        } else if (strncmp(req, "scale ", 6u) == 0) {
            const char *arg = req + 6u;
            uint32_t target = 0u;
            bool ok_arg = true;
            if (strcmp(arg, "up") == 0) {
                target = term_scale_step(cur_scale_pct, 1);
            } else if (strcmp(arg, "down") == 0) {
                target = term_scale_step(cur_scale_pct, -1);
            } else if (strcmp(arg, "reset") == 0) {
                target = TERM_SCALE_PCT_100;
            } else if (!term_scale_parse(arg, &target)) {
                ok_arg = false;
            }
            if (!ok_arg) {
                rsz = snprintf(resp, sizeof(resp), "err invalid_scale\n");
            } else if (apply_fullscreen_scale(target, now_ms, pty) != 0) {
                rsz = snprintf(resp, sizeof(resp), "err apply_failed\n");
            } else {
                rsz = snprintf(resp, sizeof(resp), "ok %u %dx%d\n",
                               cur_scale_pct, core.cols, core.rows);
            }
        } else {
            rsz = snprintf(resp, sizeof(resp), "err bad_cmd\n");
        }
        if (rsz > 0) {
            (void)write(cfd, resp, (size_t)rsz);
        }
        close(cfd);
    }
}

int main(int argc, char **argv)
{
    const char *ctl_socket_path = DEFAULT_TTY_CTL_SOCKET;

    const char *env_scale = getenv("OS01_SCALE");
    if (env_scale && env_scale[0] != '\0') {
        uint32_t parsed = 0;
        if (term_scale_parse(env_scale, &parsed)) {
            cur_scale_pct = parsed;
        }
    }

    const char *shell_path = NULL;
    char **shell_argv = NULL;
    char *ash_argv[] = { (char *)"-sh", NULL };
    bool end_opts = false;
    for (int i = 1; i < argc; ++i) {
        const char *arg = argv[i];
        if (!end_opts) {
            if (strcmp(arg, "--") == 0) {
                end_opts = true;
                continue;
            } else if (strcmp(arg, "--scale") == 0 && i + 1 < argc) {
                uint32_t parsed = 0;
                if (term_scale_parse(argv[++i], &parsed)) {
                    cur_scale_pct = parsed;
                }
                continue;
            } else if (strcmp(arg, "--ctl-socket") == 0 && i + 1 < argc) {
                ctl_socket_path = argv[++i];
                continue;
            } else if (strcmp(arg, "--fullscreen") == 0) {
                /* Accepted for compatibility; console is always fullscreen TUI. */
                continue;
            } else if (arg[0] == '-') {
                /* Unknown option: preserve legacy ignore behavior. */
                continue;
            }
        }
        /* First positional argument is the direct-exec target program; the
         * remaining argv entries (including NULL) are passed unchanged. */
        shell_path = arg;
        shell_argv = &argv[i];
        break;
    }

    term_pty_init(&g_pty);

    if (!shell_path) {
        struct stat st;
        bool has_busybox = (stat(BUSYBOX_PATH, &st) == 0);
        shell_path = has_busybox ? BUSYBOX_PATH : SH_PATH;
        ash_argv[0] = (char *)(has_busybox ? "-ash" : "-sh");
        shell_argv = ash_argv;
    }
    signal(SIGINT, SIG_IGN);

    int serial_fd = open("/dev/serial", O_WRONLY);

    // 1. Open /dev/tty
    int tty_fd = open("/dev/tty", O_RDONLY);
    if (tty_fd < 0) {
        serial_msg(serial_fd, "[console] ERROR: cannot open /dev/tty\r\n");
        exec_shell(shell_path, shell_argv);
        return 1;
    }

    // 2. Validate embedded PSF2 / TTF font for initial scale
    font = term_font_for_scale(cur_scale_pct);
    if (!font) {
        serial_msg(serial_fd, "[console] ERROR: invalid font\r\n");
        dup2(tty_fd, 0); close(tty_fd);
        exec_shell(shell_path, shell_argv);
        return 1;
    }

    // 3. Query framebuffer state (geometry + mode generation). fb_fd stays
    //    open for the whole console lifetime to detect mode switches.
    int fb_fd = open("/dev/fb", O_RDWR);
    if (fb_fd < 0) {
        serial_msg(serial_fd, "[console] ERROR: cannot open /dev/fb\r\n");
        dup2(tty_fd, 0); close(tty_fd);
        exec_shell(shell_path, shell_argv);
        return 1;
    }

    if (ioctl(fb_fd, FBIOGET_STATE, &fb_st) < 0 ||
        fb_st.info.width == 0 || fb_st.info.height == 0) {
        serial_msg(serial_fd, "[console] ERROR: invalid /dev/fb state\r\n");
        close(fb_fd);
        dup2(tty_fd, 0); close(tty_fd);
        exec_shell(shell_path, shell_argv);
        return 1;
    }

    int term_cols = (int)(fb_st.info.width / font->width);
    int term_rows = (int)(fb_st.info.height / font->height);
    if (term_cols <= 0 || term_rows <= 0) {
        serial_msg(serial_fd, "[console] ERROR: non-positive terminal geometry\r\n");
        close(fb_fd);
        dup2(tty_fd, 0); close(tty_fd);
        exec_shell(shell_path, shell_argv);
        return 1;
    }

    // 4. Open 2D graphics view (/dev/gfx0)
    gfx_handle_t *gfx = gfx_open(0, 0, fb_st.info.width, fb_st.info.height);
    if (!gfx) {
        serial_msg(serial_fd, "[console] ERROR: gfx_open failed\r\n");
        close(fb_fd);
        dup2(tty_fd, 0); close(tty_fd);
        exec_shell(shell_path, shell_argv);
        return 1;
    }

    // 5. Initialize terminal core and verify memory buffers
    term_core_init(&core, term_rows, term_cols);
    if (!core.main_buf || !core.alt_buf || !core.dirty) {
        serial_msg(serial_fd, "[console] ERROR: buffer allocation failed\r\n");
        term_core_free(&core);
        gfx_close(gfx);
        close(fb_fd);
        dup2(tty_fd, 0); close(tty_fd);
        exec_shell(shell_path, shell_argv);
        return 1;
    }

    term_core_set_scale_cb(&core, on_fullscreen_osc_scale, NULL);

    terminal_display_init(&disp, gfx, &core, font, &fb_st.info,
                          fb_st.generation, fg, bg);

    // 6. Register fallback role before first present
    if (gfx_register_fallback(disp.gfx) != 0) {
        serial_msg(serial_fd, "[console] ERROR: gfx_register_fallback failed\r\n");
        term_core_free(&core);
        terminal_display_close(&disp);
        close(fb_fd);
        dup2(tty_fd, 0); close(tty_fd);
        exec_shell(shell_path, shell_argv);
        return 1;
    }
    terminal_display_sync_owner(&disp);

    term_render_clear(&disp.render);
    term_core_mark_all_dirty(&core);
    term_render_flush(&disp.render);

    // 7. Initial gfx_present after registering fallback
    if (gfx_present(disp.gfx) != 0) {
        serial_msg(serial_fd, "[console] ERROR: initial gfx_present failed\r\n");
        term_core_free(&core);
        terminal_display_close(&disp);
        close(fb_fd);
        dup2(tty_fd, 0); close(tty_fd);
        exec_shell(shell_path, shell_argv);
        return 1;
    }

    char *buf = (char *)malloc(2048);
    if (!buf) {
        serial_msg(serial_fd, "[console] ERROR: io buffer allocation failed\r\n");
        term_core_free(&core);
        terminal_display_close(&disp);
        close(fb_fd);
        dup2(tty_fd, 0); close(tty_fd);
        exec_shell(shell_path, shell_argv);
        return 1;
    }

    // 8. Spawn PTY + shell via libterm.a
    unsigned short ws_r = 0, ws_c = 0, ws_x = 0, ws_y = 0;
    (void)terminal_display_winsize(&disp, &ws_r, &ws_c, &ws_x, &ws_y);

    term_pty_opts_t pty_opts;
    memset(&pty_opts, 0, sizeof(pty_opts));
    pty_opts.cols = (uint16_t)(ws_c ? ws_c : term_cols);
    pty_opts.rows = (uint16_t)(ws_r ? ws_r : term_rows);
    pty_opts.xpixel = (uint16_t)ws_x;
    pty_opts.ypixel = (uint16_t)ws_y;
    pty_opts.shell_path = shell_path;
    pty_opts.shell_argv = shell_argv;
    pty_opts.nonblock = true;
    pty_opts.before_exec = on_child_before_exec;
    pty_opts.before_exec_ctx = &disp;

    int sp_rc = term_pty_spawn(&pty_opts, &g_pty);
    if (sp_rc != 0) {
        char ebuf[112];
        snprintf(ebuf, sizeof ebuf,
                 "[console] ERROR: term_pty_spawn failed rc=%d\r\n", sp_rc);
        serial_msg(serial_fd, ebuf);
        free(buf);
        term_core_free(&core);
        terminal_display_close(&disp);
        close(fb_fd);
        dup2(tty_fd, 0); close(tty_fd);
        exec_shell(shell_path, shell_argv);
        return 1;
    }

    // Put physical tty_fd into non-ISIG mode while hosting the PTY so Ctrl-C
    // (0x03) / Ctrl-\ / Ctrl-Z pass through to the PTY line discipline instead
    // of signalling dev_tty's foreground process group (pgrp 1).
    struct termios saved_term;
    bool have_saved_term = (ioctl(tty_fd, TCGETS, &saved_term) == 0);
    if (have_saved_term) {
        struct termios raw_term = saved_term;
        raw_term.c_lflag &= ~(tcflag_t)ISIG;
        (void)ioctl(tty_fd, TCSETS, &raw_term);
    }

    disp.pending_winsize = false;
    uint64_t ws_retry_ms = 0;

    int ctl_fd = open_ctl_socket(ctl_socket_path);

    // 9. Main event loop: 30 FPS throttle; poll never blocks longer than
    //    250ms so display recovery / winsize retry always make progress.
    struct pollfd fds[3] = {
        {.fd = tty_fd, .events = POLLIN},
        {.fd = g_pty.master_fd, .events = POLLIN},
        {.fd = ctl_fd, .events = POLLIN}
    };
    nfds_t nfds = (ctl_fd >= 0) ? 3u : 2u;
    uint64_t last_present_ms = 0;
    int present_failures = 0;
    bool dirty_pending = false;
    bool serial_only_logged = false;
    bool done = false;
    bool fatal_exit = false;

#if USER_DEBUG
    uint64_t s_wakeups = 0;
    uint64_t s_presents = 0;
    uint64_t s_iter_begin_ns = 0;
    uint64_t s_iter_sum_ns = 0;
    uint64_t s_iter_max_ns = 0;
    uint64_t s_after_refresh_ns = 0;
    uint64_t s_seg_refresh_sum = 0;
    uint64_t s_seg_refresh_max = 0;
    uint64_t s_seg_present_sum = 0;
    uint64_t s_seg_present_max = 0;
    uint64_t s_stats_period_start_ms = 0;
#endif

    while (!done) {
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        uint64_t now_ms = (uint64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
#if USER_DEBUG
        s_wakeups++;
        s_iter_begin_ns = (uint64_t)now.tv_sec * 1000000000ull + now.tv_nsec;
#endif

        // 0. Display mode recovery
        uint64_t gen_before = disp.generation;
        int rr = terminal_display_refresh(&disp, fb_fd, now_ms);
#if USER_DEBUG
        {
            struct timespec tnow;
            clock_gettime(CLOCK_MONOTONIC, &tnow);
            s_after_refresh_ns = (uint64_t)tnow.tv_sec * 1000000000ull + tnow.tv_nsec;
            uint64_t dt = s_after_refresh_ns - s_iter_begin_ns;
            s_seg_refresh_sum += dt;
            if (dt > s_seg_refresh_max) s_seg_refresh_max = dt;
        }
#endif
        if (rr < 0 && !serial_only_logged) {
            serial_msg(serial_fd, "\r\n[console] graphics unavailable, serial only\r\n");
            serial_only_logged = true;
        }
        if (disp.generation != gen_before || disp.refresh_presented) {
            last_present_ms = now_ms;
            dirty_pending = false;
            present_failures = 0;
        }
        if (disp.pending_winsize && now_ms >= ws_retry_ms) {
            if (send_winsize(&g_pty) != 0) ws_retry_ms = now_ms + TERMINAL_RETRY_MS;
        }

        uint64_t elapsed = now_ms - last_present_ms;

        // 1. Present frame if interval elapsed and view is valid
        if (dirty_pending && elapsed >= FRAME_INTERVAL_MS &&
            !disp.view_stale &&
            !(disp.present_retry_deadline_ms &&
              now_ms < disp.present_retry_deadline_ms)) {
            int prc = terminal_display_present(&disp, now_ms);
#if USER_DEBUG
            {
                struct timespec tnow;
                clock_gettime(CLOCK_MONOTONIC, &tnow);
                uint64_t t = (uint64_t)tnow.tv_sec * 1000000000ull + tnow.tv_nsec;
                uint64_t dt = t - s_after_refresh_ns;
                s_seg_present_sum += dt;
                if (dt > s_seg_present_max) s_seg_present_max = dt;
            }
#endif
            if (prc == 0) {
                last_present_ms = now_ms;
                dirty_pending = false;
                present_failures = 0;
#if USER_DEBUG
                s_presents++;
#endif
            } else if (prc == TERMINAL_PRESENT_SKIPPED) {
                last_present_ms = now_ms;
                present_failures = 0;
            } else {
                int e = errno;
                last_present_ms = now_ms;
                if (terminal_present_errno_classify(e) ==
                        TERMINAL_PRESENT_ERRNO_FATAL &&
                    ++present_failures >= MAX_PRESENT_FAILURES) {
                    serial_msg(serial_fd, "\r\n[console] FATAL: graphics present failed repeatedly, aborting\r\n");
                    fatal_exit = true;
                    sleep(2);
                    break;
                }
            }
        }

        // 2. Compute poll timeout
        int base = -1;
        if (dirty_pending && disp.foreground && !disp.view_stale &&
            !(disp.present_retry_deadline_ms &&
              now_ms < disp.present_retry_deadline_ms)) {
            uint64_t cur_elapsed = now_ms - last_present_ms;
            base = (cur_elapsed < FRAME_INTERVAL_MS) ?
                   (int)(FRAME_INTERVAL_MS - cur_elapsed) : 0;
        }
        int timeout_ms = terminal_display_poll_timeout(&disp, base, now_ms);

#if USER_DEBUG
        {
            struct timespec tnow;
            clock_gettime(CLOCK_MONOTONIC, &tnow);
            uint64_t tnow_ns = (uint64_t)tnow.tv_sec * 1000000000ull + tnow.tv_nsec;
            uint64_t dt = tnow_ns - s_iter_begin_ns;
            s_iter_sum_ns += dt;
            if (dt > s_iter_max_ns) s_iter_max_ns = dt;
        }
#endif
        g_now_ms_for_scale = now_ms;
        int pr = poll(fds, nfds, timeout_ms);
        if (pr < 0) {
            if (errno == EINTR) continue;
            char perr[96];
            snprintf(perr, sizeof perr,
                     "[console] WARN: poll failed errno=%d\r\n", errno);
            serial_msg(serial_fd, perr);
            break;
        }

#if USER_DEBUG
        if (s_stats_period_start_ms == 0) s_stats_period_start_ms = now_ms;
        if (now_ms - s_stats_period_start_ms >= 1000) {
            uint64_t w = s_wakeups;
            uint64_t avg_iter_ns = w ? (s_iter_sum_ns / w) : 0;
            uint64_t avg_refresh_ns = w ? (s_seg_refresh_sum / w) : 0;
            uint64_t avg_rest_ns    = (avg_iter_ns > avg_refresh_ns)
                                    ? (avg_iter_ns - avg_refresh_ns) : 0;
            uint64_t p = s_presents;
            uint64_t avg_present_ns = p ? (s_seg_present_sum / p) : 0;
            char sbuf[192];
            int sl = snprintf(sbuf, sizeof sbuf,
                "[term-probe] wakes/s=%llu presents/s=%llu "
                "iter_avg_us=%llu iter_max_us=%llu "
                "refresh_avg_us=%llu refresh_max_us=%llu "
                "rest_avg_us=%llu "
                "present_avg_us=%llu present_max_us=%llu\r\n",
                (unsigned long long)w,
                (unsigned long long)s_presents,
                (unsigned long long)(avg_iter_ns / 1000),
                (unsigned long long)(s_iter_max_ns / 1000),
                (unsigned long long)(avg_refresh_ns / 1000),
                (unsigned long long)(s_seg_refresh_max / 1000),
                (unsigned long long)(avg_rest_ns / 1000),
                (unsigned long long)(avg_present_ns / 1000),
                (unsigned long long)(s_seg_present_max / 1000));
            if (sl > 0) log_debug("%s", sbuf);
            s_wakeups = 0;
            s_presents = 0;
            s_iter_sum_ns = 0;
            s_iter_max_ns = 0;
            s_seg_refresh_sum = 0;
            s_seg_refresh_max = 0;
            s_seg_present_sum = 0;
            s_seg_present_max = 0;
            s_stats_period_start_ms = now_ms;
        }
#endif

        // 3. Process keyboard input
        if (fds[0].revents & POLLIN) {
            int n = read(tty_fd, buf, 2048);
            if (n > 0) {
                handle_input(buf, n, &g_pty);
            }
        }

        // 4. Process PTY master output (eager drain collapses burst writes)
        if (fds[1].revents & (POLLIN | POLLHUP | POLLERR)) {
            int drain_count = 0;
            const int MAX_DRAIN_CHUNKS = 32;
            bool shell_exited = false;

            while (drain_count < MAX_DRAIN_CHUNKS) {
                ssize_t n = term_pty_read(&g_pty, buf, 2048u);
                if (n > 0) {
                    for (ssize_t i = 0; i < n; i++) {
                        if (term_core_input(&core, (uint8_t)buf[i])) dirty_pending = true;
                    }
                    if (serial_fd >= 0) write(serial_fd, buf, (size_t)n);
                    drain_count++;
                } else if (n == 0) {
                    break;
                } else if (n == -EPIPE) {
                    serial_msg(serial_fd,
                        "[console] WARN: pty master EOF, shell exited\r\n");
                    shell_exited = true;
                    break;
                } else {
                    char rerr[96];
                    snprintf(rerr, sizeof rerr,
                             "[console] WARN: pty master read rc=%zd\r\n", n);
                    serial_msg(serial_fd, rerr);
                    shell_exited = true;
                    break;
                }
            }

            if (term_render_cursor_update(&disp.render)) dirty_pending = true;
            if (shell_exited) break;
        }

        // 5. Process runtime scale control socket commands
        if (ctl_fd >= 0 && (fds[2].revents & POLLIN)) {
            handle_ctl_connection(ctl_fd, term_now_ms(), &g_pty);
            dirty_pending = true;
        }
    }

    // 10. Teardown
    if (!fatal_exit && !disp.serial_only && disp.gfx && disp.foreground) {
        term_render_clear(&disp.render);
        gfx_present(disp.gfx);
    }
    term_pty_close(&g_pty);
    if (g_pty.exited) {
        char wbuf[112];
        if (WIFEXITED(g_pty.exit_status))
            snprintf(wbuf, sizeof wbuf,
                     "[console] WARN: ash exited code=%d\r\n",
                     WEXITSTATUS(g_pty.exit_status));
        else if (WIFSIGNALED(g_pty.exit_status))
            snprintf(wbuf, sizeof wbuf,
                     "[console] WARN: ash killed by signal %d\r\n",
                     WTERMSIG(g_pty.exit_status));
        else
            snprintf(wbuf, sizeof wbuf,
                     "[console] WARN: ash wait status=%#x\r\n",
                     g_pty.exit_status);
        serial_msg(serial_fd, wbuf);
    }
    if (ctl_fd >= 0) {
        close(ctl_fd);
        if (ctl_socket_path && ctl_socket_path[0]) {
            unlink(ctl_socket_path);
        }
    }
    term_core_free(&core);
    terminal_display_close(&disp);
    close(fb_fd);
    if (have_saved_term)
        (void)ioctl(tty_fd, TCSETS, &saved_term);
    close(tty_fd);
    if (serial_fd >= 0) close(serial_fd);
    free(buf);
    return 0;
}
