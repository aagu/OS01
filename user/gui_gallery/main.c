/*
 * user/gui_gallery/main.c — OS01 GUI-6A Material Design 3 Component Gallery
 *
 * Showcases all 13 Material 3 core widgets, all 22 Material Symbols alpha-mask
 * icons, 8 pre-generated tonal palettes (4 seeds x Light/Dark), CJK + Latin
 * typography, HiDPI scaling (100%/150%/200%), and high-contrast focus ring.
 *
 * Pure C11, integer-only, zero floating-point.
 *
 * Usage:
 *   gui_gallery [--seed sage|slate|orchid|clay] [--dark|--light]
 *               [--scale 100|150|200] [--high-contrast]
 *               [--width W] [--height H] [--dump-ppm <path>]
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <gui/gui_m3_widgets.h>

#ifndef OS01_HOST_GALLERY
#include <errno.h>
#include <gfx.h>
#include <unistd.h>
#endif

typedef struct gallery_opts {
    gfx_seed_t  seed;
    int         dark_mode;
    uint32_t    scale_pct;
    int         high_contrast;
    int32_t     width;
    int32_t     height;
    const char *dump_ppm_path;
} gallery_opts_t;

static int32_t dp(const gui_m3_theme_t *t, int32_t v)
{
    return gui_dp_to_px(v, t->scale_pct);
}

static void fill_bg(gfx_surface_t *s, uint32_t argb)
{
    size_t n = (size_t)s->width * (size_t)s->height;
    for (size_t i = 0; i < n; i++) {
        s->pixels[i] = argb;
    }
}

static const char *seed_label(gfx_seed_t seed)
{
    switch (seed) {
    case GFX_SEED_SAGE:   return "Sage";
    case GFX_SEED_SLATE:  return "Slate";
    case GFX_SEED_ORCHID: return "Orchid";
    case GFX_SEED_CLAY:   return "Clay";
    default:              return "Sage";
    }
}

static void render_gallery(gfx_surface_t *s, const gui_m3_theme_t *t)
{
    const gfx_color_scheme_t *cs = &t->scheme;
    fill_bg(s, cs->surface);

    int32_t rail_w = dp(t, 80);
    int32_t bar_h  = dp(t, 68);
    int32_t pad    = dp(t, 16);

    /* ── 1. NavigationRail (left) ─────────────────────────────── */
    gui_m3_nav_rail_t rail = {
        .x = 0, .y = 0, .w = rail_w, .h = s->height,
        .count = 5, .selected_index = 0, .hovered_index = 2,
        .items = {
            { GFX_ICON_APPS,     "组件" },
            { GFX_ICON_TERMINAL, "终端" },
            { GFX_ICON_FILES,    "文件" },
            { GFX_ICON_MONITOR,  "监控" },
            { GFX_ICON_SETTINGS, "设置" },
        },
    };
    gui_m3_nav_rail_draw(s, t, &rail);

    /* ── 2. NavigationBar (bottom) ────────────────────────────── */
    gui_m3_nav_bar_t nav_bar = {
        .x = rail_w, .y = s->height - bar_h,
        .w = s->width - rail_w, .h = bar_h,
        .count = 4, .selected_index = 1, .hovered_index = -1,
        .items = {
            { GFX_ICON_OVERVIEW, "总览" },
            { GFX_ICON_APPS,     "Gallery" },
            { GFX_ICON_PACKAGES, "软件包" },
            { GFX_ICON_SETTINGS, "系统" },
        },
    };
    gui_m3_nav_bar_draw(s, t, &nav_bar);

    /* ── Content area origin ──────────────────────────────────── */
    int32_t cx = rail_w + pad;
    int32_t cy = pad;
    int32_t cw = s->width - rail_w - pad * 2;

    /* Header title + SearchBar */
    char header[96];
    snprintf(header, sizeof(header), "OS01 Material 3 · %s %s %u%%",
             seed_label(t->seed), t->dark_mode ? "Dark" : "Light",
             (unsigned)t->scale_pct);
    gfx_cjk_draw_text(s, header, cx, cy + dp(t, 8), t->scale_pct, cs->on_surface);

    gui_m3_search_bar_t search = {
        .x = cx + cw - dp(t, 300), .y = cy,
        .w = dp(t, 300), .h = dp(t, 44),
        .placeholder = "搜索组件、图标或设置...",
        .query = "",
        .state = GUI_M3_STATE_FOCUSED,
    };
    gui_m3_search_bar_draw(s, t, &search);

    /* ── Row 1: Buttons, IconButtons, Chips, SegmentedButton ─── */
    int32_t y1 = cy + dp(t, 56);
    int32_t bx = cx;
    const char *btn_labels[4] = { "确认保存", "次要操作", "轮廓按钮", "文本按钮" };
    const gui_m3_btn_variant_t btn_vars[4] = {
        GUI_M3_BTN_FILLED, GUI_M3_BTN_TONAL, GUI_M3_BTN_OUTLINED, GUI_M3_BTN_TEXT
    };
    const gfx_icon_id_t btn_icons[4] = {
        GFX_ICON_EDITOR, GFX_ICON_PACKAGES, GFX_ICON_SEARCH, GFX_ICON_COUNT
    };
    for (int i = 0; i < 4; i++) {
        gui_m3_button_t b = {
            .x = bx, .y = y1, .w = dp(t, 124), .h = dp(t, 40),
            .label = btn_labels[i],
            .icon = btn_icons[i],
            .variant = btn_vars[i],
            .state = (i == 0) ? GUI_M3_STATE_FOCUSED : GUI_M3_STATE_NORMAL,
        };
        gui_m3_button_draw(s, t, &b);
        bx += dp(t, 134);
    }

    /* 4 IconButton variants */
    const gfx_icon_id_t ib_icons[4] = {
        GFX_ICON_SETTINGS, GFX_ICON_WIFI, GFX_ICON_VOLUME, GFX_ICON_POWER
    };
    const gui_m3_icon_btn_variant_t ib_vars[4] = {
        GUI_M3_ICON_BTN_FILLED, GUI_M3_ICON_BTN_TONAL,
        GUI_M3_ICON_BTN_OUTLINED, GUI_M3_ICON_BTN_STANDARD
    };
    for (int i = 0; i < 4; i++) {
        gui_m3_icon_button_t ib = {
            .x = bx, .y = y1, .w = dp(t, 40), .h = dp(t, 40),
            .icon = ib_icons[i],
            .variant = ib_vars[i],
            .state = (i == 1) ? GUI_M3_STATE_HOVERED : GUI_M3_STATE_NORMAL,
        };
        gui_m3_icon_button_draw(s, t, &ib);
        bx += dp(t, 48);
    }

    /* Row 2: Chips + SegmentedButton */
    int32_t y2 = y1 + dp(t, 52);
    gui_m3_chip_t chips[3] = {
        { cx,                y2, dp(t, 108), dp(t, 32), "全部应用", GFX_ICON_APPS,     GUI_M3_CHIP_ASSIST, GUI_M3_STATE_NORMAL },
        { cx + dp(t, 118),   y2, dp(t, 112), dp(t, 32), "已启用",   GFX_ICON_WIFI,     GUI_M3_CHIP_FILTER, GUI_M3_STATE_SELECTED },
        { cx + dp(t, 240),   y2, dp(t, 108), dp(t, 32), "桌面主题", GFX_ICON_SUN,      GUI_M3_CHIP_INPUT,  GUI_M3_STATE_HOVERED },
    };
    for (int i = 0; i < 3; i++) {
        gui_m3_chip_draw(s, t, &chips[i]);
    }

    gui_m3_segmented_button_t seg = {
        .x = cx + dp(t, 368), .y = y2 - dp(t, 4),
        .w = dp(t, 276), .h = dp(t, 40),
        .count = 3, .selected_index = 1,
        .labels = { "100%", "150%", "200%" },
        .state = GUI_M3_STATE_NORMAL,
    };
    gui_m3_segmented_draw(s, t, &seg);

    /* ── Row 3: 3 Card variants (Elevated / Filled / Outlined) ─ */
    int32_t y3 = y2 + dp(t, 48);
    int32_t card_w = (cw - dp(t, 32)) / 3;
    int32_t card_h = dp(t, 108);
    gui_m3_card_t cards[3] = {
        { cx,                      y3, card_w, card_h, GUI_M3_CARD_ELEVATED, "系统概览 Elevated", "内核稳定 · 内存充足", GUI_M3_STATE_NORMAL },
        { cx + card_w + dp(t, 16), y3, card_w, card_h, GUI_M3_CARD_FILLED,   "网络服务 Filled",   "SSH / WiFi 正常",    GUI_M3_STATE_NORMAL },
        { cx + (card_w + dp(t, 16)) * 2, y3, card_w, card_h, GUI_M3_CARD_OUTLINED, "存储设备 Outlined", "ext2 已挂载", GUI_M3_STATE_NORMAL },
    };
    for (int i = 0; i < 3; i++) {
        gui_m3_card_draw(s, t, &cards[i]);
    }

    /* ── Row 4: Controls (Switch, Slider, Progress) + 22 Icons ─ */
    int32_t y4 = y3 + card_h + dp(t, 18);
    gui_m3_switch_t sw_on  = { cx,             y4, 1, GUI_M3_STATE_NORMAL };
    gui_m3_switch_t sw_off = { cx + dp(t, 68), y4, 0, GUI_M3_STATE_NORMAL };
    gui_m3_switch_draw(s, t, &sw_on);
    gui_m3_switch_draw(s, t, &sw_off);

    gui_m3_slider_t slider = {
        .x = cx + dp(t, 140), .y = y4, .w = dp(t, 220), .h = dp(t, 32),
        .min_val = 0, .max_val = 100, .value = 68, .state = GUI_M3_STATE_NORMAL,
    };
    gui_m3_slider_draw(s, t, &slider);

    gui_m3_progress_t prog_lin = {
        .x = cx + dp(t, 380), .y = y4 + dp(t, 12), .w = dp(t, 180), .h = dp(t, 8),
        .style = GUI_M3_PROGRESS_LINEAR, .permille = 650, .indeterminate = 0, .phase_permille = 0,
    };
    gui_m3_progress_draw(s, t, &prog_lin);

    gui_m3_progress_t prog_circ = {
        .x = cx + dp(t, 580), .y = y4 - dp(t, 4), .w = dp(t, 40), .h = dp(t, 40),
        .style = GUI_M3_PROGRESS_CIRCULAR, .permille = 750, .indeterminate = 0, .phase_permille = 0,
    };
    gui_m3_progress_draw(s, t, &prog_circ);

    /* 22-Icon Material Symbols Atlas strip */
    int32_t y5 = y4 + dp(t, 48);
    int32_t icon_sz = dp(t, 24);
    int32_t icon_step = dp(t, 34);
    int32_t ix = cx;
    int32_t iy = y5;
    for (int id = 0; id < GFX_ICON_COUNT; id++) {
        if (ix + icon_sz > cx + cw) {
            ix = cx;
            iy += icon_step;
        }
        gfx_draw_icon(s, (gfx_icon_id_t)id, ix, iy, icon_sz, cs->on_surface_variant);
        ix += icon_step;
    }

    /* ── Row 5: Snackbar + Dialog preview ────────────────────── */
    int32_t y6 = iy + dp(t, 42);
    gui_m3_snackbar_t snack = {
        .x = cx, .y = y6, .w = dp(t, 340), .h = dp(t, 48),
        .message = "已切换 Material 3 调色板",
        .action_label = "撤销",
        .visible = 1,
    };
    gui_m3_snackbar_draw(s, t, &snack);

    gui_m3_dialog_t dlg = {
        .x = cx + dp(t, 370), .y = y6 - dp(t, 12),
        .w = dp(t, 310), .h = dp(t, 152),
        .title = "恢复默认主题",
        .body = "确认将配色与缩放恢复默认？",
        .cancel_label = "取消",
        .confirm_label = "确认",
        .visible = 1,
    };
    gui_m3_dialog_draw(s, t, &dlg);
}

