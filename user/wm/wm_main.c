#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/event.h>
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

#define WM_DEFAULT_WALLPAPER_PATH "/usr/share/wallpapers/default.jpg"

static bool is_valid_wallpaper_mode(const char *mode)
{
    if (!mode) {
        return false;
    }
    return strcmp(mode, "cover") == 0 ||
           strcmp(mode, "contain") == 0 ||
           strcmp(mode, "stretch") == 0 ||
           strcmp(mode, "center") == 0;
}

static pid_t start_wallpaper(const char *socket_path,
                             const char *path,
                             const char *mode,
                             bool explicit_path)
{
    if (!socket_path || socket_path[0] == '\0' ||
        !path || path[0] == '\0' ||
        !mode || mode[0] == '\0') {
        return 0;
    }
    pid_t pid = fork();
    if (pid < 0) {
        if (explicit_path) {
            fprintf(stderr, "wm: failed to fork wm_wallpaper (errno=%d)\n", errno);
        }
        return 0;
    }
    if (pid == 0) {
        sigset_t empty_sigs;
        sigemptyset(&empty_sigs);
        sigprocmask(SIG_SETMASK, &empty_sigs, NULL);
        signal(SIGPIPE, SIG_DFL);
        for (int fd = 3; fd < 64; ++fd) {
            close(fd);
        }
        if (explicit_path) {
            execl("/bin/wm_wallpaper", "wm_wallpaper",
                  "--socket", socket_path,
                  "--wallpaper", path,
                  "--wallpaper-mode", mode,
                  "--explicit", (char *)NULL);
        } else {
            execl("/bin/wm_wallpaper", "wm_wallpaper",
                  "--socket", socket_path,
                  "--wallpaper", path,
                  "--wallpaper-mode", mode,
                  (char *)NULL);
        }
        _exit(127);
    }
    return pid;
}

#define WM_TIMER_FRAME  1u
#define WM_TIMER_PS2    2u

#define WM_UDATA_LISTEN ((void *)(uintptr_t)0xFFFF0001u)
#define WM_UDATA_KBD    ((void *)(uintptr_t)0xFFFF0002u)
#define WM_UDATA_MOUSE      ((void *)(uintptr_t)0xFFFF0003u)
#define WM_UDATA_TCP_LISTEN ((void *)(uintptr_t)0xFFFF0004u)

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

