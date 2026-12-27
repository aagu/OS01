#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/event.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <gfx.h>
#include <gui/gui_input_ps2.h>
#include <uapi/fb.h>
#include <uapi/mouse.h>
#include <wm/wm_proto.h>

#include "wm_render.h"
#include "wm_scene.h"
#include "wm_server.h"
#include "wm_control.h"

#define WM_TIMER_FRAME  1u
#define WM_TIMER_PS2    2u

#define WM_UDATA_LISTEN ((void *)(uintptr_t)0xFFFF0001u)
#define WM_UDATA_KBD    ((void *)(uintptr_t)0xFFFF0002u)
#define WM_UDATA_MOUSE      ((void *)(uintptr_t)0xFFFF0003u)
#define WM_UDATA_TCP_LISTEN ((void *)(uintptr_t)0xFFFF0004u)
#define WM_UDATA_CONTROL    ((void *)(uintptr_t)0xFFFF0005u)

#define WM_MAX_CHANGES  (4u + 2u * WM_MAX_CLIENTS)
#define WM_MAX_EVENTS   (8u + 2u * WM_MAX_CLIENTS)

static uint64_t monotonic_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000ull + (uint64_t)ts.tv_nsec / 1000000ull;
}

static uint32_t hash_str(uint32_t h, const char *s)
{
    if (!s) {
        return h;
    }
    while (*s != '\0') {
        h = (h ^ (uint8_t)*s++) * 16777619u;
    }
    return h;
}

static const char *form_factor_name(wm_form_factor_t ff)
{
    switch (ff) {
    case WM_FORM_DESKTOP: return "desktop";
    case WM_FORM_COMPACT: return "compact";
    case WM_FORM_MOBILE:  return "mobile";
    default:              return "desktop";
    }
}

