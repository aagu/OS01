#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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

static volatile int g_stop = 0;

static void on_stop_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

static uint64_t monotonic_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000ull + (uint64_t)ts.tv_nsec / 1000000ull;
}

static void write_probe_state(const char *nonce, const wm_server_t *srv, bool force)
{
    if (!nonce || nonce[0] == '\0' || !srv) {
        return;
    }
    static uint32_t last_hash = 0;
    static bool has_written = false;

    const wm_scene_t *sc = &srv->scene;
    uint32_t h = 2166136261u;
    h = (h ^ wm_server_client_count(srv)) * 16777619u;
    h = (h ^ wm_server_mapped_window_count(srv)) * 16777619u;
    h = (h ^ sc->focused_win) * 16777619u;
    h = (h ^ sc->pointer_grab_win) * 16777619u;
    h = (h ^ sc->keyboard_grab_win) * 16777619u;
    h = (h ^ (uint32_t)sc->ptr_x) * 16777619u;
    h = (h ^ (uint32_t)sc->ptr_y) * 16777619u;
    for (uint32_t i = 0; i < sc->z_count; ++i) {
        const wm_window_t *w = wm_scene_get_window_const(sc, sc->z_order[i]);
        if (!w) {
            continue;
        }
        h = (h ^ w->handle) * 16777619u;
        h = (h ^ (uint32_t)w->frame_x) * 16777619u;
        h = (h ^ (uint32_t)w->frame_y) * 16777619u;
        h = (h ^ w->content_w) * 16777619u;
        h = (h ^ w->content_h) * 16777619u;
        h = (h ^ (uint32_t)(w->mapped ? 1u : 0u)) * 16777619u;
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
            "focused=%u\npointer_grab=%u\nkeyboard_grab=%u\nptr_x=%d\nptr_y=%d\n",
            sc->screen_w, sc->screen_h,
            wm_server_client_count(srv),
            wm_server_mapped_window_count(srv),
            sc->focused_win,
            sc->pointer_grab_win,
            sc->keyboard_grab_win,
            sc->ptr_x,
            sc->ptr_y);
    for (uint32_t i = 0; i < sc->z_count; ++i) {
        const wm_window_t *w = wm_scene_get_window_const(sc, sc->z_order[i]);
        if (!w) {
            continue;
        }
        wm_irect_t fr = wm_window_frame_rect(w);
        wm_irect_t cr = wm_window_content_rect(w);
        fprintf(fp,
                "win_%u=id:%u,mapped:%d,fx:%d,fy:%d,fw:%d,fh:%d,cx:%d,cy:%d,cw:%d,ch:%d,title:%s\n",
                i, w->handle, w->mapped ? 1 : 0,
                fr.x, fr.y, fr.w, fr.h,
                cr.x, cr.y, cr.w, cr.h,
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

int main(int argc, char **argv)
{
    const char *sock_path = WM_DEFAULT_SOCKET_PATH;
    const char *probe_nonce = NULL;
    const char *exec_cmd = NULL;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--socket") == 0 && i + 1 < argc) {
            sock_path = argv[++i];
        } else if (strcmp(argv[i], "--probe") == 0 && i + 1 < argc) {
            probe_nonce = argv[++i];
        } else if (strcmp(argv[i], "--exec") == 0 && i + 1 < argc) {
            exec_cmd = argv[++i];
        } else {
            fprintf(stderr, "wm: unknown argument '%s'\n", argv[i]);
            return 1;
        }
    }

    signal(SIGPIPE, SIG_IGN);
    signal(SIGINT, on_stop_signal);
    signal(SIGTERM, on_stop_signal);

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

    wm_render_state_t rs;
    wm_render_init(&rs);
    wm_render_frame(gfx, &srv, &rs);

    if (exec_cmd && exec_cmd[0] != '\0') {
        pid_t pid = fork();
        if (pid == 0) {
            for (int fd = 3; fd < 64; ++fd) {
                close(fd);
            }
            setenv("WM_SOCKET", sock_path, 1);
            execl("/bin/sh", "sh", "-c", exec_cmd, (char *)NULL);
            _exit(127);
        }
    }

    write_probe_state(probe_nonce, &srv, true);

    const uint64_t frame_interval_ms = 16ull;
    uint64_t last_present_ms = monotonic_ms();
    bool render_pending = false;

    while (!g_stop) {
        struct pollfd pfds[3u + WM_MAX_CLIENTS];
        int client_map[3u + WM_MAX_CLIENTS];
        nfds_t nfds = 0;

        pfds[nfds] = (struct pollfd){
            .fd = srv.listen_fd,
            .events = POLLIN,
            .revents = 0,
        };
        client_map[nfds++] = -1;

        pfds[nfds] = (struct pollfd){
            .fd = kbd_fd,
            .events = POLLIN,
            .revents = 0,
        };
        client_map[nfds++] = -2;

        if (mouse_fd >= 0) {
            pfds[nfds] = (struct pollfd){
                .fd = mouse_fd,
                .events = POLLIN,
                .revents = 0,
            };
            client_map[nfds++] = -3;
        }

        for (uint32_t i = 0; i < WM_MAX_CLIENTS; ++i) {
            if (!srv.clients[i].in_use) {
                continue;
            }
            short ev = POLLIN;
            if (srv.clients[i].tx_len > 0u) {
                ev |= POLLOUT;
            }
            pfds[nfds] = (struct pollfd){
                .fd = srv.clients[i].fd,
                .events = ev,
                .revents = 0,
            };
            client_map[nfds++] = (int)i;
        }

        int poll_timeout = 20;
        if (render_pending) {
            uint64_t now_ms = monotonic_ms();
            uint64_t elapsed = (now_ms >= last_present_ms) ? (now_ms - last_present_ms) : frame_interval_ms;
            poll_timeout = (elapsed >= frame_interval_ms) ? 0 : (int)(frame_interval_ms - elapsed);
        }
        int pr = poll(pfds, nfds, poll_timeout);
        if (pr < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }

        bool immediate_present = false;
        for (nfds_t pi = 0; pi < nfds; ++pi) {
            short rev = pfds[pi].revents;
            if (rev == 0) {
                continue;
            }
            int tag = client_map[pi];
            if (tag == -1) {
                if ((rev & POLLIN) != 0) {
                    wm_server_accept_pending(&srv);
                }
            } else if (tag == -2) {
                if ((rev & POLLIN) != 0) {
                    drain_keyboard(kbd_fd, &ps2, &srv.scene);
                    immediate_present = true;
                }
            } else if (tag == -3) {
                if ((rev & POLLIN) != 0) {
                    drain_mouse(mouse_fd, &srv.scene);
                }
            } else {
                uint32_t ci = (uint32_t)tag;
                if ((rev & (POLLHUP | POLLERR | POLLNVAL)) != 0) {
                    wm_server_drop_client(&srv, ci);
                    immediate_present = true;
                    continue;
                }
                if ((rev & POLLIN) != 0) {
                    wm_server_handle_client_read(&srv, ci);
                    immediate_present = true;
                }
                if ((rev & POLLOUT) != 0 && srv.clients[ci].in_use) {
                    wm_server_flush_client(&srv, ci);
                }
            }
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

        while (waitpid(-1, NULL, WNOHANG) > 0) {
        }

        write_probe_state(probe_nonce, &srv, false);
    }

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
