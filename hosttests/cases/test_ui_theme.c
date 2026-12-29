/* @os01-test
 * id: test_ui_theme
 * layer: host
 * subsystem: gui
 * timing: strict
 * tier: nightly
 * link: ui-theme
 * framework: none
 * scenarios: [gui.gui7a.ui_theme_tokens]
 */
#define HOSTTEST_SUITE_ID ui_theme
#include "test_framework.h"

#include <gfx_tokens.h>
#include <ui/theme.h>

#include <string.h>

static void test_palettes_match_legacy_gfx_tokens(void)
{
    for (int s = 0; s < (int)UI_SEED_COUNT; ++s) {
        for (int dark = 0; dark <= 1; ++dark) {
            const ui_color_scheme_t *u = ui_theme_palette_get((ui_seed_t)s, dark);
            const gfx_color_scheme_t *g = gfx_palette_get((gfx_seed_t)s, dark);
            assert_true(u != NULL);
            assert_true(g != NULL);
            assert_eq(u->primary, g->primary);
            assert_eq(u->on_primary, g->on_primary);
            assert_eq(u->primary_container, g->primary_container);
            assert_eq(u->on_primary_container, g->on_primary_container);
            assert_eq(u->secondary, g->secondary);
            assert_eq(u->on_secondary, g->on_secondary);
            assert_eq(u->secondary_container, g->secondary_container);
            assert_eq(u->on_secondary_container, g->on_secondary_container);
            assert_eq(u->surface, g->surface);
            assert_eq(u->surface_container_low, g->surface_container_low);
            assert_eq(u->surface_container, g->surface_container);
            assert_eq(u->surface_container_high, g->surface_container_high);
            assert_eq(u->surface_container_highest, g->surface_container_highest);
            assert_eq(u->on_surface, g->on_surface);
            assert_eq(u->on_surface_variant, g->on_surface_variant);
            assert_eq(u->outline, g->outline);
            assert_eq(u->outline_variant, g->outline_variant);
            assert_eq(u->error, g->error);
            assert_eq(u->on_error, g->on_error);
        }
    }
}

static void test_out_of_range_seed_fallback(void)
{
    const ui_color_scheme_t *sage_l = ui_theme_palette_get(UI_SEED_SAGE, 0);
    const ui_color_scheme_t *sage_d = ui_theme_palette_get(UI_SEED_SAGE, 1);
    assert_true(ui_theme_palette_get((ui_seed_t)99, 0) == sage_l);
    assert_true(ui_theme_palette_get((ui_seed_t)-1, 1) == sage_d);
    assert_true(strcmp(ui_theme_seed_name((ui_seed_t)99), "sage") == 0);
}

