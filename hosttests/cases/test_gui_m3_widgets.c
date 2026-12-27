/* @os01-test
 * id: test_gui_m3_widgets
 * layer: host
 * subsystem: gui
 * timing: strict
 * tier: pr
 * scenarios: [gui.m3.widgets]
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "test_framework.h"
#include <gui/gui_m3_widgets.h>

static int count_changed_pixels(const uint32_t *buf, size_t n, uint32_t bg)
{
    int changed = 0;
    for (size_t i = 0; i < n; i++) {
        if (buf[i] != bg) {
            changed++;
        }
    }
    return changed;
}

static void fill_surface(gfx_surface_t *s, uint32_t argb)
{
    size_t n = (size_t)s->width * (size_t)s->height;
    for (size_t i = 0; i < n; i++) {
        s->pixels[i] = argb;
    }
}

static void test_theme_context_and_focus_ring(void)
{
    gui_m3_theme_t t;
    gui_m3_theme_init(&t, GFX_SEED_SAGE, 0, 100);
    assert_eq((int)GFX_SEED_SAGE, (int)t.seed);
    assert_eq(0, t.dark_mode);
    assert_eq(100, (int)t.scale_pct);
    assert_eq(0, t.focus_ring_dp);

    gui_m3_theme_set_palette(&t, GFX_SEED_ORCHID, 1);
    assert_eq((int)GFX_SEED_ORCHID, (int)t.seed);
    assert_eq(1, t.dark_mode);
    assert_eq(gfx_palette_get(GFX_SEED_ORCHID, 1)->primary, t.scheme.primary);

    gui_m3_theme_set_scale(&t, 150);
    assert_eq(150, (int)t.scale_pct);

    /* Compare focused button pixels with focus_ring_dp=0 vs high-contrast=1 */
    const int32_t W = 180, H = 80;
    uint32_t *buf_default = (uint32_t *)malloc((size_t)(W * H) * sizeof(uint32_t));
    uint32_t *buf_hc = (uint32_t *)malloc((size_t)(W * H) * sizeof(uint32_t));
    assert_true(buf_default != NULL && buf_hc != NULL);

    gfx_surface_t s_def, s_hc;
    gfx_surface_init(&s_def, buf_default, W, H, W);
    gfx_surface_init(&s_hc, buf_hc, W, H, W);
    fill_surface(&s_def, t.scheme.surface);
    fill_surface(&s_hc, t.scheme.surface);

    gui_m3_button_t btn = {
        .x = 20, .y = 16, .w = 140, .h = 44,
        .label = "Confirm",
        .icon = GFX_ICON_SETTINGS,
        .variant = GUI_M3_BTN_FILLED,
        .state = GUI_M3_STATE_FOCUSED,
    };

    gui_m3_theme_set_high_contrast(&t, 0);
    assert_eq(0, t.focus_ring_dp);
    gui_m3_button_draw(&s_def, &t, &btn);

    gui_m3_theme_set_high_contrast(&t, 1);
    assert_eq(2, t.focus_ring_dp);
    gui_m3_button_draw(&s_hc, &t, &btn);

    int diff = 0;
    for (int32_t i = 0; i < W * H; i++) {
        if (buf_default[i] != buf_hc[i]) {
            diff++;
        }
    }
    assert_true(diff > 20);

    free(buf_default);
    free(buf_hc);
}

