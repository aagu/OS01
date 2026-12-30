/* tools/tests/ui_gallery_golden_runner.c — Offscreen Golden PPM runner for /bin/ui_gallery.
 *
 * Renders the REAL user/ui_gallery/gallery_ui.c using libui + libgfx (zero libgui),
 * verifies Frame 2 identical idle frame yields 0 dirty rects, and dumps P6 PPM.
 */
#include <gfx_m3.h>
#include <ui/ui.h>
#include <ui/widgets.h>

#include "gallery_model.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int write_ppm(const char *path, const uint32_t *pixels, int32_t w, int32_t h)
{
    FILE *f = fopen(path, "wb");
    if (!f) {
        fprintf(stderr, "error: cannot open %s for writing\n", path);
        return -1;
    }
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    size_t row_bytes = (size_t)w * 3u;
    uint8_t *row = (uint8_t *)malloc(row_bytes);
    if (!row) {
        fclose(f);
        return -1;
    }
    for (int32_t y = 0; y < h; y++) {
        const uint32_t *src = pixels + (size_t)y * (size_t)w;
        for (int32_t x = 0; x < w; x++) {
            uint32_t p = src[x];
            row[x * 3 + 0] = (uint8_t)((p >> 16) & 0xFFu);
            row[x * 3 + 1] = (uint8_t)((p >> 8) & 0xFFu);
            row[x * 3 + 2] = (uint8_t)(p & 0xFFu);
        }
        if (fwrite(row, 1u, row_bytes, f) != row_bytes) {
            free(row);
            fclose(f);
            return -1;
        }
    }
    free(row);
    fclose(f);
    return 0;
}

int main(int argc, char **argv)
{
    const char *scene = "desktop_controls_sage_light";
    const char *out_ppm = NULL;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--scene") == 0 && i + 1 < argc) {
            scene = argv[++i];
        } else if (strcmp(argv[i], "--dump-ppm") == 0 && i + 1 < argc) {
            out_ppm = argv[++i];
        }
    }
    if (!out_ppm) {
        fprintf(stderr, "Usage: %s --scene <name> --dump-ppm <path>\n", argv[0]);
        return 2;
    }

    gallery_model_t model;
    gallery_model_init(&model);

    int32_t w = 1280, h = 720;
    uint32_t scale = 100u;

    if (strcmp(scene, "desktop_controls_sage_light") == 0) {
        w = 1280; h = 720; scale = 100u;
        model.seed = UI_SEED_SAGE; model.dark = false; model.active_tab = 0;
    } else if (strcmp(scene, "compact_vlist_slate_dark_150") == 0) {
        w = 1280; h = 720; scale = 150u;
        model.seed = UI_SEED_SLATE; model.dark = true; model.active_tab = 1;
    } else if (strcmp(scene, "desktop_input_dialog_orchid_light") == 0) {
        w = 1280; h = 720; scale = 100u;
        model.seed = UI_SEED_ORCHID; model.dark = false; model.active_tab = 2;
        model.dialog_open = true;
    } else if (strcmp(scene, "mobile_popover_clay_light") == 0) {
        w = 390; h = 844; scale = 100u;
        model.seed = UI_SEED_CLAY; model.dark = false; model.active_tab = 3;
        model.popover_open = true;
    } else {
        fprintf(stderr, "error: unknown scene '%s'\n", scene);
        return 2;
    }

    ui_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.viewport_w = w;
    cfg.viewport_h = h;
    cfg.scale_pct = scale;
    cfg.theme_seed = model.seed;
    cfg.theme_dark = model.dark;

    ui_ctx_t *ctx = ui_ctx_create(&cfg);
    if (!ctx) {
        fprintf(stderr, "error: ui_ctx_create failed\n");
        return 1;
    }

    uint32_t *fb = (uint32_t *)calloc((size_t)w * (size_t)h, sizeof(uint32_t));
    if (!fb) {
        ui_ctx_destroy(ctx);
        return 1;
    }
    gfx_surface_t surf;
    gfx_surface_init(&surf, fb, w, h, w);

    /* Frame 1: initial full render + settle persisted rects (e.g. Popover anchor & scrollbars) */
    ui_begin_frame(ctx);
    ui_gallery_build(ctx, &model);
    if (ui_end_frame(ctx) != 0) {
        fprintf(stderr, "error: frame 1 OOM\n");
        free(fb);
        ui_ctx_destroy(ctx);
        return 1;
    }
    ui_render(ctx, &surf);

    /* Frame 2: settled steady-state render */
    ui_begin_frame(ctx);
    ui_gallery_build(ctx, &model);
    if (ui_end_frame(ctx) != 0) {
        fprintf(stderr, "error: frame 2 OOM\n");
        free(fb);
        ui_ctx_destroy(ctx);
        return 1;
    }
    ui_render(ctx, &surf);

    /* Frame 3: identical idle frame must yield 0 dirty rects */
    ui_begin_frame(ctx);
    ui_gallery_build(ctx, &model);
    if (ui_end_frame(ctx) != 0) {
        fprintf(stderr, "error: frame 3 OOM\n");
        free(fb);
        ui_ctx_destroy(ctx);
        return 1;
    }
    uint32_t idle_dirty = 99u;
    (void)ui_dirty_rects(ctx, &idle_dirty);
    if (idle_dirty != 0u) {
        fprintf(stderr, "FAIL: scene '%s' idle frame emitted %u dirty rects (expected 0)\n",
                scene, idle_dirty);
        free(fb);
        ui_ctx_destroy(ctx);
        return 1;
    }

    int rc = write_ppm(out_ppm, fb, w, h);
    free(fb);
    ui_ctx_destroy(ctx);
    return rc == 0 ? 0 : 1;
}