static void write_probe_state(const char *nonce, const wm_server_t *srv,
                              uint64_t loop_wakes, bool force)
{
    if (!nonce || nonce[0] == '\0' || !srv) {
        return;
    }
    static uint32_t last_hash = 0;
    static bool has_written = false;

    const wm_scene_t *sc = &srv->scene;
    uint32_t wp_pid = 0u;
    int wp_mapped = wm_server_mapped_passive_background(srv, &wp_pid) ? 1 : 0;

    uint32_t h = 2166136261u;
    h = (h ^ wm_server_client_count(srv)) * 16777619u;
    h = (h ^ wm_server_mapped_window_count(srv)) * 16777619u;
    h = (h ^ sc->focused_win) * 16777619u;
    h = (h ^ sc->pointer_grab_win) * 16777619u;
    h = (h ^ sc->keyboard_grab_win) * 16777619u;
    h = (h ^ (uint32_t)sc->ptr_x) * 16777619u;
    h = (h ^ (uint32_t)sc->ptr_y) * 16777619u;
    h = (h ^ (uint32_t)wp_mapped) * 16777619u;
    h = (h ^ wp_pid) * 16777619u;
    h = (h ^ sc->work_left) * 16777619u;
    h = (h ^ sc->work_top) * 16777619u;
    h = (h ^ sc->work_right) * 16777619u;
    h = (h ^ sc->work_bottom) * 16777619u;
    h = (h ^ srv->clipboard_gen) * 16777619u;
    h = (h ^ srv->clipboard_len) * 16777619u;
    h = (h ^ sc->scale_pct) * 16777619u;
    h = (h ^ (uint32_t)sc->form_factor) * 16777619u;
    h = (h ^ (uint32_t)(sc->compact_split ? 1u : 0u)) * 16777619u;
    int shell_connected = 0;
    uint32_t shell_pid = 0u;
    if (srv->shell_client_idx < WM_MAX_CLIENTS) {
        const wm_client_conn_t *sc_cli = &srv->clients[srv->shell_client_idx];
        if (sc_cli->in_use && sc_cli->greeted &&
            (sc_cli->chan.negotiated_caps & WM_CAP_SHELL_MGMT) != 0u) {
            shell_connected = 1;
            shell_pid = sc_cli->peer_pid;
        }
    }
    h = (h ^ (uint32_t)sc->theme_seed) * 16777619u;
    h = (h ^ (uint32_t)(sc->dark_mode ? 1u : 0u)) * 16777619u;
    h = (h ^ (uint32_t)shell_connected) * 16777619u;
    h = (h ^ shell_pid) * 16777619u;
    h = (h ^ srv->shell_list_gen) * 16777619u;
    for (uint32_t i = 0; i < sc->z_count; ++i) {
        const wm_window_t *w = wm_scene_get_window_const(sc, sc->z_order[i]);
        if (!w) {
            continue;
        }
        uint32_t pid = (w->client_idx < WM_MAX_CLIENTS)
                           ? srv->clients[w->client_idx].peer_pid
                           : 0u;
        h = (h ^ w->handle) * 16777619u;
        h = (h ^ (uint32_t)w->frame_x) * 16777619u;
        h = (h ^ (uint32_t)w->frame_y) * 16777619u;
        h = (h ^ w->content_w) * 16777619u;
        h = (h ^ w->content_h) * 16777619u;
        h = (h ^ (uint32_t)(w->mapped ? 1u : 0u)) * 16777619u;
        h = (h ^ w->layer) * 16777619u;
        h = (h ^ w->exclusive_zone) * 16777619u;
        h = (h ^ (uint32_t)(w->passive ? 1u : 0u)) * 16777619u;
        h = (h ^ pid) * 16777619u;
        h = (h ^ (uint32_t)w->mode) * 16777619u;
        h = (h ^ (uint32_t)(w->minimized ? 1u : 0u)) * 16777619u;
        h = hash_str(h, w->title);
    }
    if (has_written && !force && h == last_hash) {
        return;
    }
    last_hash = h;
    has_written = true;

    char tmp_path[192];
    char final_path[192];
    snprintf(tmp_path, sizeof(tmp_path), "/tmp/wm-probe-%s.tmp", nonce);
    snprintf(final_path, sizeof(final_path), "/tmp/wm-probe-%s.state", nonce);

    FILE *fp = fopen(tmp_path, "w");
    if (!fp) {
        return;
    }
    fprintf(fp,
            "ready=1\nscreen_w=%d\nscreen_h=%d\nclients=%u\nwindows=%u\n"
            "focused=%u\npointer_grab=%u\nkeyboard_grab=%u\nptr_x=%d\nptr_y=%d\n"
            "wallpaper=%d\nwallpaper_pid=%u\nwork_left=%u\nwork_top=%u\n"
            "work_right=%u\nwork_bottom=%u\n"
            "loop_wakes=%llu\nclip_gen=%u\nclip_len=%u\n"
            "scale_pct=%u\nform_factor=%s\ncompact_split=%d\ntheme_seed=%u\ndark_mode=%d\n"
            "shell_connected=%d\nshell_pid=%u\nshell_list_gen=%u\n",
            sc->screen_w, sc->screen_h,
            wm_server_client_count(srv),
            wm_server_mapped_window_count(srv),
            sc->focused_win,
            sc->pointer_grab_win,
            sc->keyboard_grab_win,
            sc->ptr_x,
            sc->ptr_y,
            wp_mapped,
            wp_pid,
            sc->work_left,
            sc->work_top,
            sc->work_right,
            sc->work_bottom,
            (unsigned long long)loop_wakes,
            srv->clipboard_gen,
            srv->clipboard_len,
            sc->scale_pct,
            form_factor_name(sc->form_factor),
            sc->compact_split ? 1 : 0,
            (unsigned)sc->theme_seed,
            sc->dark_mode ? 1 : 0,
            shell_connected,
            shell_pid,
            srv->shell_list_gen);
    uint32_t out_idx = 0;
    for (uint32_t i = 0; i < sc->z_count; ++i) {
        const wm_window_t *w = wm_scene_get_window_const(sc, sc->z_order[i]);
        if (!w || !w->mapped) {
            continue;
        }
        uint32_t pid = (w->client_idx < WM_MAX_CLIENTS)
                           ? srv->clients[w->client_idx].peer_pid
                           : 0u;
        wm_irect_t fr = wm_window_frame_rect(w);
        wm_irect_t cr = wm_window_content_rect(w);
        fprintf(fp,
                "win_%u=id:%u,mapped:%d,fx:%d,fy:%d,fw:%d,fh:%d,cx:%d,cy:%d,cw:%d,ch:%d,layer:%u,zone:%u,passive:%d,pid:%u,mode:%u,minimized:%d,title:%s\n",
                out_idx++, w->handle, w->mapped ? 1 : 0,
                fr.x, fr.y, fr.w, fr.h,
                cr.x, cr.y, cr.w, cr.h,
                w->layer, w->exclusive_zone, w->passive ? 1 : 0, pid,
                (unsigned)w->mode, w->minimized ? 1 : 0,
                w->title[0] ? w->title : "OS01 Window");
    }
    fclose(fp);
    rename(tmp_path, final_path);
}

static void emit_decoded_key(wm_scene_t *scene, const gui_key_event_t *kev)
{
    wm_evt_key_t out = {
        .physical_key = kev->physical_key,
        .modifiers = kev->modifiers,
        .codepoint = kev->codepoint,
        .action = (uint32_t)kev->action,
        .reserved = 0,
    };
    wm_scene_handle_key(scene, &out);
}

static void drain_keyboard(int kbd_fd, gui_ps2_state_t *ps2, wm_scene_t *scene)
{
    uint8_t buf[64];
    for (;;) {
        ssize_t n = read(kbd_fd, buf, sizeof(buf));
        if (n <= 0) {
            break;
        }
        uint64_t now = monotonic_ms();
        for (ssize_t i = 0; i < n; ++i) {
            gui_key_event_t kev;
            if (gui_ps2_feed(ps2, buf[i], now, &kev)) {
                emit_decoded_key(scene, &kev);
            }
        }
    }
}