static void test_ssd_style_resolution(void)
{
    ui_ssd_style_t ssd;
    memset(&ssd, 0, sizeof(ssd));

    ui_theme_resolve_ssd_style(UI_SEED_ORCHID, 1, 5u, &ssd);
    const ui_color_scheme_t *sc = ui_theme_palette_get(UI_SEED_ORCHID, 1);
    assert_eq(ssd.bg_surface, sc->surface);
    assert_eq(ssd.frame_bg, sc->surface_container_low);
    assert_eq(ssd.titlebar_active_bg, sc->surface_container_high);
    assert_eq(ssd.titlebar_inactive_bg, sc->surface_container);
    assert_eq(ssd.titlebar_active_fg, sc->on_surface);
    assert_eq(ssd.titlebar_inactive_fg, sc->on_surface_variant);
    assert_eq(ssd.border_color, sc->outline_variant);
    assert_eq(ssd.resize_grip_color, sc->outline);
    assert_eq(ssd.focus_ring_color, sc->primary);
    assert_eq(ssd.btn_bg, sc->surface_container_highest);
    assert_eq(ssd.btn_fg, sc->on_surface_variant);
    assert_eq(ssd.btn_hover_bg, sc->secondary_container);
    assert_eq(ssd.btn_hover_fg, sc->on_secondary_container);
    assert_eq(ssd.btn_active_bg, sc->primary_container);
    assert_eq(ssd.btn_active_fg, sc->on_primary_container);
    assert_eq(ssd.btn_close_hover_bg, sc->error);
    assert_eq(ssd.btn_close_hover_fg, sc->on_error);
    assert_eq(ssd.corner_radius_dp, (uint32_t)UI_RADIUS_WINDOW);
    assert_eq(ssd.titlebar_h_dp, (uint32_t)UI_CHROME_TITLEBAR_H);
    assert_eq(ssd.btn_size_dp, (uint32_t)UI_CHROME_WIN_BTN_SIZE);
    assert_eq(ssd.btn_size_compact_dp, (uint32_t)UI_CHROME_WIN_BTN_COMPACT);
    assert_eq(ssd.focus_ring_dp, UI_FOCUS_RING_DP_MAX);
    assert_eq(ssd.pressed_alpha, UI_STATE_ALPHA_PRESSED);
    assert_eq(ssd.dark_shadow, 1u);

    ui_theme_resolve_ssd_style(UI_SEED_SAGE, 0, 0u, &ssd);
    assert_eq(ssd.focus_ring_dp, 0u);
    assert_eq(ssd.dark_shadow, 0u);

    /* NULL out must not crash */
    ui_theme_resolve_ssd_style(UI_SEED_SAGE, 0, 0u, NULL);
}

static void test_seed_parsing(void)
{
    ui_seed_t seed = UI_SEED_CLAY;
    assert_true(ui_theme_parse_seed("sage", &seed) && seed == UI_SEED_SAGE);
    assert_true(ui_theme_parse_seed("SLATE", &seed) && seed == UI_SEED_SLATE);
    assert_true(ui_theme_parse_seed("Orchid", &seed) && seed == UI_SEED_ORCHID);
    assert_true(ui_theme_parse_seed("cLaY", &seed) && seed == UI_SEED_CLAY);

    seed = UI_SEED_ORCHID;
    assert_true(!ui_theme_parse_seed("unknown", &seed) && seed == UI_SEED_ORCHID);
    assert_true(!ui_theme_parse_seed("", &seed));
    assert_true(!ui_theme_parse_seed(NULL, &seed));
    assert_true(!ui_theme_parse_seed("sage", NULL));

    assert_true(strcmp(ui_theme_seed_name(UI_SEED_SAGE), "sage") == 0);
    assert_true(strcmp(ui_theme_seed_name(UI_SEED_SLATE), "slate") == 0);
    assert_true(strcmp(ui_theme_seed_name(UI_SEED_ORCHID), "orchid") == 0);
    assert_true(strcmp(ui_theme_seed_name(UI_SEED_CLAY), "clay") == 0);
}

static void test_scale_helpers(void)
{
    assert_eq(ui_clamp_scale_pct(0u), 100u);
    assert_eq(ui_clamp_scale_pct(50u), 100u);
    assert_eq(ui_clamp_scale_pct(150u), 150u);
    assert_eq(ui_clamp_scale_pct(400u), 300u);

    assert_eq(ui_dp_to_px(8, 100u), 8);
    assert_eq(ui_dp_to_px(8, 150u), 12);
    assert_eq(ui_dp_to_px(42, 150u), 63);
    assert_eq(ui_dp_to_px(-8, 150u), -12);

    assert_eq(ui_hairline_px(100u), 1);
    assert_eq(ui_hairline_px(150u), 1);
    assert_eq(ui_hairline_px(200u), 2);
}

HOST_CASE(HOSTTEST_SUITE_ID, palettes_match_legacy_gfx_tokens, NULL, test_palettes_match_legacy_gfx_tokens, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, out_of_range_seed_fallback, NULL, test_out_of_range_seed_fallback, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, ssd_style_resolution, NULL, test_ssd_style_resolution, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, seed_parsing, NULL, test_seed_parsing, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, scale_helpers, NULL, test_scale_helpers, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
