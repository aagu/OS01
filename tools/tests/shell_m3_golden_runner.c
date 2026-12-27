/* tools/tests/shell_m3_golden_runner.c — GUI-6D Headless 6-Scene Golden PPM Renderer.
 *
 * Composites wm_shell's real persistent chrome surfaces and active Overlay onto a
 * full-screen XRGB8888 canvas and writes P6 PPM for SHA-256 visual regression testing.
 */
#include "gfx_m3.h"
#include "gfx_tokens.h"
#include "shell_apps.h"
#include "shell_layout.h"
#include "shell_render.h"
#include "shell_state.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void compute_surface_pos(const shell_surface_spec_t *spec,
                                int32_t sw, int32_t sh,
                                int32_t *out_x, int32_t *out_y)
{
    uint32_t a = spec->params.anchor;
    int32_t w = (int32_t)spec->width;
    int32_t h = (int32_t)spec->height;
    int32_t x = 0;
    int32_t y = 0;

    if ((a & WM_LAYER_ANCHOR_LEFT) != 0u) {
        x = (int32_t)spec->params.margin_left;
    } else if ((a & WM_LAYER_ANCHOR_RIGHT) != 0u) {
        x = sw - w - (int32_t)spec->params.margin_right;
    } else if (spec->params.layer == WM_LAYER_OVERLAY) {
        x = (sw - w) / 2;
    }

    if ((a & WM_LAYER_ANCHOR_TOP) != 0u) {
        y = (int32_t)spec->params.margin_top;
    } else if ((a & WM_LAYER_ANCHOR_BOTTOM) != 0u) {
        y = sh - h - (int32_t)spec->params.margin_bottom;
    } else if (spec->params.layer == WM_LAYER_OVERLAY) {
        y = (sh - h) / 2;
    }

    *out_x = x;
    *out_y = y;
}

static void composite_slot(gfx_surface_t *screen, const shell_state_t *st,
                           shell_surface_slot_t slot,
                           const shell_surface_spec_t *spec)
{
    if (!spec || !spec->active || spec->width == 0u || spec->height == 0u) {
        return;
    }
    size_t px_count = (size_t)spec->width * (size_t)spec->height;
    uint32_t *buf = (uint32_t *)calloc(px_count, sizeof(uint32_t));
    if (!buf) {
        fprintf(stderr, "OOM allocating surface buffer\n");
        exit(2);
    }
    gfx_surface_t surf;
    gfx_surface_init(&surf, buf, (int32_t)spec->width, (int32_t)spec->height,
                     (int32_t)spec->width);
    shell_render_surface(&surf, st, slot);

    int32_t dx = 0, dy = 0;
    compute_surface_pos(spec, screen->width, screen->height, &dx, &dy);
    gfx_m3_blit_xrgb(screen, dx, dy, buf, spec->width * 4u, spec->width, spec->height);
    free(buf);
}

static int write_ppm(const char *path, const gfx_surface_t *s)
{
    FILE *fp = fopen(path, "wb");
    if (!fp) {
        perror(path);
        return -1;
    }
    fprintf(fp, "P6\n%d %d\n255\n", s->width, s->height);
    for (int32_t y = 0; y < s->height; y++) {
        for (int32_t x = 0; x < s->width; x++) {
            uint32_t px = s->pixels[y * s->stride_px + x];
            uint8_t rgb[3] = {
                (uint8_t)((px >> 16) & 0xFFu),
                (uint8_t)((px >> 8) & 0xFFu),
                (uint8_t)(px & 0xFFu),
            };
            if (fwrite(rgb, 1, 3, fp) != 3) {
                fclose(fp);
                return -1;
            }
        }
    }
    fclose(fp);
    return 0;
}

static void populate_sample_windows(shell_state_t *st, uint32_t scale_pct,
                                    shell_form_factor_t ff, bool dark)
{
    wm_evt_shell_window_list_t hdr;
    wm_shell_window_info_t wins[2];
    memset(&hdr, 0, sizeof(hdr));
    memset(wins, 0, sizeof(wins));

    hdr.generation = 1u;
    hdr.count = 2u;
    hdr.focused_handle = 101u;
    hdr.form_factor = (uint32_t)ff;
    hdr.scale_pct = scale_pct;
    hdr.flags = dark ? WM_SHELL_STATE_DARK_MODE : 0u;

    wins[0].handle = 101u;
    wins[0].frame_w = 640u;
    wins[0].frame_h = 420u;
    wins[0].mode = (ff == SHELL_FORM_COMPACT) ? WM_SHELL_MODE_TILED_LEFT : WM_SHELL_MODE_FLOATING;
    wins[0].flags = WM_SHELL_WIN_FOCUSED;
    snprintf(wins[0].title, sizeof(wins[0].title), "Terminal - /bin/sh");

    wins[1].handle = 102u;
    wins[1].frame_w = 600u;
    wins[1].frame_h = 400u;
    wins[1].mode = (ff == SHELL_FORM_COMPACT) ? WM_SHELL_MODE_TILED_RIGHT : WM_SHELL_MODE_FLOATING;
    snprintf(wins[1].title, sizeof(wins[1].title), "OS01 Monitor");

    shell_state_apply_window_list(st, &hdr, wins, 2u);
}