static void drain_mouse(int mouse_fd, wm_scene_t *scene)
{
    if (mouse_fd < 0) {
        return;
    }
    mouse_event_t evs[32];
    int32_t acc_x = scene->ptr_x;
    int32_t acc_y = scene->ptr_y;
    uint8_t cur_buttons = scene->ptr_buttons;
    bool has_pending_motion = false;

    for (;;) {
        ssize_t n = read(mouse_fd, evs, sizeof(evs));
        if (n <= 0) {
            break;
        }
        size_t count = (size_t)n / sizeof(mouse_event_t);
        for (size_t i = 0; i < count; ++i) {
            const mouse_event_t *me = &evs[i];
            uint8_t changed = (uint8_t)(cur_buttons ^ me->buttons);
            acc_x += (int32_t)me->dx;
            acc_y += (int32_t)me->dy;
            if (acc_x < 0) {
                acc_x = 0;
            } else if (scene->screen_w > 0 && acc_x >= scene->screen_w) {
                acc_x = scene->screen_w - 1;
            }
            if (acc_y < 0) {
                acc_y = 0;
            } else if (scene->screen_h > 0 && acc_y >= scene->screen_h) {
                acc_y = scene->screen_h - 1;
            }

            if (changed == 0u && me->wheel == 0) {
                has_pending_motion = true;
                continue;
            }
            has_pending_motion = false;
            cur_buttons = me->buttons;
            wm_scene_handle_pointer_at(scene, acc_x, acc_y, me->buttons, changed, me->wheel, monotonic_ms());
            acc_x = scene->ptr_x;
            acc_y = scene->ptr_y;
            cur_buttons = scene->ptr_buttons;
        }
    }
    if (has_pending_motion) {
        wm_scene_handle_pointer_at(scene, acc_x, acc_y, cur_buttons, 0u, 0, monotonic_ms());
    }
}

static int wm_kq_sync_clients(wm_server_t *srv, struct kevent *changes, int cap)
{
    int n = 0;
    for (uint32_t i = 0; i < WM_MAX_CLIENTS; ++i) {
        wm_client_conn_t *c = &srv->clients[i];
        if (!c->in_use || c->fd < 0) {
            continue;
        }
        if (!c->kq_registered && n < cap) {
            EV_SET(&changes[n++], (uintptr_t)c->fd, EVFILT_READ,
                   EV_ADD, 0, 0, (void *)(uintptr_t)i);
            c->kq_registered = true;
        }
        bool want_write = (c->tx_len > 0u);
        if (want_write && !c->kq_write_armed && n < cap) {
            EV_SET(&changes[n++], (uintptr_t)c->fd, EVFILT_WRITE,
                   EV_ADD, 0, 0, (void *)(uintptr_t)i);
            c->kq_write_armed = true;
        } else if (!want_write && c->kq_write_armed && n < cap) {
            EV_SET(&changes[n++], (uintptr_t)c->fd, EVFILT_WRITE,
                   EV_DELETE, 0, 0, NULL);
            c->kq_write_armed = false;
        }
    }
    return n;
}