static void test_all_13_widgets_render_light_dark_and_hidpi(void)
{
    const int32_t W = 640, H = 480;
    uint32_t *pixels = (uint32_t *)malloc((size_t)(W * H) * sizeof(uint32_t));
    assert_true(pixels != NULL);
    gfx_surface_t s;
    gfx_surface_init(&s, pixels, W, H, W);

    const uint32_t scales[2] = { 100, 150 };
    for (int dark = 0; dark <= 1; dark++) {
        for (int si = 0; si < 2; si++) {
            gui_m3_theme_t t;
            gui_m3_theme_init(&t, dark ? GFX_SEED_SLATE : GFX_SEED_SAGE, dark, scales[si]);
            uint32_t bg = t.scheme.surface;
            fill_surface(&s, bg);

            /* 1. IconButton */
            gui_m3_icon_button_t ib = { 16, 16, 40, 40, GFX_ICON_SETTINGS, GUI_M3_ICON_BTN_FILLED, GUI_M3_STATE_HOVERED };
            gui_m3_icon_button_draw(&s, &t, &ib);

            /* 2. Button */
            gui_m3_button_t btn = { 72, 16, 128, 40, "保存 Save", GFX_ICON_EDITOR, GUI_M3_BTN_TONAL, GUI_M3_STATE_NORMAL };
            gui_m3_button_draw(&s, &t, &btn);

            /* 3. Chip */
            gui_m3_chip_t chip = { 216, 20, 108, 32, "搜索", GFX_ICON_SEARCH, GUI_M3_CHIP_FILTER, GUI_M3_STATE_SELECTED };
            gui_m3_chip_draw(&s, &t, &chip);

            /* 4. SegmentedButton */
            gui_m3_segmented_button_t seg = {
                .x = 340, .y = 16, .w = 240, .h = 40,
                .count = 3, .selected_index = 1,
                .labels = { "Day", "Week", "Month" },
                .state = GUI_M3_STATE_NORMAL,
            };
            gui_m3_segmented_draw(&s, &t, &seg);

            /* 5. NavigationRail */
            gui_m3_nav_rail_t rail = {
                .x = 0, .y = 72, .w = 80, .h = 320,
                .count = 3, .selected_index = 0, .hovered_index = 1,
                .items = {
                    { GFX_ICON_APPS, "应用" },
                    { GFX_ICON_FILES, "文件" },
                    { GFX_ICON_SETTINGS, "设置" },
                },
            };
            gui_m3_nav_rail_draw(&s, &t, &rail);

            /* 6. NavigationBar */
            gui_m3_nav_bar_t bar = {
                .x = 96, .y = 400, .w = 520, .h = 72,
                .count = 3, .selected_index = 2, .hovered_index = -1,
                .items = {
                    { GFX_ICON_OVERVIEW, "Home" },
                    { GFX_ICON_TERMINAL, "Term" },
                    { GFX_ICON_MONITOR, "Sys" },
                },
            };
            gui_m3_nav_bar_draw(&s, &t, &bar);

            /* 7. SearchBar */
            gui_m3_search_bar_t sb = { 96, 76, 300, 48, "搜索应用...", "系统", GUI_M3_STATE_FOCUSED };
            gui_m3_search_bar_draw(&s, &t, &sb);

            /* 8. Card */
            gui_m3_card_t card = { 96, 136, 240, 96, GUI_M3_CARD_ELEVATED, "系统状态", "CPU 12% · 正常", GUI_M3_STATE_NORMAL };
            gui_m3_card_draw(&s, &t, &card);

            /* 9. Switch */
            gui_m3_switch_t sw = { 360, 144, 1, GUI_M3_STATE_NORMAL };
            gui_m3_switch_draw(&s, &t, &sw);

            /* 10. Slider */
            gui_m3_slider_t sl = { 360, 192, 220, 36, 0, 100, 65, GUI_M3_STATE_NORMAL };
            gui_m3_slider_draw(&s, &t, &sl);

            /* 11. ProgressIndicator (linear + circular) */
            gui_m3_progress_t plin = { 96, 248, 220, 8, GUI_M3_PROGRESS_LINEAR, 600, 0, 0 };
            gui_m3_progress_draw(&s, &t, &plin);
            gui_m3_progress_t pcirc = { 336, 236, 40, 40, GUI_M3_PROGRESS_CIRCULAR, 750, 0, 0 };
            gui_m3_progress_draw(&s, &t, &pcirc);

            /* 12. Snackbar */
            gui_m3_snackbar_t snack = { 96, 296, 320, 44, "已应用主题", "撤销", 1 };
            gui_m3_snackbar_draw(&s, &t, &snack);

            /* 13. Dialog */
            gui_m3_dialog_t dlg = { 380, 240, 240, 148, "重置设置", "确认恢复默认配置？", "取消", "确认", 1 };
            gui_m3_dialog_draw(&s, &t, &dlg);

            int changed = count_changed_pixels(pixels, (size_t)(W * H), bg);
            assert_true(changed > 15000);
        }
    }

    free(pixels);
}