static void write_probe_state(const char *nonce, const wm_server_t *srv,
                              pid_t wp_pid,
                              uint64_t loop_wakes, bool force)
{
    if (!nonce || nonce[0] == '\0' || !srv) {
        return;
    }
    static uint32_t last_hash = 0;
    static bool has_written = false;

    const wm_scene_t *sc = &srv->scene;
    int wp_mapped = 0;
    if (wp_pid > 0) {
        for (uint32_t i = 0; i < sc->z_count; ++i) {
            const wm_window_t *w = wm_scene_get_window_const(sc, sc->z_order[i]);
            if (!w || !w->mapped || !w->passive || w->layer != WM_LAYER_BACKGROUND) {
                continue;
            }
            if (w->client_idx < WM_MAX_CLIENTS &&
                srv->clients[w->client_idx].in_use &&
                srv->clients[w->client_idx].peer_pid == (uint32_t)wp_pid) {
                wp_mapped = 1;
                break;
            }
        }
    }

    uint32_t h = 2166136261u;
    h = (h ^ wm_server_client_count(srv)) * 16777619u;
    h = (h ^ wm_server_mapped_window_count(srv)) * 16777619u;
    h = (h ^ sc->focused_win) * 16777619u;
    h = (h ^ sc->pointer_grab_win) * 16777619u;
    h = (h ^ sc->keyboard_grab_win) * 16777619u;
    h = (h ^ (uint32_t)sc->ptr_x) * 16777619u;
    h = (h ^ (uint32_t)sc->ptr_y) * 16777619u;
    h = (h ^ (uint32_t)wp_mapped) * 16777619u;
    h = (h ^ (uint32_t)wp_pid) * 16777619u;
    h = (h ^ sc->work_top) * 16777619u;
    h = (h ^ srv->clipboard_gen) * 16777619u;
    h = (h ^ srv->clipboard_len) * 16777619u;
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
            "wallpaper=%d\nwallpaper_pid=%d\nwork_top=%u\n"
            "loop_wakes=%llu\nclip_gen=%u\nclip_len=%u\n",
            sc->screen_w, sc->screen_h,
            wm_server_client_count(srv),
            wm_server_mapped_window_count(srv),
            sc->focused_win,
            sc->pointer_grab_win,
            sc->keyboard_grab_win,
            sc->ptr_x,
            sc->ptr_y,
            wp_mapped,
            (int)wp_pid,
            sc->work_top,
            (unsigned long long)loop_wakes,
            srv->clipboard_gen,
            srv->clipboard_len);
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
                "win_%u=id:%u,mapped:%d,fx:%d,fy:%d,fw:%d,fh:%d,cx:%d,cy:%d,cw:%d,ch:%d,layer:%u,zone:%u,passive:%d,pid:%u,title:%s\n",
                out_idx++, w->handle, w->mapped ? 1 : 0,
                fr.x, fr.y, fr.w, fr.h,
                cr.x, cr.y, cr.w, cr.h,
                w->layer, w->exclusive_zone, w->passive ? 1 : 0, pid,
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
            wm_scene_handle_pointer(scene, acc_x, acc_y, me->buttons, changed, me->wheel);
            acc_x = scene->ptr_x;
            acc_y = scene->ptr_y;
            cur_buttons = scene->ptr_buttons;
        }
    }
    if (has_pending_motion) {
        wm_scene_handle_pointer(scene, acc_x, acc_y, cur_buttons, 0u, 0);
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
    const char *exec_cmd = NULL;
    const char *wallpaper_path = WM_DEFAULT_WALLPAPER_PATH;
    const char *wallpaper_mode = "cover";
    bool wallpaper_explicit = false;
    bool disable_wallpaper = false;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--socket") == 0 && i + 1 < argc) {
            sock_path = argv[++i];
        } else if (strcmp(argv[i], "--listen-tcp") == 0 && i + 1 < argc) {
            listen_tcp = argv[++i];
        } else if (strcmp(argv[i], "--probe") == 0 && i + 1 < argc) {
            probe_nonce = argv[++i];
        } else if (strcmp(argv[i], "--exec") == 0 && i + 1 < argc) {
            exec_cmd = argv[++i];
        } else if (strcmp(argv[i], "--wallpaper") == 0 && i + 1 < argc) {
            wallpaper_path = argv[++i];
            wallpaper_explicit = true;
            disable_wallpaper = false;
        } else if (strcmp(argv[i], "--no-wallpaper") == 0) {
            disable_wallpaper = true;
        } else if (strcmp(argv[i], "--wallpaper-mode") == 0 && i + 1 < argc) {
            wallpaper_mode = argv[++i];
            if (!is_valid_wallpaper_mode(wallpaper_mode)) {
                fprintf(stderr, "wm: invalid wallpaper mode '%s' (expected cover|contain|stretch|center)\n",
                        wallpaper_mode);
                return 1;
            }
        } else {
            fprintf(stderr, "wm: unknown argument '%s'\n", argv[i]);
            return 1;
        }
    }

    signal(SIGPIPE, SIG_IGN);

    /* Block SIGINT/SIGTERM/SIGCHLD before fork() so EVFILT_SIGNAL consumes them
     * race-free without signal-before-wait or signal_clear_ignored() races. */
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

    int kbd_fd = open("/dev/keyboard", O_RDONLY | O_NONBLOCK);
    if (kbd_fd < 0) {
        fprintf(stderr, "wm: failed to open /dev/keyboard (errno=%d)\n", errno);
        gfx_release(gfx);
        gfx_close(gfx);
        return 1;
    }
    int mouse_fd = open("/dev/mouse", O_RDONLY | O_NONBLOCK);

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

    struct kevent init_ev[7];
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
    EV_SET(&init_ev[ninit++], SIGINT,  EVFILT_SIGNAL, EV_ADD, 0, 0, NULL);
    EV_SET(&init_ev[ninit++], SIGTERM, EVFILT_SIGNAL, EV_ADD, 0, 0, NULL);
    EV_SET(&init_ev[ninit++], SIGCHLD, EVFILT_SIGNAL, EV_ADD, 0, 0, NULL);
    if (kevent(kq, init_ev, ninit, NULL, 0, NULL) < 0) {
        fprintf(stderr, "wm: initial kevent registration failed (errno=%d)\n", errno);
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

    wm_render_state_t rs;
    wm_render_init(&rs);
    wm_render_frame(gfx, &srv, &rs);

    pid_t wp_pid = 0;
    if (!disable_wallpaper && wallpaper_path && wallpaper_path[0] != '\0') {
        wp_pid = start_wallpaper(sock_path, wallpaper_path, wallpaper_mode,
                                 wallpaper_explicit);
    }

    if (exec_cmd && exec_cmd[0] != '\0') {
        pid_t pid = fork();
        if (pid == 0) {
            /* Restore default signal mask and SIGPIPE for launched child. */
            sigset_t empty_sigs;
            sigemptyset(&empty_sigs);
            sigprocmask(SIG_SETMASK, &empty_sigs, NULL);
            signal(SIGPIPE, SIG_DFL);
            for (int fd = 3; fd < 64; ++fd) {
                close(fd);
            }
            setenv("WM_SOCKET", sock_path, 1);
            execl("/bin/sh", "sh", "-c", exec_cmd, (char *)NULL);
            _exit(127);
        }
    }

    uint64_t loop_wakes = 0;
    write_probe_state(probe_nonce, &srv, wp_pid, loop_wakes, true);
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
                } else if (ev->ident == SIGCHLD) {
                    pid_t reaped;
                    int status = 0;
                    while ((reaped = waitpid(-1, &status, WNOHANG)) > 0) {
                        if (wp_pid > 0 && reaped == wp_pid) {
                            if (WIFEXITED(status) && WEXITSTATUS(status) != 0) {
                                fprintf(stderr, "wm: wm_wallpaper[%d] exited with status %d\n",
                                        (int)reaped, WEXITSTATUS(status));
                            } else if (WIFSIGNALED(status)) {
                                fprintf(stderr, "wm: wm_wallpaper[%d] killed by signal %d\n",
                                        (int)reaped, WTERMSIG(status));
                            }
                            wp_pid = 0;
                        }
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

        write_probe_state(probe_nonce, &srv, wp_pid, loop_wakes, false);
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

    if (wp_pid > 0) {
        (void)kill(wp_pid, SIGTERM);
        pid_t wrc;
        while ((wrc = waitpid(wp_pid, NULL, 0)) < 0 && errno == EINTR) {
        }
        if (wrc != wp_pid) {
            fprintf(stderr, "wm: waitpid(%d) returned %d errno=%d\n",
                    (int)wp_pid, (int)wrc, errno);
        }
        wp_pid = 0;
    }
    if (tc_fd >= 0) {
        close(tc_fd);
    }
    wm_render_destroy(&rs);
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
