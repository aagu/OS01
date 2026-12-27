#include "wm_viewer_core.h"

#include <errno.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct wm_viewer_run_opts {
    const char *bind_ip;
    uint16_t    port;
    uint32_t    screen_w;
    uint32_t    screen_h;
    bool        headless;
    const char *dump_ppm_dir;
    uint32_t    max_frames;
    uint32_t    scale_pct;
    uint32_t    theme_seed;
    bool        dark_mode;
    uint8_t     focus_ring_dp;
} wm_viewer_run_opts_t;

extern int wm_viewer_run_sdl(const wm_viewer_run_opts_t *opts);

volatile sig_atomic_t g_stop = 0;

static void on_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

typedef struct headless_ctx {
    const char *dump_ppm_dir;
    uint32_t    frame_count;
    uint32_t    max_frames;
    bool        done;
} headless_ctx_t;

static void hl_surface_created(wm_viewer_core_t *core,
                               uint32_t viewer_win_id,
                               uint32_t width,
                               uint32_t height,
                               uint32_t flags,
                               const char *title,
                               void *user_data)
{
    (void)core;
    (void)flags;
    (void)user_data;
    fprintf(stderr, "wm-viewer[headless]: surface %u created (%ux%u title='%s')\n",
            viewer_win_id, width, height, title ? title : "");
}

static void hl_surface_destroyed(wm_viewer_core_t *core,
                                 uint32_t viewer_win_id,
                                 void *user_data)
{
    (void)core;
    (void)user_data;
    fprintf(stderr, "wm-viewer[headless]: surface %u destroyed\n", viewer_win_id);
}

static void hl_surface_commit(wm_viewer_core_t *core,
                              uint32_t viewer_win_id,
                              const uint32_t *pixels,
                              uint32_t width,
                              uint32_t height,
                              uint32_t stride,
                              const wm_rect_t *damage,
                              uint32_t damage_count,
                              void *user_data)
{
    (void)core;
    (void)damage;
    (void)damage_count;
    headless_ctx_t *ctx = (headless_ctx_t *)user_data;
    ctx->frame_count++;
    if (ctx->dump_ppm_dir && ctx->dump_ppm_dir[0] != '\0') {
        char path[512];
        snprintf(path, sizeof(path), "%s/win%u_frame%u.ppm",
                 ctx->dump_ppm_dir, viewer_win_id, ctx->frame_count);
        if (wm_viewer_write_ppm(path, pixels, width, height, stride) != 0) {
            fprintf(stderr, "wm-viewer[headless]: failed to write %s: %s\n",
                    path, strerror(errno));
        }
    }
    if (ctx->max_frames > 0 && ctx->frame_count >= ctx->max_frames) {
        ctx->done = true;
    }
}

static int run_headless(const wm_viewer_run_opts_t *opts)
{
    headless_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.dump_ppm_dir = opts->dump_ppm_dir;
    ctx.max_frames = opts->max_frames;

    wm_viewer_callbacks_t cbs = {
        .on_surface_created   = hl_surface_created,
        .on_surface_destroyed = hl_surface_destroyed,
        .on_surface_commit    = hl_surface_commit,
    };

    wm_viewer_core_t *core = wm_viewer_core_create(opts->screen_w, opts->screen_h, &cbs, &ctx);
    if (!core) {
        fprintf(stderr, "wm-viewer: failed to create core\n");
        return 1;
    }

    if (wm_viewer_core_listen_tcp(core, opts->bind_ip, opts->port) != 0) {
        perror("wm-viewer: listen_tcp");
        wm_viewer_core_destroy(core);
        return 1;
    }

    fprintf(stdout, "WM_VIEWER_LISTEN %s:%u\n",
            opts->bind_ip ? opts->bind_ip : "127.0.0.1",
            (unsigned)wm_viewer_core_get_port(core));
    fflush(stdout);

    while (!g_stop && !ctx.done) {
        if (wm_viewer_core_poll_once(core, 50) < 0) {
            break;
        }
    }

    wm_viewer_core_destroy(core);
    return 0;
}

static void print_usage(const char *argv0)
{
    fprintf(stderr,
            "Usage: %s [options]\n"
            "  --listen <ip>:<port>   Bind address and port (default: 127.0.0.1:7100)\n"
            "  --screen <W>x<H>       Advertised screen size (default: 1920x1080)\n"
            "  --scale <100..250>     HiDPI UI scale percent (default: OS01_SCALE or 100)\n"
            "  --seed sage|slate|orchid|clay  Material 3 seed color (default: sage)\n"
            "  --dark                 Use Dark Material 3 theme\n"
            "  --focus-ring <0..2>    High-contrast focus border width in dp (default: 0)\n"
            "  --headless             Run without SDL2 display (protocol + optional PPM dump)\n"
            "  --dump-ppm <dir>       Write each committed frame as PPM into <dir>\n"
            "  --max-frames <n>       Exit cleanly after <n> committed frames\n"
            "  --help                 Show this help message\n",
            argv0);
}

