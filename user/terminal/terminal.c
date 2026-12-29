/* terminal.elf — OS01 userspace VT100 terminal emulator (libgfx backend)
 *
 * Keyboard path: open /dev/tty BEFORE ctty set → CTTY_NONE → phys TTY
 *   kbd IRQ → kbd_tty ring buffer → /dev/tty fd → terminal.elf → PTY master → ash
 *
 * Ash output path: ash → PTY slave → pipe → PTY master fd → terminal.elf → libgfx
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
#include <sys/stat.h>   // struct winsize (TIOCSWINSZ target)
#include <termios.h>
#include <time.h>
#include <gfx.h>
#include "terminal_core.h"
#include "terminal_render.h"
#include <pty.h>
#include "terminal_display.h"
#include "terminal_fonts.h"
#include "terminal_wm.h"
#include "user_log.h"
#include <uapi/fb.h>
#include <wm/wm_scale.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>

#define BUSYBOX_PATH "/bin/busybox"
#define SH_PATH      "/bin/sh"
#define FRAME_INTERVAL_MS 33
#define MAX_PRESENT_FAILURES 5

#define DEFAULT_TTY_CTL_SOCKET "/tmp/terminal-tty1.sock"

// ── Terminal state ──────────────────────────────────────────
// terminal.c owns: fb_fd (parent lifetime), the PTY, ash, the core storage and
// the final cleanup.  terminal_display.c only drives the gfx view/renderer.
static struct fb_state fb_st;
static const term_font_t *font;
static uint32_t cur_scale_pct = WM_SCALE_PCT_100;
static uint32_t fg = 0xFFFFFFFF, bg = 0x00000000;
static term_core_t core;
static terminal_display_t disp;
static int g_pty_fd_for_scale = -1;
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

static void handle_input(char *buf, int n, int pty_fd, int ash_pid)
{
    (void)ash_pid;
    bool raw_cr = false;
    struct termios tio;
    if (tcgetattr(pty_fd, &tio) == 0 && !(tio.c_iflag & ICRNL))
        raw_cr = true;

    for (int i = 0; i < n; i++) {
        char c = buf[i];
        if (c == '\n' && raw_cr)
            c = '\r';
        write(pty_fd, &c, 1);
    }
}

// ═══════════════════════════════════════════════════════════
//  Main
// ═══════════════════════════════════════════════════════════

static void serial_msg(int serial_fd, const char *msg)
{
    if (serial_fd >= 0) write(serial_fd, msg, strlen(msg));
}

// exec() must not hand the terminal's SIG_IGN disposition to the shell:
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

// Deliver the current view geometry to the PTY master (4 winsize fields).
// Returns 0 on success (pending cleared) or -1 (still pending, caller retries).
static int send_winsize(int pty_fd)
{
    struct winsize ws;
    unsigned short r, c, x, y;
    if (!terminal_display_winsize(&disp, &r, &c, &x, &y)) return 0;
    ws.ws_row = r; ws.ws_col = c; ws.ws_xpixel = x; ws.ws_ypixel = y;
    if (ioctl(pty_fd, TIOCSWINSZ, &ws) < 0) return -1;
    disp.pending_winsize = false;
    return 0;
}

static int apply_fullscreen_scale(uint32_t target_pct, uint64_t now_ms, int pty_fd)
{
    if (!wm_scale_is_valid(target_pct)) {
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
    if (pty_fd >= 0) {
        (void)send_winsize(pty_fd);
    }
    return 0;
}

static void on_fullscreen_osc_scale(term_scale_req_kind_t kind, uint32_t pct, void *ctx)
{
    (void)ctx;
    uint32_t target = cur_scale_pct;
    switch (kind) {
    case TERM_SCALE_REQ_SET:   target = pct; break;
    case TERM_SCALE_REQ_UP:    target = wm_scale_step(cur_scale_pct, 1); break;
    case TERM_SCALE_REQ_DOWN:  target = wm_scale_step(cur_scale_pct, -1); break;
    case TERM_SCALE_REQ_RESET: target = WM_SCALE_PCT_100; break;
    }
    (void)apply_fullscreen_scale(target, g_now_ms_for_scale, g_pty_fd_for_scale);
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

static void handle_ctl_connection(int listen_fd, uint64_t now_ms, int pty_fd)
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
                target = wm_scale_step(cur_scale_pct, 1);
            } else if (strcmp(arg, "down") == 0) {
                target = wm_scale_step(cur_scale_pct, -1);
            } else if (strcmp(arg, "reset") == 0) {
                target = WM_SCALE_PCT_100;
            } else if (!wm_scale_parse(arg, &target)) {
                ok_arg = false;
            }
            if (!ok_arg) {
                rsz = snprintf(resp, sizeof(resp), "err invalid_scale\n");
            } else if (apply_fullscreen_scale(target, now_ms, pty_fd) != 0) {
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
    /* Parse CLI arguments BEFORE installing signal(SIGINT, SIG_IGN) so
     * --winch-probe and windowed mode own their own signal disposition. */
    bool force_windowed = false;
    bool force_fullscreen = false;
    const char *ctl_socket_path = DEFAULT_TTY_CTL_SOCKET;
    terminal_wm_config_t wm_cfg;
    memset(&wm_cfg, 0, sizeof(wm_cfg));
    wm_cfg.seed = UI_SEED_SAGE;
    wm_cfg.dark = 1;
    const char *env_seed = getenv("OS01_THEME_SEED");
    if (env_seed && env_seed[0] != '\0') {
        (void)term_wm_theme_parse_seed(env_seed, &wm_cfg.seed);
    }
    const char *env_dark = getenv("OS01_THEME_DARK");
    if (env_dark && env_dark[0] != '\0') {
        wm_cfg.dark = (env_dark[0] == '0') ? 0 : 1;
    }

    const char *env_scale = getenv("OS01_SCALE");
    if (env_scale && env_scale[0] != '\0') {
        uint32_t parsed = 0;
        if (wm_scale_parse(env_scale, &parsed)) {
            cur_scale_pct = parsed;
        }
    }

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--winch-probe") == 0) {
            if (i + 2 >= argc) return 2;
            return terminal_winch_probe_run(argv[i + 1], atoi(argv[i + 2]));
        } else if (strcmp(argv[i], "--windowed") == 0) {
            force_windowed = true;
        } else if (strcmp(argv[i], "--fullscreen") == 0) {
            force_fullscreen = true;
        } else if (strcmp(argv[i], "--socket") == 0 && i + 1 < argc) {
            wm_cfg.socket_path = argv[++i];
            force_windowed = true;
        } else if (strcmp(argv[i], "--width") == 0 && i + 1 < argc) {
            wm_cfg.width = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--height") == 0 && i + 1 < argc) {
            wm_cfg.height = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--title") == 0 && i + 1 < argc) {
            wm_cfg.title = argv[++i];
        } else if (strcmp(argv[i], "--exec") == 0 && i + 1 < argc) {
            wm_cfg.exec_cmd = argv[++i];
        } else if (strcmp(argv[i], "--probe") == 0 && i + 1 < argc) {
            wm_cfg.probe_path = argv[++i];
        } else if (strcmp(argv[i], "--scale") == 0 && i + 1 < argc) {
            uint32_t parsed = 0;
            if (wm_scale_parse(argv[++i], &parsed)) {
                cur_scale_pct = parsed;
            }
        } else if (strcmp(argv[i], "--ctl-socket") == 0 && i + 1 < argc) {
            ctl_socket_path = argv[++i];
        } else if (strcmp(argv[i], "--seed") == 0 && i + 1 < argc) {
            if (term_wm_theme_parse_seed(argv[++i], &wm_cfg.seed)) {
                wm_cfg.theme_pinned_by_cli = true;
            }
        } else if (strcmp(argv[i], "--dark") == 0 && i + 1 < argc) {
            wm_cfg.dark = (strcmp(argv[++i], "0") == 0) ? 0 : 1;
            wm_cfg.theme_pinned_by_cli = true;
        } else if (strcmp(argv[i], "--light") == 0) {
            wm_cfg.dark = 0;
            wm_cfg.theme_pinned_by_cli = true;
        } else if (strcmp(argv[i], "--instance") == 0 && i + 1 < argc) {
            wm_cfg.instance = (uint32_t)strtoul(argv[++i], NULL, 10);
        }
    }

    const char *env_wm_sock = getenv("WM_SOCKET");
    bool use_windowed = !force_fullscreen &&
        (force_windowed || (env_wm_sock && env_wm_sock[0] != '\0'));

    if (use_windowed) {
        const term_font_t *wm_font = term_font_for_scale(WM_SCALE_PCT_100);
        if (!wm_font) {
            return 1;
        }
        return terminal_wm_run(&wm_cfg, wm_font);
    }

    struct stat st;
    bool has_busybox = (stat(BUSYBOX_PATH, &st) == 0);
    const char *shell_path = has_busybox ? BUSYBOX_PATH : SH_PATH;
    char *ash_argv[] = { has_busybox ? "-ash" : "-sh", NULL };
    signal(SIGINT, SIG_IGN);

    int serial_fd = open("/dev/serial", O_WRONLY);

    // 1. Open /dev/tty
    int tty_fd = open("/dev/tty", O_RDONLY);
    if (tty_fd < 0) {
        serial_msg(serial_fd, "[terminal] ERROR: cannot open /dev/tty\r\n");
        exec_shell(shell_path, ash_argv);
        return 1;
    }

    // 2. Validate embedded PSF2 font for initial scale
    font = term_font_for_scale(cur_scale_pct);
    if (!font) {
        serial_msg(serial_fd, "[terminal] ERROR: invalid embedded PSF2 font\r\n");
        dup2(tty_fd, 0); close(tty_fd);
        exec_shell(shell_path, ash_argv);
        return 1;
    }

    // 3. Query framebuffer state (geometry + mode generation).  fb_fd stays
    //    open for the whole terminal lifetime: it is used to detect mode
    //    switches; the ash child closes its copy.
    int fb_fd = open("/dev/fb", O_RDWR);
    if (fb_fd < 0) {
        serial_msg(serial_fd, "[terminal] ERROR: cannot open /dev/fb\r\n");
        dup2(tty_fd, 0); close(tty_fd);
        exec_shell(shell_path, ash_argv);
        return 1;
    }

    if (ioctl(fb_fd, FBIOGET_STATE, &fb_st) < 0 ||
        fb_st.info.width == 0 || fb_st.info.height == 0) {
        serial_msg(serial_fd, "[terminal] ERROR: invalid /dev/fb state\r\n");
        close(fb_fd);
        dup2(tty_fd, 0); close(tty_fd);
        exec_shell(shell_path, ash_argv);
        return 1;
    }

    int term_cols = (int)(fb_st.info.width / font->width);
    int term_rows = (int)(fb_st.info.height / font->height);
    if (term_cols <= 0 || term_rows <= 0) {
        serial_msg(serial_fd, "[terminal] ERROR: non-positive terminal geometry\r\n");
        close(fb_fd);
        dup2(tty_fd, 0); close(tty_fd);
        exec_shell(shell_path, ash_argv);
        return 1;
    }

    // 4. Open 2D graphics view (/dev/gfx0)
    gfx_handle_t *gfx = gfx_open(0, 0, fb_st.info.width, fb_st.info.height);
    if (!gfx) {
        serial_msg(serial_fd, "[terminal] ERROR: gfx_open failed\r\n");
        close(fb_fd); // Do NOT surrender kernel console
        dup2(tty_fd, 0); close(tty_fd);
        exec_shell(shell_path, ash_argv);
        return 1;
    }

    // 5. Initialize terminal core and verify memory buffers
    term_core_init(&core, term_rows, term_cols);
    if (!core.main_buf || !core.alt_buf || !core.dirty) {
        serial_msg(serial_fd, "[terminal] ERROR: buffer allocation failed\r\n");
        term_core_free(&core);
        gfx_close(gfx);
        close(fb_fd);
        dup2(tty_fd, 0); close(tty_fd);
        exec_shell(shell_path, ash_argv);
        return 1;
    }

    term_core_set_scale_cb(&core, on_fullscreen_osc_scale, NULL);

    // From here on the view is owned by `disp` (closed once, via
    // terminal_display_close()).
    terminal_display_init(&disp, gfx, &core, font, &fb_st.info,
                          fb_st.generation, fg, bg);

    // 6. Register fallback role before first present
    if (gfx_register_fallback(disp.gfx) != 0) {
        serial_msg(serial_fd, "[terminal] ERROR: gfx_register_fallback failed\r\n");
        term_core_free(&core);
        terminal_display_close(&disp);
        close(fb_fd);
        dup2(tty_fd, 0); close(tty_fd);
        exec_shell(shell_path, ash_argv);
        return 1;
    }
    terminal_display_sync_owner(&disp);

    term_render_clear(&disp.render);
    term_core_mark_all_dirty(&core);
    term_render_flush(&disp.render);

    // 7. Initial gfx_present after registering fallback
    if (gfx_present(disp.gfx) != 0) {
        serial_msg(serial_fd, "[terminal] ERROR: initial gfx_present failed\r\n");
        term_core_free(&core);
        terminal_display_close(&disp);
        close(fb_fd);
        dup2(tty_fd, 0); close(tty_fd);
        exec_shell(shell_path, ash_argv);
        return 1;
    }

    // 8. Allocate PTY
    int pty_fd = open("/dev/ptmx", O_RDWR);
    if (pty_fd < 0) {
        serial_msg(serial_fd, "[terminal] ERROR: open /dev/ptmx failed\r\n");
        term_core_free(&core); terminal_display_close(&disp); close(fb_fd);
        dup2(tty_fd, 0); close(tty_fd);
        exec_shell(shell_path, ash_argv);
        return 1;
    }
    char slave_path[64];
    if (ptsname_r(pty_fd, slave_path, sizeof(slave_path)) != 0) {
        serial_msg(serial_fd, "[terminal] ERROR: ptsname_r failed\r\n");
        close(pty_fd); term_core_free(&core); terminal_display_close(&disp);
        close(fb_fd);
        dup2(tty_fd, 0); close(tty_fd);
        exec_shell(shell_path, ash_argv);
        return 1;
    }
    int slave = open(slave_path, O_RDWR);
    if (slave < 0) {
        serial_msg(serial_fd, "[terminal] ERROR: open PTY slave failed\r\n");
        close(pty_fd); term_core_free(&core); terminal_display_close(&disp);
        close(fb_fd);
        dup2(tty_fd, 0); close(tty_fd);
        exec_shell(shell_path, ash_argv);
        return 1;
    }

    // 9. Initial window size via the PTY master (failure stays pending and is
    //    retried by the event loop; it never rebuilds the graphics).
    disp.pending_winsize = true;
    uint64_t ws_retry_ms = 0;
    (void)send_winsize(pty_fd);

    char *buf = (char *)malloc(2048);

    // 10. Fork ash
    int ash_pid = buf ? fork() : -1;
    if (ash_pid == 0) {
        gfx_close(disp.gfx);
        dup2(slave, 0); dup2(slave, 1); dup2(slave, 2);
        close(slave); close(pty_fd); close(tty_fd); close(fb_fd);
        int erc = exec_shell(shell_path, ash_argv);
        char ebuf[112];
        snprintf(ebuf, sizeof ebuf,
                 "[terminal] ERROR: exec %s failed rc=%d errno=%d\r\n",
                 shell_path, erc, errno);
        serial_msg(serial_fd, ebuf);
        exit(1);
    }
    close(slave);

    bool done = false;       // skip the loop on early ash failure
    bool fatal_exit = false;
    if (ash_pid < 0) {
        serial_msg(serial_fd, "[terminal] ERROR: fork failed\r\n");
        done = true;
    } else {
        // Make ash's process group the PTY foreground group (master side
        // only; the physical TTY / its group is not touched).
        int pgid = getpgid(ash_pid);
        if (pgid < 0) {
            // ash may already be gone (fast exit): reap it and fall to cleanup.
            if (waitpid(ash_pid, NULL, WNOHANG) == ash_pid) {
                serial_msg(serial_fd, "[terminal] ERROR: ash exited immediately\r\n");
                ash_pid = -1;
                done = true;
            }
        } else if (ioctl(pty_fd, TIOCSPGRP, &pgid) < 0) {
            serial_msg(serial_fd, "[terminal] WARN: PTY TIOCSPGRP failed\r\n");
        }
    }

    int ctl_fd = open_ctl_socket(ctl_socket_path);
    g_pty_fd_for_scale = pty_fd;

    // 12. Main event loop: 30 FPS throttle; poll never blocks longer than
    //     250ms so display recovery / winsize retry always make progress.
    struct pollfd fds[3] = {
        {.fd = tty_fd, .events = POLLIN},
        {.fd = pty_fd, .events = POLLIN},
        {.fd = ctl_fd, .events = POLLIN}
    };
    nfds_t nfds = (ctl_fd >= 0) ? 3u : 2u;
    uint64_t last_present_ms = 0;
    int present_failures = 0;
    bool dirty_pending = false;
    bool serial_only_logged = false;

    /* ── Terminal-CPU probe (Phase 1 instrumentation) ──────────────
     * Per-second wakeup/present counters dumped to /dev/serial so the
     * kernel's avg_ns/present pairs up with the per-second present
     * rate: avg_ns * presents_sec == terminal CPU on CPU0 (modulo the
     * few µs per idle wakeup).  Removed once we have the numbers.
     *
     * The probe is a DEBUG-level diagnostic: the whole instrumentation
     * is compiled out unless the build sets USER_DEBUG=1 (see
     * user/common/user_log.h), so the default build keeps the serial
     * port free of the per-second [term-probe] records.
     */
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
    uint64_t s_seg_drain_sum = 0;
    uint64_t s_seg_drain_max = 0;
    uint64_t s_seg_other_sum = 0;
    uint64_t s_seg_other_max = 0;
    uint64_t s_stats_period_start_ms = 0;