int main(int argc, char **argv)
{
    const char *sock_path = WM_DEFAULT_SOCKET_PATH;
    const char *listen_tcp = NULL;
    const char *probe_nonce = NULL;
    uint32_t opt_scale_pct = 0u;
    bool opt_ff_override = false;
    wm_form_factor_t opt_ff = WM_FORM_DESKTOP;
    gfx_seed_t opt_seed = GFX_SEED_SAGE;
    bool opt_dark = false;
    uint8_t opt_focus_ring = 0u;
    int opt_shell_fd = -1;
    const char *opt_shell_path = NULL;
    pid_t shell_pid = -1;

    const char *env_scale = getenv("OS01_SCALE");
    if (env_scale && env_scale[0] != '\0') {
        int s = atoi(env_scale);
        if (s >= 100 && s <= 250) {
            opt_scale_pct = (uint32_t)s;
        }
    }

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--socket") == 0 && i + 1 < argc) {
            sock_path = argv[++i];
        } else if (strcmp(argv[i], "--listen-tcp") == 0 && i + 1 < argc) {
            listen_tcp = argv[++i];
        } else if (strcmp(argv[i], "--probe") == 0 && i + 1 < argc) {
            probe_nonce = argv[++i];
        } else if (strcmp(argv[i], "--scale") == 0 && i + 1 < argc) {
            int s = atoi(argv[++i]);
            if (s < 100 || s > 250) {
                fprintf(stderr, "wm: invalid --scale '%d' (expected 100..250)\n", s);
                return 1;
            }
            opt_scale_pct = (uint32_t)s;
        } else if (strcmp(argv[i], "--form-factor") == 0 && i + 1 < argc) {
            const char *v = argv[++i];
            if (strcmp(v, "auto") == 0) {
                opt_ff_override = false;
            } else if (strcmp(v, "desktop") == 0) {
                opt_ff_override = true;
                opt_ff = WM_FORM_DESKTOP;
            } else if (strcmp(v, "compact") == 0) {
                opt_ff_override = true;
                opt_ff = WM_FORM_COMPACT;
            } else if (strcmp(v, "mobile") == 0) {
                opt_ff_override = true;
                opt_ff = WM_FORM_MOBILE;
            } else {
                fprintf(stderr, "wm: invalid --form-factor '%s'\n", v);
                return 1;
            }
        } else if (strcmp(argv[i], "--seed") == 0 && i + 1 < argc) {
            const char *v = argv[++i];
            if (strcmp(v, "sage") == 0) {
                opt_seed = GFX_SEED_SAGE;
            } else if (strcmp(v, "slate") == 0) {
                opt_seed = GFX_SEED_SLATE;
            } else if (strcmp(v, "orchid") == 0) {
                opt_seed = GFX_SEED_ORCHID;
            } else if (strcmp(v, "clay") == 0) {
                opt_seed = GFX_SEED_CLAY;
            } else {
                fprintf(stderr, "wm: invalid --seed '%s'\n", v);
                return 1;
            }
        } else if (strcmp(argv[i], "--dark") == 0) {
            opt_dark = true;
        } else if (strcmp(argv[i], "--focus-ring") == 0 && i + 1 < argc) {
            int fr = atoi(argv[++i]);
            if (fr < 0 || fr > 2) {
                fprintf(stderr, "wm: invalid --focus-ring '%d' (expected 0..2)\n", fr);
                return 1;
            }
            opt_focus_ring = (uint8_t)fr;
        } else if (strcmp(argv[i], "--shell-fd") == 0 && i + 1 < argc) {
            char *end = NULL;
            long v = strtol(argv[++i], &end, 10);
            if (!end || *end != '\0' || v < 3 || v > 65535) {
                fprintf(stderr, "wm: invalid --shell-fd '%s' (must be >= 3)\n", argv[i]);
                return 1;
            }
            opt_shell_fd = (int)v;
        } else if (strcmp(argv[i], "--shell") == 0 && i + 1 < argc) {
            opt_shell_path = argv[++i];
            if (!opt_shell_path || opt_shell_path[0] == '\0') {
                fprintf(stderr, "wm: empty --shell path\n");
                return 1;
            }
        } else {
            fprintf(stderr, "wm: unknown argument '%s'\n", argv[i]);
            return 1;
        }
    }
    if (opt_shell_fd >= 0 && opt_shell_path != NULL) {
        fprintf(stderr, "wm: --shell-fd and --shell are mutually exclusive\n");
        return 1;
    }
    if (opt_shell_fd >= 0) {
#ifdef SO_TYPE
        int stype = 0;
        socklen_t slen = sizeof(stype);
        if (getsockopt(opt_shell_fd, SOL_SOCKET, SO_TYPE, &stype, &slen) != 0 ||
            stype != SOCK_STREAM) {
            fprintf(stderr, "wm: --shell-fd %d is not a valid SOCK_STREAM socket (errno=%d)\n",
                    opt_shell_fd, errno);
            return 1;
        }
#else
        int so_err = 0;
        socklen_t slen = sizeof(so_err);
        if (getsockopt(opt_shell_fd, SOL_SOCKET, SO_ERROR, &so_err, &slen) != 0) {
            fprintf(stderr, "wm: --shell-fd %d is not a valid socket (errno=%d)\n",
                    opt_shell_fd, errno);
            return 1;
        }
#endif
    }

    signal(SIGPIPE, SIG_IGN);

    /* Block SIGINT/SIGTERM before registering EVFILT_SIGNAL so signals are
     * consumed race-free by the event loop. */
    sigset_t kq_sigs;
    sigemptyset(&kq_sigs);
    sigaddset(&kq_sigs, SIGINT);
    sigaddset(&kq_sigs, SIGTERM);
    sigaddset(&kq_sigs, SIGCHLD);
    sigprocmask(SIG_BLOCK, &kq_sigs, NULL);

    int fb_fd = open("/dev/fb", O_RDONLY);
    if (fb_fd < 0) {
        fprintf(stderr, "wm: failed to open /dev/fb (errno=%d)\n", errno);
        return 1;
    }
    struct fb_info fb;
    memset(&fb, 0, sizeof(fb));
    ssize_t fbr = read(fb_fd, &fb, sizeof(fb));
    close(fb_fd);
    if (fbr != (ssize_t)sizeof(fb) || fb.width == 0u || fb.height == 0u) {
        fprintf(stderr, "wm: invalid /dev/fb info\n");
        return 1;
    }

    gfx_handle_t *gfx = gfx_open(0, 0, fb.width, fb.height);
    if (!gfx) {
        fprintf(stderr, "wm: gfx_open(%u, %u) failed (errno=%d)\n",
                fb.width, fb.height, errno);
        return 1;
    }
    if (gfx_acquire_compositor(gfx) != 0) {
        fprintf(stderr, "wm: gfx_acquire_compositor failed (errno=%d)\n", errno);
        gfx_close(gfx);
        return 1;
    }

    int kbd_fd = open("/dev/keyboard", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (kbd_fd < 0) {
        fprintf(stderr, "wm: failed to open /dev/keyboard (errno=%d)\n", errno);
        gfx_release(gfx);
        gfx_close(gfx);
        return 1;
    }
    int mouse_fd = open("/dev/mouse", O_RDONLY | O_NONBLOCK | O_CLOEXEC);

    gfx_input_state_t ist;
    memset(&ist, 0, sizeof(ist));
    if (gfx_bind_input(gfx, kbd_fd, mouse_fd, &ist) != 0) {
        fprintf(stderr, "wm: gfx_bind_input failed (errno=%d)\n", errno);
        if (mouse_fd >= 0) {
            close(mouse_fd);
        }
        close(kbd_fd);
        gfx_release(gfx);
        gfx_close(gfx);
        return 1;
    }

    gui_ps2_state_t ps2;
    uint16_t init_mod = (ist.initial_modifiers & 1u) ? GUI_MOD_CAPS : 0u;
    gui_ps2_init(&ps2, init_mod);

    static wm_server_t srv;
    wm_server_init(&srv, (int32_t)fb.width, (int32_t)fb.height);
    srv.scene.theme_seed = opt_seed;
    srv.scene.dark_mode = opt_dark;
    srv.scene.focus_ring_dp = opt_focus_ring;
    if (opt_scale_pct != 0u) {
        wm_scene_set_scale(&srv.scene, opt_scale_pct);
    }
    if (opt_ff_override) {
        wm_scene_set_form_factor_override(&srv.scene, true, opt_ff);
    }
    if (wm_server_listen(&srv, sock_path) != 0) {
        fprintf(stderr, "wm: listen on '%s' failed (errno=%d)\n", sock_path, errno);
        gfx_unbind_input(gfx);
        if (mouse_fd >= 0) {
            close(mouse_fd);
        }
        close(kbd_fd);
        gfx_release(gfx);
        gfx_close(gfx);
        return 1;
    }
    if (listen_tcp && listen_tcp[0] != '\0') {
        if (wm_server_listen_tcp(&srv, listen_tcp) != 0) {
            fprintf(stderr, "wm: listen-tcp on '%s' failed (errno=%d)\n", listen_tcp, errno);
            wm_server_shutdown(&srv);
    if (shell_pid > 0) {
        (void)kill(shell_pid, SIGTERM);
        uint64_t deadline = monotonic_ms() + 500ull;
        for (;;) {
            int st = 0;
            pid_t r = waitpid(shell_pid, &st, WNOHANG);
            if (r == shell_pid || r < 0) {
                shell_pid = -1;
                break;
            }
            if (monotonic_ms() >= deadline) {
                (void)kill(shell_pid, SIGKILL);
                (void)waitpid(shell_pid, &st, 0);
                shell_pid = -1;
                break;
            }
            struct timespec ts = { .tv_sec = 0, .tv_nsec = 10000000L };
            nanosleep(&ts, NULL);
        }
    }
            gfx_unbind_input(gfx);
            if (mouse_fd >= 0) {
                close(mouse_fd);
            }
            close(kbd_fd);
            gfx_release(gfx);
            gfx_close(gfx);
            return 1;
        }
    }

    int kq = kqueue();
    if (kq < 0) {
        fprintf(stderr, "wm: kqueue() failed (errno=%d)\n", errno);
        wm_server_shutdown(&srv);
        gfx_unbind_input(gfx);
        if (mouse_fd >= 0) {
            close(mouse_fd);
        }
        close(kbd_fd);
        gfx_release(gfx);
        gfx_close(gfx);
        return 1;
    }

    (void)fcntl(kq, F_SETFD, FD_CLOEXEC);
    int gfx_fd = gfx_get_fd(gfx);
    bool wm_ctl_bound = false;
    if (gfx_fd < 0) {
        fprintf(stderr, "wm: gfx_get_fd failed (errno=%d)\n", errno);
        close(kq);
        wm_server_shutdown(&srv);
        gfx_unbind_input(gfx);
        if (mouse_fd >= 0) {
            close(mouse_fd);
        }
        close(kbd_fd);
        gfx_release(gfx);
        gfx_close(gfx);
        return 1;
    }
    (void)fcntl(gfx_fd, F_SETFD, FD_CLOEXEC);
    if (ioctl(gfx_fd, GFX_WM_BIND, (uint64_t)0) < 0) {
        fprintf(stderr, "wm: GFX_WM_BIND failed (errno=%d)\n", errno);
        close(kq);
        wm_server_shutdown(&srv);
        gfx_unbind_input(gfx);
        if (mouse_fd >= 0) {
            close(mouse_fd);
        }
        close(kbd_fd);
        gfx_release(gfx);
        gfx_close(gfx);
        return 1;
    }
    wm_ctl_bound = true;

    struct kevent init_ev[8];
    int ninit = 0;
    EV_SET(&init_ev[ninit++], (uintptr_t)srv.listen_fd, EVFILT_READ,
           EV_ADD, 0, 0, WM_UDATA_LISTEN);
    if (srv.tcp_listen_fd >= 0) {
        EV_SET(&init_ev[ninit++], (uintptr_t)srv.tcp_listen_fd, EVFILT_READ,
               EV_ADD, 0, 0, WM_UDATA_TCP_LISTEN);
    }
    EV_SET(&init_ev[ninit++], (uintptr_t)kbd_fd, EVFILT_READ,
           EV_ADD, 0, 0, WM_UDATA_KBD);
    if (mouse_fd >= 0) {
        EV_SET(&init_ev[ninit++], (uintptr_t)mouse_fd, EVFILT_READ,
               EV_ADD, 0, 0, WM_UDATA_MOUSE);
    }
    EV_SET(&init_ev[ninit++], (uintptr_t)gfx_fd, EVFILT_READ,
           EV_ADD, 0, 0, WM_UDATA_CONTROL);
    EV_SET(&init_ev[ninit++], SIGINT,  EVFILT_SIGNAL, EV_ADD, 0, 0, NULL);
    EV_SET(&init_ev[ninit++], SIGTERM, EVFILT_SIGNAL, EV_ADD, 0, 0, NULL);
    EV_SET(&init_ev[ninit++], SIGCHLD, EVFILT_SIGNAL, EV_ADD, 0, 0, NULL);
    if (kevent(kq, init_ev, ninit, NULL, 0, NULL) < 0) {
        fprintf(stderr, "wm: initial kevent registration failed (errno=%d)\n", errno);
        if (wm_ctl_bound) {
            (void)ioctl(gfx_fd, GFX_WM_UNBIND, (uint64_t)0);
        }
        close(kq);
        wm_server_shutdown(&srv);
        gfx_unbind_input(gfx);
        if (mouse_fd >= 0) {
            close(mouse_fd);
        }
        close(kbd_fd);
        gfx_release(gfx);
        gfx_close(gfx);
        return 1;
    }

    if (opt_shell_fd >= 0) {
        if (wm_server_attach_privileged_fd(&srv, opt_shell_fd) != 0) {
            fprintf(stderr, "wm: attach --shell-fd %d failed (errno=%d)\n",
                    opt_shell_fd, errno);
            close(opt_shell_fd);
            if (wm_ctl_bound) {
                (void)ioctl(gfx_fd, GFX_WM_UNBIND, (uint64_t)0);
            }
            close(kq);
            wm_server_shutdown(&srv);
            gfx_unbind_input(gfx);
            if (mouse_fd >= 0) {
                close(mouse_fd);
            }
            close(kbd_fd);
            gfx_release(gfx);
            gfx_close(gfx);
            return 1;
        }
        opt_shell_fd = -1;
    } else if (opt_shell_path != NULL) {
        int sv[2] = {-1, -1};
        if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) {
            fprintf(stderr, "wm: socketpair for --shell failed (errno=%d)\n", errno);
            if (wm_ctl_bound) {
                (void)ioctl(gfx_fd, GFX_WM_UNBIND, (uint64_t)0);
            }
            close(kq);
            wm_server_shutdown(&srv);
            gfx_unbind_input(gfx);
            if (mouse_fd >= 0) {
                close(mouse_fd);
            }
            close(kbd_fd);
            gfx_release(gfx);
            gfx_close(gfx);
            return 1;
        }
        if (wm_server_attach_privileged_fd(&srv, sv[0]) != 0) {
            fprintf(stderr, "wm: attach privileged shell fd failed (errno=%d)\n", errno);
            close(sv[0]);
            close(sv[1]);
            if (wm_ctl_bound) {
                (void)ioctl(gfx_fd, GFX_WM_UNBIND, (uint64_t)0);
            }
            close(kq);
            wm_server_shutdown(&srv);
            gfx_unbind_input(gfx);
            if (mouse_fd >= 0) {
                close(mouse_fd);
            }
            close(kbd_fd);
            gfx_release(gfx);
            gfx_close(gfx);
            return 1;
        }
        pid_t pid = fork();
        if (pid < 0) {
            fprintf(stderr, "wm: fork() for --shell failed (errno=%d)\n", errno);
            close(sv[1]);
            if (srv.shell_client_idx < WM_MAX_CLIENTS) {
                wm_server_drop_client(&srv, srv.shell_client_idx);
            }
            if (wm_ctl_bound) {
                (void)ioctl(gfx_fd, GFX_WM_UNBIND, (uint64_t)0);
            }
            close(kq);
            wm_server_shutdown(&srv);
            gfx_unbind_input(gfx);
            if (mouse_fd >= 0) {
                close(mouse_fd);
            }
            close(kbd_fd);
            gfx_release(gfx);
            gfx_close(gfx);
            return 1;
        }
        if (pid == 0) {
            /* Child: clear FD_CLOEXEC on sv[1], restore signals, exec shell */
            (void)fcntl(sv[1], F_SETFD, 0);
            sigset_t empty_sigs;
            sigemptyset(&empty_sigs);
            sigprocmask(SIG_SETMASK, &empty_sigs, NULL);
            signal(SIGPIPE, SIG_DFL);
            char fd_str[32];
            snprintf(fd_str, sizeof(fd_str), "%d", sv[1]);
            setenv("WM_SHELL_FD", fd_str, 1);
            setenv("WM_SOCKET", sock_path, 1);
            char *child_argv[2];
            child_argv[0] = (char *)opt_shell_path;
            child_argv[1] = NULL;
            execv(opt_shell_path, child_argv);
            _exit(127);
        }
        close(sv[1]);
        shell_pid = pid;
        if (srv.shell_client_idx < WM_MAX_CLIENTS) {
            srv.clients[srv.shell_client_idx].peer_pid = (uint32_t)shell_pid;
        }
    }

    wm_render_state_t rs;
    wm_render_init(&rs);
    wm_render_frame(gfx, &srv, &rs);

    uint64_t loop_wakes = 0;
    write_probe_state(probe_nonce, &srv, loop_wakes, true);
    int tc_fd = open("/dev/testchan", O_WRONLY | O_CLOEXEC);
    uint64_t last_metric_ms = monotonic_ms();

    const uint64_t frame_interval_ms = 16ull;
    uint64_t last_present_ms = monotonic_ms();
    bool render_pending = false;
    bool frame_timer_armed = false;
    bool ps2_timer_armed = false;
    bool stop_requested = false;

    while (!stop_requested) {
        struct kevent changes[WM_MAX_CHANGES];
        struct kevent events[WM_MAX_EVENTS];
        int nchanges = wm_kq_sync_clients(&srv, changes, (int)WM_MAX_CHANGES - 2);

        /* On-demand oneshot frame pacing timer (zero idle wakeups). */
        if (render_pending && !frame_timer_armed) {
            uint64_t now_ms = monotonic_ms();
            uint64_t elapsed = (now_ms >= last_present_ms)
                                   ? (now_ms - last_present_ms)
                                   : frame_interval_ms;
            int64_t rem = (elapsed >= frame_interval_ms)
                              ? 1
                              : (int64_t)(frame_interval_ms - elapsed);
            EV_SET(&changes[nchanges++], WM_TIMER_FRAME, EVFILT_TIMER,
                   EV_ADD | EV_ONESHOT, 0, rem, NULL);
            frame_timer_armed = true;
        } else if (!render_pending && frame_timer_armed) {
            EV_SET(&changes[nchanges++], WM_TIMER_FRAME, EVFILT_TIMER,
                   EV_DELETE, 0, 0, NULL);
            frame_timer_armed = false;
        }

        /* On-demand oneshot PS/2 truncated-prefix expiration timer. */
        if (ps2.prefix != 0u && !ps2_timer_armed) {
            uint64_t now_ms = monotonic_ms();
            uint64_t elapsed = (now_ms >= ps2.prefix_ms)
                                   ? (now_ms - ps2.prefix_ms)
                                   : GUI_PS2_PREFIX_TIMEOUT_MS;
            int64_t rem = (elapsed >= GUI_PS2_PREFIX_TIMEOUT_MS)
                              ? 1
                              : (int64_t)(GUI_PS2_PREFIX_TIMEOUT_MS - elapsed);
            EV_SET(&changes[nchanges++], WM_TIMER_PS2, EVFILT_TIMER,
                   EV_ADD | EV_ONESHOT, 0, rem, NULL);
            ps2_timer_armed = true;
        } else if (ps2.prefix == 0u && ps2_timer_armed) {
            EV_SET(&changes[nchanges++], WM_TIMER_PS2, EVFILT_TIMER,
                   EV_DELETE, 0, 0, NULL);
            ps2_timer_armed = false;
        }

        int nev = kevent(kq, nchanges > 0 ? changes : NULL, nchanges,
                         events, (int)WM_MAX_EVENTS, NULL);
        if (nev < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }

        loop_wakes++;
        bool immediate_present = false;

        for (int ei = 0; ei < nev; ++ei) {
            const struct kevent *ev = &events[ei];
            if ((ev->flags & EV_ERROR) != 0u) {
                continue;
            }
            if (ev->filter == EVFILT_SIGNAL) {
                if (ev->ident == SIGINT || ev->ident == SIGTERM) {
                    stop_requested = true;
                } else if (ev->ident == SIGCHLD && shell_pid > 0) {
                    int st = 0;
                    if (waitpid(shell_pid, &st, WNOHANG) == shell_pid) {
                        shell_pid = -1;
                    }
                }
                continue;
            }
            if (ev->filter == EVFILT_TIMER) {
                if (ev->ident == WM_TIMER_FRAME) {
                    frame_timer_armed = false;
                    immediate_present = true;
                } else if (ev->ident == WM_TIMER_PS2) {
                    ps2_timer_armed = false;
                }
                continue;
            }
            if (ev->udata == WM_UDATA_LISTEN) {
                wm_server_accept_pending(&srv);
            } else if (ev->udata == WM_UDATA_TCP_LISTEN) {
                wm_server_accept_tcp_pending(&srv);
            } else if (ev->udata == WM_UDATA_KBD) {
                drain_keyboard(kbd_fd, &ps2, &srv.scene);
                immediate_present = true;
            } else if (ev->udata == WM_UDATA_MOUSE) {
                drain_mouse(mouse_fd, &srv.scene);
            } else if (ev->udata == WM_UDATA_CONTROL) {
                if ((ev->flags & (EV_EOF | EV_ERROR)) != 0u ||
                    wm_control_drain(&srv, gfx_fd) < 0) {
                    stop_requested = 1;
                    break;
                }
                immediate_present = true;
            } else {
                uintptr_t ci_raw = (uintptr_t)ev->udata;
                if (ci_raw >= WM_MAX_CLIENTS) {
                    continue;
                }
                uint32_t ci = (uint32_t)ci_raw;
                wm_client_conn_t *c = &srv.clients[ci];
                if (!c->in_use || c->fd != (int)ev->ident) {
                    continue;
                }
                if ((ev->flags & EV_EOF) != 0u) {
                    wm_server_drop_client(&srv, ci);
                    immediate_present = true;
                    continue;
                }
                if (ev->filter == EVFILT_READ) {
                    wm_server_handle_client_read(&srv, ci);
                    immediate_present = true;
                } else if (ev->filter == EVFILT_WRITE) {
                    wm_server_flush_client(&srv, ci);
                }
            }
        }

        if (stop_requested) {
            break;
        }

        /* Clients may be blocked in a synchronous roundtrip (e.g. the
         * shell's confirmed surface destroy).  Flush queued replies before
         * rendering a frame so a full-screen repaint cannot delay PONG past
         * the client's timeout. */
        wm_server_flush_shell_events(&srv);
        wm_server_flush_all(&srv);

        uint64_t now_ms = monotonic_ms();
        gui_ps2_expire(&ps2, now_ms);
        bool cursor_dirty = !rs.has_prev_cursor ||
                            rs.prev_cursor_rect.x != srv.scene.ptr_x ||
                            rs.prev_cursor_rect.y != srv.scene.ptr_y;
        bool frame_dirty = (srv.scene.damage_count > 0u) || cursor_dirty;
        if (frame_dirty) {
            if (immediate_present ||
                now_ms < last_present_ms ||
                (now_ms - last_present_ms) >= frame_interval_ms) {
                wm_render_frame(gfx, &srv, &rs);
                last_present_ms = monotonic_ms();
                render_pending = false;
            } else {
                render_pending = true;
            }
        } else {
            render_pending = false;
        }
        wm_server_drain_releases(&srv);
        wm_server_flush_all(&srv);

        write_probe_state(probe_nonce, &srv, loop_wakes, false);
        if (tc_fd >= 0 && now_ms >= last_metric_ms && (now_ms - last_metric_ms) >= 1000ull) {
            char jbuf[192];
            int n = snprintf(jbuf, sizeof(jbuf),
                             "{\"ev\":\"metric\",\"id\":\"wm.loop_wakes\",\"wakes\":%llu,\"clients\":%u,\"windows\":%u}",
                             (unsigned long long)loop_wakes,
                             wm_server_client_count(&srv),
                             wm_server_mapped_window_count(&srv));
            if (n > 0) {
                size_t len = (size_t)n < sizeof(jbuf) ? (size_t)n : sizeof(jbuf) - 1;
                (void)write(tc_fd, jbuf, len);
            }
            last_metric_ms = now_ms;
        }
    }

    if (tc_fd >= 0) {
        close(tc_fd);
    }
    wm_render_destroy(&rs);
    if (wm_ctl_bound) {
        (void)ioctl(gfx_fd, GFX_WM_UNBIND, (uint64_t)0);
    }
    close(kq);
    wm_server_shutdown(&srv);
    gfx_unbind_input(gfx);
    if (mouse_fd >= 0) {
        close(mouse_fd);
    }
    close(kbd_fd);
    gfx_release(gfx);
    gfx_close(gfx);
    return 0;
}
