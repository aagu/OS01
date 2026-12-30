/*
 * tools/tests/ui_core_golden_runner.c
 *
 * Headless PPM golden renderer for GUI-7B libui declarative UI core.
 * Renders 3 deterministic scenes across all 3 responsive form factors:
 *   - desktop_sage_light     (1280x720 @ 100%, Sage Light,  UI_FORM_DESKTOP)
 *   - compact_slate_dark_150 (1280x720 @ 150%, Slate Dark,  UI_FORM_COMPACT)
 *   - mobile_orchid_light    (390x844  @ 100%, Orchid Light, UI_FORM_MOBILE)
 *
 * Also asserts frame-2 identical idle frame produces 0 dirty rects.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <gfx_icon.h>
#include <gfx_m3.h>
#include <ui/ui.h>

static int write_ppm(const char *path, const uint32_t *pixels, uint32_t w, uint32_t h)
{
    FILE *fp = fopen(path, "wb");
    if (!fp) return -1;
    if (fprintf(fp, "P6\n%u %u\n255\n", w, h) < 0) {
        fclose(fp);
        return -1;
    }
    uint8_t *row = (uint8_t *)malloc((size_t)w * 3u);
    if (!row) {
        fclose(fp);
        return -1;
    }
    for (uint32_t y = 0; y < h; y++) {
        const uint32_t *src = pixels + (size_t)y * w;
        for (uint32_t x = 0; x < w; x++) {
            uint32_t c = src[x];
            row[x * 3u + 0u] = (uint8_t)((c >> 16) & 0xFFu);
            row[x * 3u + 1u] = (uint8_t)((c >> 8) & 0xFFu);
            row[x * 3u + 2u] = (uint8_t)(c & 0xFFu);
        }
        if (fwrite(row, 1u, (size_t)w * 3u, fp) != (size_t)w * 3u) {
            free(row);
            fclose(fp);
            return -1;
        }
    }
    free(row);
    return (fclose(fp) == 0) ? 0 : -1;
}

/* Custom canvas escape-hatch demo: deterministic integer bar chart */
static void draw_bar_chart(gfx_surface_t *s, ui_rect_t bounds,
                           const ui_interact_t *interact, void *user)
{
    (void)interact;
    const ui_color_scheme_t *sc = (const ui_color_scheme_t *)user;
    if (!s || !sc || bounds.w <= 8 || bounds.h <= 8) return;

    gfx_m3_fill_rrect(s, bounds.x, bounds.y, bounds.w, bounds.h, 8, sc->surface_container_low);
    const int32_t vals[6] = { 35, 68, 52, 90, 74, 46 };
    int32_t pad = 12;
    int32_t avail_w = bounds.w - pad * 2;
    int32_t avail_h = bounds.h - pad * 2;
    if (avail_w <= 12 || avail_h <= 12) return;

    int32_t gap = 8;
    int32_t bar_w = (avail_w - gap * 5) / 6;
    if (bar_w < 4) bar_w = 4;

    for (int i = 0; i < 6; i++) {
        int32_t bh = (avail_h * vals[i]) / 100;
        int32_t bx = bounds.x + pad + i * (bar_w + gap);
        int32_t by = bounds.y + pad + (avail_h - bh);
        uint32_t col = (i == 3) ? sc->primary : sc->secondary;
        gfx_m3_fill_rrect(s, bx, by, bar_w, bh, 4, col);
    }
}