static int write_ppm_file(const char *path, const gfx_surface_t *s)
{
    FILE *fp = fopen(path, "wb");
    if (!fp) {
        fprintf(stderr, "gui_gallery: failed to open '%s' for writing\n", path);
        return -1;
    }
    fprintf(fp, "P6\n%d %d\n255\n", (int)s->width, (int)s->height);
    uint8_t *row = (uint8_t *)malloc((size_t)s->width * 3u);
    if (!row) {
        fclose(fp);
        return -1;
    }
    for (int32_t y = 0; y < s->height; y++) {
        const uint32_t *src = s->pixels + (size_t)y * (size_t)s->stride_px;
        for (int32_t x = 0; x < s->width; x++) {
            uint32_t p = src[x];
            row[x * 3 + 0] = (uint8_t)((p >> 16) & 0xFFu);
            row[x * 3 + 1] = (uint8_t)((p >> 8) & 0xFFu);
            row[x * 3 + 2] = (uint8_t)(p & 0xFFu);
        }
        if (fwrite(row, 1, (size_t)s->width * 3u, fp) != (size_t)s->width * 3u) {
            free(row);
            fclose(fp);
            return -1;
        }
    }
    free(row);
    fclose(fp);
    return 0;
}

static int parse_seed(const char *name, gfx_seed_t *out)
{
    if (strcmp(name, "sage") == 0)   { *out = GFX_SEED_SAGE;   return 0; }
    if (strcmp(name, "slate") == 0)  { *out = GFX_SEED_SLATE;  return 0; }
    if (strcmp(name, "orchid") == 0) { *out = GFX_SEED_ORCHID; return 0; }
    if (strcmp(name, "clay") == 0)   { *out = GFX_SEED_CLAY;   return 0; }
    return -1;
}