#endif

    while (!done) {
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        uint64_t now_ms = (uint64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
#if USER_DEBUG
        s_wakeups++;
        /* probe: t_iter_begin_ns captured here, sampled again at the
         * poll() entry below to get the per-iteration work cost
         * excluding the poll() blocking wait. */
        s_iter_begin_ns = (uint64_t)now.tv_sec * 1000000000ull + now.tv_nsec;
#endif

        // 0. Display mode recovery (checked every wakeup, independent of dirty state).
        uint64_t gen_before = disp.generation;
        int rr = terminal_display_refresh(&disp, fb_fd, now_ms);
#if USER_DEBUG
        {
            /* probe: capture post-refresh timestamp. */
            struct timespec tnow;
            clock_gettime(CLOCK_MONOTONIC, &tnow);
            s_after_refresh_ns = (uint64_t)tnow.tv_sec * 1000000000ull + tnow.tv_nsec;
            uint64_t dt = s_after_refresh_ns - s_iter_begin_ns;
            s_seg_refresh_sum += dt;
            if (dt > s_seg_refresh_max) s_seg_refresh_max = dt;
        }
#endif
        if (rr < 0 && !serial_only_logged) {
            serial_msg(serial_fd, "\r\n[terminal] graphics unavailable, serial only\r\n");
            serial_only_logged = true;
        }
        if (disp.generation != gen_before || disp.refresh_presented) {
            last_present_ms = now_ms;       // redraw already presented
            dirty_pending = false;
            present_failures = 0;
        }
        if (disp.pending_winsize && now_ms >= ws_retry_ms) {
            if (send_winsize(pty_fd) != 0) ws_retry_ms = now_ms + TERMINAL_RETRY_MS;
        }

        uint64_t elapsed = now_ms - last_present_ms;

        // 1. Present immediately if the frame interval elapsed, the
        //    present-side rate limit has expired, and the bound view is
        //    still valid.
        //
        //    The three conditions are independent on purpose (roadmap
        //    parked "QEMU 分辨率切换器收尾 follow-up" item 3): the rate
        //    limit belongs to a FAILED PRESENT, the refresh-side backoff
        //    to a failed state query / resource prepare, and view_stale
        //    marks a view the mode switch invalidated.  Sharing one
        //    deadline for all three made a transient query failure
        //    suppress a valid present for a full 250 ms.
        if (dirty_pending && elapsed >= FRAME_INTERVAL_MS &&
            !disp.view_stale &&
            !(disp.present_retry_deadline_ms &&
              now_ms < disp.present_retry_deadline_ms)) {
            int prc = terminal_display_present(&disp, now_ms);
#if USER_DEBUG
            {
                /* probe: capture post-present timestamp for the
                 * present segment measurement. Only a successful
                 * present is counted in seg_present; failure paths
                 * contribute to seg_drain_or_other below. */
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
                s_presents++;          /* ── probe ─────────────────── */
#endif
            } else if (prc == TERMINAL_PRESENT_SKIPPED) {
                // Background pause: keep dirty_pending to flush when restored, reset failure counter
                last_present_ms = now_ms;
                present_failures = 0;
            } else {
                int e = errno;
                last_present_ms = now_ms;
                // Mode-related failures are recovered via refresh and never
                // count toward the fatal limit. EACCES is already handled as
                // skipped.  The recoverable set is taken from the SAME
                // classifier the present path uses, so the two can never
                // drift apart again: EBUSY used to sit in a limbo — excluded
                // from this counter, yet never given a retry either, so the
                // terminal spun on it without ever escalating.
                if (terminal_present_errno_classify(e) ==
                        TERMINAL_PRESENT_ERRNO_FATAL &&
                    ++present_failures >= MAX_PRESENT_FAILURES) {
                    serial_msg(serial_fd, "\r\n[terminal] FATAL: graphics present failed repeatedly, aborting\r\n");
                    fatal_exit = true;
                    sleep(2);
                    break;
                }
            }
        }

        // 2. Compute poll timeout
        //
        //    The base interval is only meaningful when a present can
        //    actually happen: not rate-limited by the present-side
        //    deadline, and the bound view is not stale.  (The refresh-side
        //    deadline does NOT gate presents — it only defers the mode
        //    rebind — so it must not suppress the frame interval here.)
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
        /* probe: per-iteration work (excludes the poll() blocking wait). */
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
                     "[terminal] WARN: poll failed errno=%d\r\n", errno);
            serial_msg(serial_fd, perr);
            break;
        }

        /* ── probe: dump per-second counters via serial (debug only) ── */