static void test_widget_hit_tests_and_keyboard_transitions(void)
{
    gui_m3_theme_t t;
    gui_m3_theme_init(&t, GFX_SEED_CLAY, 0, 100);

    /* IconButton & Button hit tests + disabled state */
    gui_m3_icon_button_t ib = { 10, 20, 40, 40, GFX_ICON_CLOSE, GUI_M3_ICON_BTN_STANDARD, GUI_M3_STATE_NORMAL };
    assert_eq(1, gui_m3_icon_button_hit(&ib, 25, 35));
    assert_eq(0, gui_m3_icon_button_hit(&ib, 5, 35));
    ib.state = GUI_M3_STATE_DISABLED;
    assert_eq(0, gui_m3_icon_button_hit(&ib, 25, 35));

    gui_m3_button_t btn = { 100, 20, 120, 40, "OK", GFX_ICON_COUNT, GUI_M3_BTN_FILLED, GUI_M3_STATE_NORMAL };
    assert_eq(1, gui_m3_button_hit(&btn, 150, 40));
    assert_eq(0, gui_m3_button_hit(&btn, 225, 40));

    /* Chip toggle */
    gui_m3_chip_t chip = { 0, 0, 96, 32, "Tag", GFX_ICON_COUNT, GUI_M3_CHIP_FILTER, GUI_M3_STATE_NORMAL };
    assert_eq(1, gui_m3_chip_toggle(&chip));
    assert_true((chip.state & GUI_M3_STATE_SELECTED) != 0);
    assert_eq(0, gui_m3_chip_toggle(&chip));
    assert_true((chip.state & GUI_M3_STATE_SELECTED) == 0);

    /* SegmentedButton hit & step */
    gui_m3_segmented_button_t seg = {
        .x = 0, .y = 0, .w = 300, .h = 40,
        .count = 3, .selected_index = 0,
        .labels = { "A", "B", "C" },
        .state = GUI_M3_STATE_NORMAL,
    };
    assert_eq(1, gui_m3_segmented_hit(&seg, 150, 20));
    assert_eq(2, gui_m3_segmented_hit(&seg, 250, 20));
    assert_eq(-1, gui_m3_segmented_hit(&seg, 310, 20));
    assert_eq(1, gui_m3_segmented_step(&seg, 1));
    assert_eq(2, gui_m3_segmented_step(&seg, -2)); /* wrap around */

    /* NavigationRail & NavigationBar hit & step */
    gui_m3_nav_rail_t rail = {
        .x = 0, .y = 0, .w = 80, .h = 300,
        .count = 3, .selected_index = 0, .hovered_index = -1,
        .items = { { GFX_ICON_APPS, "A" }, { GFX_ICON_FILES, "B" }, { GFX_ICON_SETTINGS, "C" } },
    };
    assert_eq(0, gui_m3_nav_rail_hit(&rail, &t, 40, 20));
    assert_eq(1, gui_m3_nav_rail_hit(&rail, &t, 40, 80));
    assert_eq(1, gui_m3_nav_rail_step(&rail, 1));
    assert_eq(2, gui_m3_nav_rail_step(&rail, -2));

    gui_m3_nav_bar_t bar = {
        .x = 0, .y = 0, .w = 300, .h = 72,
        .count = 3, .selected_index = 1, .hovered_index = -1,
        .items = { { GFX_ICON_APPS, "A" }, { GFX_ICON_FILES, "B" }, { GFX_ICON_SETTINGS, "C" } },
    };
    assert_eq(0, gui_m3_nav_bar_hit(&bar, 50, 36));
    assert_eq(2, gui_m3_nav_bar_hit(&bar, 250, 36));
    assert_eq(2, gui_m3_nav_bar_step(&bar, 1));

    /* Switch hit & toggle */
    gui_m3_switch_t sw = { 40, 40, 0, GUI_M3_STATE_NORMAL };
    assert_eq(1, gui_m3_switch_hit(&sw, &t, 60, 56));
    assert_eq(0, gui_m3_switch_hit(&sw, &t, 10, 10));
    assert_eq(1, gui_m3_switch_toggle(&sw));
    assert_eq(1, sw.checked);

    /* Slider pointer drag & keyboard step clamping */
    gui_m3_slider_t sl = { 100, 10, 200, 32, 0, 100, 50, GUI_M3_STATE_NORMAL };
    assert_eq(50, gui_m3_slider_set_from_x(&sl, &t, 200));
    assert_eq(0, gui_m3_slider_set_from_x(&sl, &t, 50));
    assert_eq(100, gui_m3_slider_set_from_x(&sl, &t, 400));
    assert_eq(100, gui_m3_slider_step(&sl, 10));
    assert_eq(75, gui_m3_slider_step(&sl, -25));
    assert_eq(0, gui_m3_slider_step(&sl, -100));

    /* At 150% the hit mapping must match the drawn thumb inset (15px). */
    gui_m3_theme_t t150;
    gui_m3_theme_init(&t150, GFX_SEED_CLAY, 0, 150);
    gui_m3_slider_t sl150 = { 100, 10, 200, 40, 0, 100, 50, GUI_M3_STATE_NORMAL };
    int32_t thumb_r = gui_dp_to_px(10, 150);
    assert_eq(15, thumb_r);
    assert_eq(0, gui_m3_slider_set_from_x(&sl150, &t150, 100 + thumb_r));
    assert_eq(100, gui_m3_slider_set_from_x(&sl150, &t150, 300 - thumb_r));
    assert_eq(25, gui_m3_slider_set_from_x(&sl150, &t150, 100 + thumb_r + 42));

    /* Indeterminate linear progress must not paint outside its own track. */
    enum { PW = 32, PH = 32 };
    uint32_t pbuf[PW * PH];
    for (int i = 0; i < PW * PH; i++) pbuf[i] = 0xFFFFFFFFu;
    gfx_surface_t ps;
    gfx_surface_init(&ps, pbuf, PW, PH, PW);
    gui_m3_progress_t pind = {
        .x = 8, .y = 8, .w = 5, .h = 8,
        .style = GUI_M3_PROGRESS_LINEAR,
        .permille = 0, .indeterminate = 1, .phase_permille = 999,
    };
    gui_m3_progress_draw(&ps, &t, &pind);
    assert_eq(0xFFFFFFFFu, pbuf[12 * PW + 6]);
    assert_eq(0xFFFFFFFFu, pbuf[12 * PW + 13]);
}