static void print_usage(const char *argv0)
{
    fprintf(stderr,
            "Usage: %s [options]\n"
            "  --seed sage|slate|orchid|clay  Material 3 seed color (default: sage)\n"
            "  --light | --dark               Light or Dark theme (default: light)\n"
            "  --scale 100|150|200            HiDPI scale percent (default: 100)\n"
            "  --high-contrast                Enable 2dp focus ring\n"
            "  --width <W> --height <H>       Surface dimensions (default: 1280x800)\n"
            "  --dump-ppm <path>              Render once to binary P6 PPM and exit\n"
            "  --help                         Show this message\n",
            argv0);
}

int main(int argc, char **argv)
{
    gallery_opts_t opts;
    opts.seed = GFX_SEED_SAGE;
    opts.dark_mode = 0;
    opts.scale_pct = 100u;
    opts.high_contrast = 0;
    opts.width = 1280;
    opts.height = 800;
    opts.dump_ppm_path = NULL;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            print_usage(argv[0]);
            return 0;
        } else if (strcmp(argv[i], "--seed") == 0 && i + 1 < argc) {
            if (parse_seed(argv[++i], &opts.seed) != 0) {
                fprintf(stderr, "gui_gallery: unknown seed '%s'\n", argv[i]);
                return 2;
            }
        } else if (strcmp(argv[i], "--dark") == 0) {
            opts.dark_mode = 1;
        } else if (strcmp(argv[i], "--light") == 0) {
            opts.dark_mode = 0;
        } else if (strcmp(argv[i], "--scale") == 0 && i + 1 < argc) {
            opts.scale_pct = (uint32_t)strtoul(argv[++i], NULL, 10);
            if (opts.scale_pct < 100u) opts.scale_pct = 100u;
            if (opts.scale_pct > 300u) opts.scale_pct = 300u;
        } else if (strcmp(argv[i], "--high-contrast") == 0) {
            opts.high_contrast = 1;
        } else if (strcmp(argv[i], "--width") == 0 && i + 1 < argc) {
            opts.width = (int32_t)strtol(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--height") == 0 && i + 1 < argc) {
            opts.height = (int32_t)strtol(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--dump-ppm") == 0 && i + 1 < argc) {
            opts.dump_ppm_path = argv[++i];
        } else {
            fprintf(stderr, "gui_gallery: unknown option '%s'\n", argv[i]);
            print_usage(argv[0]);
            return 2;
        }
    }

    if (opts.width <= 0 || opts.height <= 0 || opts.width > 4096 || opts.height > 4096) {
        fprintf(stderr, "gui_gallery: invalid surface dimensions %dx%d\n",
                (int)opts.width, (int)opts.height);
        return 2;
    }

    size_t pixel_count = (size_t)opts.width * (size_t)opts.height;
    uint32_t *pixels = (uint32_t *)malloc(pixel_count * sizeof(uint32_t));
    if (!pixels) {
        fprintf(stderr, "gui_gallery: out of memory allocating %dx%d surface\n",
                (int)opts.width, (int)opts.height);
        return 1;
    }

    gfx_surface_t surface;
    gfx_surface_init(&surface, pixels, opts.width, opts.height, opts.width);

    gui_m3_theme_t theme;
    gui_m3_theme_init(&theme, opts.seed, opts.dark_mode, opts.scale_pct);
    gui_m3_theme_set_high_contrast(&theme, opts.high_contrast);

    render_gallery(&surface, &theme);

    if (opts.dump_ppm_path) {
        int rc = write_ppm_file(opts.dump_ppm_path, &surface);
        free(pixels);
        return rc == 0 ? 0 : 1;
    }

#ifndef OS01_HOST_GALLERY
    gfx_handle_t *gfx = gfx_open(0, 0, (uint32_t)opts.width, (uint32_t)opts.height);
    if (!gfx) {
        fprintf(stderr, "gui_gallery: /dev/gfx0 unavailable; use --dump-ppm <path> in headless mode\n");
        free(pixels);
        return 1;
    }
    if (gfx_acquire(gfx) != 0) {
        fprintf(stderr, "gui_gallery: gfx_acquire failed (errno=%d)\n", errno);
        gfx_close(gfx);
        free(pixels);
        return 1;
    }
    gfx_sprite_blit(gfx, 0, 0, pixels, (uint32_t)opts.width * 4u,
                    (uint32_t)opts.width, (uint32_t)opts.height, false, 0);
    if (gfx_present(gfx) != 0) {
        fprintf(stderr, "gui_gallery: gfx_present failed (errno=%d)\n", errno);
        gfx_release(gfx);
        gfx_close(gfx);
        free(pixels);
        return 1;
    }

    /* Simple interactive console controls: 1-4 seed, d dark/light, s scale, h focus, q quit */
    int ch;
    while ((ch = getchar()) != EOF && ch != 'q' && ch != 'Q') {
        if (ch == '1') opts.seed = GFX_SEED_SAGE;
        else if (ch == '2') opts.seed = GFX_SEED_SLATE;
        else if (ch == '3') opts.seed = GFX_SEED_ORCHID;
        else if (ch == '4') opts.seed = GFX_SEED_CLAY;
        else if (ch == 'd' || ch == 'D') opts.dark_mode = !opts.dark_mode;
        else if (ch == 'h' || ch == 'H') opts.high_contrast = !opts.high_contrast;
        else if (ch == 's' || ch == 'S') {
            opts.scale_pct = (opts.scale_pct == 100u) ? 150u :
                             (opts.scale_pct == 150u) ? 200u : 100u;
        } else {
            continue;
        }
        gui_m3_theme_init(&theme, opts.seed, opts.dark_mode, opts.scale_pct);
        gui_m3_theme_set_high_contrast(&theme, opts.high_contrast);
        render_gallery(&surface, &theme);
        gfx_sprite_blit(gfx, 0, 0, pixels, (uint32_t)opts.width * 4u,
                        (uint32_t)opts.width, (uint32_t)opts.height, false, 0);
        if (gfx_present(gfx) != 0) {
            fprintf(stderr, "gui_gallery: gfx_present failed (errno=%d)\n", errno);
        }
    }
    gfx_release(gfx);
    gfx_close(gfx);
#endif

    free(pixels);
    return 0;
}