#if USER_DEBUG
        if (s_stats_period_start_ms == 0) s_stats_period_start_ms = now_ms;
        if (now_ms - s_stats_period_start_ms >= 1000) {
            uint64_t w = s_wakeups;
            uint64_t avg_iter_ns = w ? (s_iter_sum_ns / w) : 0;
            uint64_t avg_refresh_ns = w ? (s_seg_refresh_sum / w) : 0;
            uint64_t avg_rest_ns    = (avg_iter_ns > avg_refresh_ns)
                                    ? (avg_iter_ns - avg_refresh_ns) : 0;
            /* present segment uses s_presents as denom (not always hit). */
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
            /* Debug-gated emission: the record reaches the wire through
             * log_debug() (user/common/user_log.h), i.e. through the
             * sink the display registered.  The bytes are exactly the
             * canonical [term-probe] record. */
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

        // 3. Process keyboard input (forwarded even when graphics are down)
        if (fds[0].revents & POLLIN) {
            int n = read(tty_fd, buf, 2048);
            if (n > 0) {
                handle_input(buf, n, pty_fd, ash_pid);
            }
        }

        // 4. Process PTY master output (eager drain collapses burst writes)
        if (fds[1].revents & POLLIN) {
            int drain_count = 0;
            const int MAX_DRAIN_CHUNKS = 32; // Drain up to 64 KB per frame to prevent starvation
            bool shell_exited = false;

            while (drain_count < MAX_DRAIN_CHUNKS) {
                int n = read(pty_fd, buf, 2048);
                if (n > 0) {
                    for (int i = 0; i < n; i++) {
                        if (term_core_input(&core, buf[i])) dirty_pending = true;
                    }
                    if (serial_fd >= 0) write(serial_fd, buf, (size_t)n);
                    drain_count++;
                } else if (n == 0) {
                    // Shell died
                    serial_msg(serial_fd,
                        "[terminal] WARN: pty master EOF, shell exited\r\n");
                    shell_exited = true;
                    break;
                } else if (errno == EINTR) {
                    continue;
                } else if (errno == EAGAIN) {
                    break;
                } else {
                    char rerr[96];
                    snprintf(rerr, sizeof rerr,
                             "[terminal] WARN: pty master read n=%d errno=%d\r\n",
                             n, errno);
                    serial_msg(serial_fd, rerr);
                    shell_exited = true;
                    break;
                }

                // Check if more data is immediately waiting without blocking
                struct pollfd pfd = { .fd = pty_fd, .events = POLLIN };
                int pr_pty = poll(&pfd, 1, 0);
                if (pr_pty <= 0 || !(pfd.revents & POLLIN)) {
                    break;
                }
            }

            if (term_render_cursor_update(&disp.render)) dirty_pending = true;
            if (shell_exited) break;
        }

        // 5. Process runtime scale control socket commands
        if (ctl_fd >= 0 && (fds[2].revents & POLLIN)) {
            handle_ctl_connection(ctl_fd, term_now_ms(), pty_fd);
            dirty_pending = true;
        }
    }

    // 13. Teardown (the view is closed exactly once, via terminal_display_close)
    if (!fatal_exit && !disp.serial_only && disp.gfx && disp.foreground) {
        term_render_clear(&disp.render);
        gfx_present(disp.gfx);
    }
    if (ash_pid > 0) {
        int wst = 0;
        waitpid(ash_pid, &wst, 0);
        char wbuf[112];
        if (WIFEXITED(wst))
            snprintf(wbuf, sizeof wbuf,
                     "[terminal] WARN: ash exited code=%d\r\n",
                     WEXITSTATUS(wst));
        else if (WIFSIGNALED(wst))
            snprintf(wbuf, sizeof wbuf,
                     "[terminal] WARN: ash killed by signal %d\r\n",
                     WTERMSIG(wst));
        else
            snprintf(wbuf, sizeof wbuf,
                     "[terminal] WARN: ash wait status=%#x\r\n", wst);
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
    close(pty_fd); close(tty_fd);
    if (serial_fd >= 0) close(serial_fd);
    free(buf);
    return 0;
}