static bool parse_host_port(const char *spec, char *ip_buf, size_t ip_cap, uint16_t *out_port)
{
    const char *colon = strrchr(spec, ':');
    if (!colon || colon == spec || colon[1] == '\0') return false;
    size_t ip_len = (size_t)(colon - spec);
    if (ip_len >= ip_cap) return false;
    memcpy(ip_buf, spec, ip_len);
    ip_buf[ip_len] = '\0';
    char *end = NULL;
    unsigned long p = strtoul(colon + 1, &end, 10);
    if (!end || *end != '\0' || p > 65535ul) return false;
    *out_port = (uint16_t)p;
    return true;
}

int main(int argc, char **argv)
{
    char bind_ip[64] = "127.0.0.1";
    wm_viewer_run_opts_t opts;
    memset(&opts, 0, sizeof(opts));
    opts.bind_ip = bind_ip;
    opts.port = 7100u;
    opts.screen_w = 1920u;
    opts.screen_h = 1080u;
    opts.scale_pct = 100u;
    const char *env_scale = getenv("OS01_SCALE");
    if (env_scale && env_scale[0] != '\0') {
        int s = atoi(env_scale);
        if (s >= 100 && s <= 250) {
            opts.scale_pct = (uint32_t)s;
        }
    }
#ifdef WM_VIEWER_HEADLESS_ONLY
    opts.headless = true;
#endif

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            print_usage(argv[0]);
            return 0;
        } else if (strcmp(argv[i], "--listen") == 0 && i + 1 < argc) {
            if (!parse_host_port(argv[++i], bind_ip, sizeof(bind_ip), &opts.port)) {
                fprintf(stderr, "wm-viewer: invalid --listen value\n");
                return 2;
            }
        } else if (strcmp(argv[i], "--screen") == 0 && i + 1 < argc) {
            unsigned w = 0, h = 0;
            if (sscanf(argv[++i], "%ux%u", &w, &h) != 2 || w == 0 || h == 0 ||
                w > WM_MAX_SURFACE_DIM || h > WM_MAX_SURFACE_DIM) {
                fprintf(stderr, "wm-viewer: invalid --screen value\n");
                return 2;
            }
            opts.screen_w = w;
            opts.screen_h = h;
        } else if (strcmp(argv[i], "--scale") == 0 && i + 1 < argc) {
            int s = atoi(argv[++i]);
            if (s < 100 || s > 250) {
                fprintf(stderr, "wm-viewer: invalid --scale value (expected 100..250)\n");
                return 2;
            }
            opts.scale_pct = (uint32_t)s;
        } else if (strcmp(argv[i], "--seed") == 0 && i + 1 < argc) {
            const char *v = argv[++i];
            if (strcmp(v, "sage") == 0) opts.theme_seed = 0u;
            else if (strcmp(v, "slate") == 0) opts.theme_seed = 1u;
            else if (strcmp(v, "orchid") == 0) opts.theme_seed = 2u;
            else if (strcmp(v, "clay") == 0) opts.theme_seed = 3u;
            else {
                fprintf(stderr, "wm-viewer: invalid --seed value '%s'\n", v);
                return 2;
            }
        } else if (strcmp(argv[i], "--dark") == 0) {
            opts.dark_mode = true;
        } else if (strcmp(argv[i], "--focus-ring") == 0 && i + 1 < argc) {
            int fr = atoi(argv[++i]);
            if (fr < 0 || fr > 2) {
                fprintf(stderr, "wm-viewer: invalid --focus-ring value (expected 0..2)\n");
                return 2;
            }
            opts.focus_ring_dp = (uint8_t)fr;
        } else if (strcmp(argv[i], "--headless") == 0) {
            opts.headless = true;
        } else if (strcmp(argv[i], "--dump-ppm") == 0 && i + 1 < argc) {
            opts.dump_ppm_dir = argv[++i];
        } else if (strcmp(argv[i], "--max-frames") == 0 && i + 1 < argc) {
            opts.max_frames = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else {
            fprintf(stderr, "wm-viewer: unknown option '%s'\n", argv[i]);
            print_usage(argv[0]);
            return 2;
        }
    }

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGPIPE, SIG_IGN);

    if (opts.headless) {
        return run_headless(&opts);
    }
    return wm_viewer_run_sdl(&opts);
}