static void test_overlay_pool_16mib_budget_and_oom_degradation(void)
{
    gui_m3_overlay_pool_t pool;
    gui_m3_overlay_pool_init(&pool, 0); /* defaults to 16 MiB */
    assert_eq((size_t)GUI_M3_OVERLAY_BUDGET_BYTES, pool.budget_bytes);
    assert_eq((size_t)0, pool.used_bytes);
    assert_eq((size_t)0, pool.live_count);

    /* 1024 x 1024 x 4 = 4 MiB */
    gui_m3_overlay_surface_t *a = gui_m3_overlay_acquire(&pool, 1024, 1024);
    assert_true(a != NULL);
    assert_eq((size_t)(4u * 1024u * 1024u), pool.used_bytes);
    assert_eq((size_t)1, pool.live_count);

    /* Another 8 MiB (2048 x 1024 x 4) -> 12 MiB total */
    gui_m3_overlay_surface_t *b = gui_m3_overlay_acquire(&pool, 2048, 1024);
    assert_true(b != NULL);
    assert_eq((size_t)(12u * 1024u * 1024u), pool.used_bytes);
    assert_eq((size_t)2, pool.live_count);

    /* Another 8 MiB would exceed 16 MiB -> must return NULL gracefully */
    gui_m3_overlay_surface_t *oom = gui_m3_overlay_acquire(&pool, 2048, 1024);
    assert_true(oom == NULL);
    assert_eq((size_t)(12u * 1024u * 1024u), pool.used_bytes);
    assert_eq((size_t)2, pool.live_count);

    /* Invalid dimensions return NULL gracefully */
    assert_true(gui_m3_overlay_acquire(&pool, 0, 100) == NULL);
    assert_true(gui_m3_overlay_acquire(&pool, -10, 100) == NULL);

    /* Release both -> pool returns to 0 bytes, 0 live */
    gui_m3_overlay_release(&pool, a);
    gui_m3_overlay_release(&pool, b);
    gui_m3_overlay_release(&pool, NULL); /* safe no-op */
    assert_eq((size_t)0, pool.used_bytes);
    assert_eq((size_t)0, pool.live_count);

    /* Can re-acquire after release */
    gui_m3_overlay_surface_t *c = gui_m3_overlay_acquire(&pool, 512, 512);
    assert_true(c != NULL);
    gui_m3_overlay_release(&pool, c);
    assert_eq((size_t)0, pool.used_bytes);
}

HOST_CASE(gui_m3_widgets, theme_context_and_focus_ring, NULL, test_theme_context_and_focus_ring, NULL);
HOST_CASE(gui_m3_widgets, all_13_widgets_render_light_dark_and_hidpi, NULL, test_all_13_widgets_render_light_dark_and_hidpi, NULL);
HOST_CASE(gui_m3_widgets, widget_hit_tests_and_keyboard_transitions, NULL, test_widget_hit_tests_and_keyboard_transitions, NULL);
HOST_CASE(gui_m3_widgets, overlay_pool_16mib_budget_and_oom_degradation, NULL, test_overlay_pool_16mib_budget_and_oom_degradation, NULL);

HOST_CASE_MAIN("hosttests")