static void build_demo_scene(ui_ctx_t *ctx)
{
    const ui_color_scheme_t *sc = ui_get_theme(ctx);
    ui_form_factor_t ff = ui_form_factor(ctx);

    ui_text_style_t title_ts = {
        .family = GFX_FONT_FAMILY_SANS,
        .size_dp = 18,
        .color_argb = sc->on_surface,
        .max_lines = 1,
        .wrap = false
    };
    ui_text_style_t body_ts = {
        .family = GFX_FONT_FAMILY_SANS,
        .size_dp = 14,
        .color_argb = sc->on_surface_variant,
        .max_lines = 4,
        .wrap = true
    };
    ui_text_style_t chip_ts = {
        .family = GFX_FONT_FAMILY_SANS,
        .size_dp = 12,
        .color_argb = sc->on_secondary_container,
        .max_lines = 1,
        .wrap = false
    };

    UI_COLUMN(ctx, "root", ((ui_style_t){
        .w = UI_SIZE_GROW(1),
        .h = UI_SIZE_GROW(1),
        .bg_argb = sc->surface,
        .padding = UI_EDGES_ALL(16),
        .gap_dp = 12
    })) {
        /* Header bar */
        UI_ROW(ctx, "header", ((ui_style_t){
            .w = UI_SIZE_GROW(1),
            .h = UI_SIZE_FIXED(48),
            .bg_argb = sc->surface_container_high,
            .radius_dp = 12,
            .elevation = 1,
            .padding = UI_EDGES_XY(14, 0),
            .gap_dp = 10,
            .align = UI_ALIGN_CENTER
        })) {
            ui_icon(ctx, "hdr_icon", GFX_ICON_OVERVIEW, 20, sc->primary);
            ui_text(ctx, "hdr_title",
                    (ff == UI_FORM_DESKTOP) ? "OS01 Declarative UI — Desktop"
                    : (ff == UI_FORM_COMPACT) ? "OS01 UI — Compact 150%"
                    : "OS01 Mobile",
                    title_ts);
            ui_spacer(ctx, 1);
            ui_rect(ctx, "hdr_pill", ((ui_style_t){
                .w = UI_SIZE_FIXED(12),
                .h = UI_SIZE_FIXED(12),
                .radius_dp = 6,
                .bg_argb = sc->primary
            }));
        }

        /* Body: Row on Desktop/Compact, Column on Mobile */
        ui_dir_t body_dir = (ff == UI_FORM_MOBILE) ? UI_DIR_COLUMN : UI_DIR_ROW;
        UI_BOX(ctx, "body", ((ui_style_t){
            .dir = body_dir,
            .w = UI_SIZE_GROW(1),
            .h = UI_SIZE_GROW(1),
            .gap_dp = 12
        })) {
            /* Sidebar / Nav strip */
            if (ff != UI_FORM_MOBILE) {
                int32_t nav_w = (ff == UI_FORM_DESKTOP) ? 200 : 140;
                UI_COLUMN(ctx, "sidebar", ((ui_style_t){
                    .w = UI_SIZE_FIXED(nav_w),
                    .h = UI_SIZE_GROW(1),
                    .bg_argb = sc->surface_container,
                    .radius_dp = 12,
                    .padding = UI_EDGES_ALL(12),
                    .gap_dp = 8
                })) {
                    const char *labels[3] = { "Overview", "Layout", "Canvas" };
                    const gfx_icon_id_t icons[3] = { GFX_ICON_OVERVIEW, GFX_ICON_FILES, GFX_ICON_SETTINGS };
                    for (int i = 0; i < 3; i++) {
                        UI_ID_INDEX(ctx, (uint64_t)i) {
                            UI_ROW(ctx, "nav_item", ((ui_style_t){
                                .w = UI_SIZE_GROW(1),
                                .h = UI_SIZE_FIXED(36),
                                .bg_argb = (i == 0) ? sc->secondary_container : 0u,
                                .radius_dp = 8,
                                .padding = UI_EDGES_XY(10, 0),
                                .gap_dp = 8,
                                .align = UI_ALIGN_CENTER
                            })) {
                                ui_icon(ctx, "ic", icons[i], 18,
                                        (i == 0) ? sc->on_secondary_container : sc->on_surface_variant);
                                ui_text(ctx, "lb", labels[i], chip_ts);
                            }
                        }
                    }
                }
            }

            /* Main content column */
            UI_COLUMN(ctx, "main", ((ui_style_t){
                .w = UI_SIZE_GROW(1),
                .h = UI_SIZE_GROW(1),
                .gap_dp = 12
            })) {
                /* Card 1: Elevated L2 card with CJK + Latin wrapping */
                UI_COLUMN(ctx, "card_text", ((ui_style_t){
                    .w = UI_SIZE_GROW(1),
                    .h = UI_SIZE_FIT(),
                    .bg_argb = sc->surface_container_low,
                    .border_argb = sc->outline_variant,
                    .border_w_dp = 1,
                    .radius_dp = 12,
                    .elevation = 2,
                    .padding = UI_EDGES_ALL(14),
                    .gap_dp = 8
                })) {
                    ui_text(ctx, "c_hdr", "Flexbox + CJK \xE5\xA3\xB0\xE6\x98\x8E\xE5\xBC\x8F\xE5\xB8\x83\xE5\xB1\x80", title_ts);
                    ui_text(ctx, "c_body",
                            "Pure-integer 3-pass Flexbox with \xE4\xB8\xAD\xE6\x96\x87\xE6\x8D\xA2\xE8\xA1\x8C, "
                            "zero per-frame malloc, and minimal dirty-rect diffing.",
                            body_ts);

                    /* Wrapped chip row */
                    UI_ROW(ctx, "chips", ((ui_style_t){
                        .w = UI_SIZE_GROW(1),
                        .h = UI_SIZE_FIT(),
                        .wrap = true,
                        .gap_dp = 8,
                        .cross_gap_dp = 6
                    })) {
                        const char *tags[4] = { "Arena", "Zero-FP", "Diff", "MD3" };
                        for (int i = 0; i < 4; i++) {
                            UI_ID_INDEX(ctx, (uint64_t)i) {
                                UI_ROW(ctx, "chip", ((ui_style_t){
                                    .w = UI_SIZE_FIT(),
                                    .h = UI_SIZE_FIXED(26),
                                    .bg_argb = sc->secondary_container,
                                    .radius_dp = 13,
                                    .padding = UI_EDGES_XY(10, 0),
                                    .align = UI_ALIGN_CENTER
                                })) {
                                    ui_text(ctx, "t", tags[i], chip_ts);
                                }
                            }
                        }
                    }
                }

                /* Card 2: UI_CUSTOM_CANVAS bar chart */
                UI_COLUMN(ctx, "card_canvas", ((ui_style_t){
                    .w = UI_SIZE_GROW(1),
                    .h = UI_SIZE_GROW(1),
                    .min_h_dp = 120,
                    .bg_argb = sc->surface_container,
                    .radius_dp = 12,
                    .elevation = 1,
                    .padding = UI_EDGES_ALL(12),
                    .gap_dp = 8
                })) {
                    ui_text(ctx, "cv_hdr", "Custom Canvas Escape Hatch", title_ts);
                    UI_CUSTOM_CANVAS(ctx, "chart", ((ui_style_t){
                        .w = UI_SIZE_GROW(1),
                        .h = UI_SIZE_GROW(1)
                    }), draw_bar_chart, (void *)sc, 1u);
                }
            }
        }
    }
}