int main(int argc, char **argv)
{
    const char *scene = NULL;
    const char *out_path = NULL;
    for (int i = 1; i + 1 < argc; i++) {
        if (strcmp(argv[i], "--scene") == 0) {
            scene = argv[++i];
        } else if (strcmp(argv[i], "--dump-ppm") == 0) {
            out_path = argv[++i];
        }
    }
    if (!scene || !out_path) {
        fprintf(stderr, "usage: %s --scene <name> --dump-ppm <path>\n", argv[0]);
        return 1;
    }

    uint32_t sw = 1280u, sh = 720u, scale = 100u;
    gfx_seed_t seed = GFX_SEED_SAGE;
    bool dark = false;
    shell_overlay_kind_t ov = SHELL_OVERLAY_NONE;
    bool with_windows = true;

    if (strcmp(scene, "desktop_launcher") == 0) {
        ov = SHELL_OVERLAY_LAUNCHER;
    } else if (strcmp(scene, "desktop_control") == 0) {
        dark = true;
        ov = SHELL_OVERLAY_CONTROL;
    } else if (strcmp(scene, "compact_overview") == 0) {
        scale = 150u;
        ov = SHELL_OVERLAY_OVERVIEW;
    } else if (strcmp(scene, "compact_control") == 0) {
        scale = 150u;
        dark = true;
        ov = SHELL_OVERLAY_CONTROL;
    } else if (strcmp(scene, "mobile_home") == 0) {
        sw = 390u; sh = 844u; scale = 100u;
        seed = GFX_SEED_SLATE;
        with_windows = false;
    } else if (strcmp(scene, "mobile_overview") == 0) {
        sw = 390u; sh = 844u; scale = 100u;
        seed = GFX_SEED_SLATE;
        ov = SHELL_OVERLAY_OVERVIEW;
    } else {
        fprintf(stderr, "unknown scene: %s\n", scene);
        return 1;
    }

    shell_state_t st;
    shell_state_init(&st, sw, sh, scale, seed, dark, false, true);
    shell_state_set_telemetry(&st, 340, 520, true, false);
    if (with_windows) {
        populate_sample_windows(&st, scale, st.form_factor, dark);
    }
    if (ov == SHELL_OVERLAY_LAUNCHER) {
        shell_state_handle_hotkey(&st, WM_SHELL_HK_LAUNCHER, 1000ull);
    } else if (ov == SHELL_OVERLAY_OVERVIEW) {
        shell_state_handle_hotkey(&st, WM_SHELL_HK_OVERVIEW, 1000ull);
    } else if (ov == SHELL_OVERLAY_CONTROL) {
        if (st.form_factor == SHELL_FORM_DESKTOP) {
            shell_state_handle_click(&st, SHELL_SURFACE_STATUS_PILL, 10, 10, 1000ull);
        } else {
            shell_state_handle_click(&st, SHELL_SURFACE_TOPBAR, (int32_t)sw - 20, 10, 1000ull);
        }
    }

    uint32_t *fb = (uint32_t *)calloc((size_t)sw * (size_t)sh, sizeof(uint32_t));
    if (!fb) {
        return 2;
    }
    gfx_surface_t screen;
    gfx_surface_init(&screen, fb, (int32_t)sw, (int32_t)sh, (int32_t)sw);
    gfx_m3_fill_rect(&screen, 0, 0, (int32_t)sw, (int32_t)sh, st.theme.scheme.surface);

    /* Composite persistent chrome */
    composite_slot(&screen, &st, SHELL_SURFACE_TOPBAR, &st.chrome_layout.chrome[SHELL_SURFACE_TOPBAR]);
    composite_slot(&screen, &st, SHELL_SURFACE_PRIMARY_BAR, &st.chrome_layout.chrome[SHELL_SURFACE_PRIMARY_BAR]);
    composite_slot(&screen, &st, SHELL_SURFACE_STATUS_PILL, &st.chrome_layout.chrome[SHELL_SURFACE_STATUS_PILL]);
    if (st.form_factor == SHELL_FORM_MOBILE && st.visible_normal_count == 0u) {
        composite_slot(&screen, &st, SHELL_SURFACE_MOBILE_HOME,
                       &st.chrome_layout.chrome[SHELL_SURFACE_MOBILE_HOME]);
    }
    /* Composite active overlay on top */
    if (st.active_overlay != SHELL_OVERLAY_NONE) {
        composite_slot(&screen, &st, SHELL_SURFACE_OVERLAY, &st.overlay_spec);
    }

    int rc = write_ppm(out_path, &screen);
    free(fb);
    return rc == 0 ? 0 : 1;
}