int main(int argc, char **argv)
{
    const char *scene = NULL;
    const char *out_ppm = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--scene") == 0 && i + 1 < argc) {
            scene = argv[++i];
        } else if (strcmp(argv[i], "--dump-ppm") == 0 && i + 1 < argc) {
            out_ppm = argv[++i];
        }
    }
    if (!scene || !out_ppm) {
        fprintf(stderr, "Usage: %s --scene <name> --dump-ppm <path>\n", argv[0]);
        return 2;
    }

    int32_t w = 1280, h = 720;
    uint32_t scale = 100;
    ui_seed_t seed = UI_SEED_SAGE;
    bool dark = false;

    if (strcmp(scene, "desktop_sage_light") == 0) {
        w = 1280; h = 720; scale = 100; seed = UI_SEED_SAGE; dark = false;
    } else if (strcmp(scene, "compact_slate_dark_150") == 0) {
        w = 1280; h = 720; scale = 150; seed = UI_SEED_SLATE; dark = true;
    } else if (strcmp(scene, "mobile_orchid_light") == 0) {
        w = 390; h = 844; scale = 100; seed = UI_SEED_ORCHID; dark = false;
    } else {
        fprintf(stderr, "Unknown scene: %s\n", scene);
        return 2;
    }

    ui_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.viewport_w = w;
    cfg.viewport_h = h;
    cfg.scale_pct = scale;
    cfg.theme_seed = seed;
    cfg.theme_dark = dark;

    ui_ctx_t *ctx = ui_ctx_create(&cfg);
    if (!ctx) {
        fprintf(stderr, "ui_ctx_create failed\n");
        return 1;
    }

    uint32_t *pixels = (uint32_t *)calloc((size_t)w * (size_t)h, sizeof(uint32_t));
    if (!pixels) {
        ui_ctx_destroy(ctx);
        return 1;
    }
    gfx_surface_t surf;
    gfx_surface_init(&surf, pixels, w, h, w);

    /* Frame 1: full render */
    ui_begin_frame(ctx);
    build_demo_scene(ctx);
    if (ui_end_frame(ctx) != 0) {
        fprintf(stderr, "frame 1 failed (arena OOM)\n");
        free(pixels);
        ui_ctx_destroy(ctx);
        return 1;
    }
    uint32_t dcnt1 = 0;
    (void)ui_dirty_rects(ctx, &dcnt1);
    if (dcnt1 != 1u) {
        fprintf(stderr, "expected 1 full-screen dirty rect on frame 1, got %u\n", dcnt1);
        free(pixels);
        ui_ctx_destroy(ctx);
        return 1;
    }
    ui_render(ctx, &surf);

    /* Frame 2: identical idle frame must yield 0 dirty rects */
    ui_begin_frame(ctx);
    build_demo_scene(ctx);
    if (ui_end_frame(ctx) != 0) {
        fprintf(stderr, "frame 2 failed\n");
        free(pixels);
        ui_ctx_destroy(ctx);
        return 1;
    }
    uint32_t dcnt2 = 0;
    (void)ui_dirty_rects(ctx, &dcnt2);
    if (dcnt2 != 0u) {
        fprintf(stderr, "expected 0 dirty rects on idle frame 2, got %u\n", dcnt2);
        free(pixels);
        ui_ctx_destroy(ctx);
        return 1;
    }

    int rc = write_ppm(out_ppm, pixels, (uint32_t)w, (uint32_t)h);
    free(pixels);
    ui_ctx_destroy(ctx);
    return (rc == 0) ? 0 : 1;
}
