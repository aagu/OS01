/* @os01-test
 * id: test_gui_theme_tokens
 * layer: host
 * subsystem: gui
 * timing: strict
 * tier: pr
 * scenarios: [gui.m3.theme_tokens]
 */
/*
 * test_gui_theme_tokens.c — GUI-6A Phase 1 host unit tests:
 *   - 8 pre-generated Material Design 3 palettes completeness & exact values
 *   - WCAG 2.1 contrast ratio verification (float isolated to host test)
 *   - Pure-integer HiDPI conversion: gui_clamp_scale_pct, gui_dp_to_px, gui_hairline_px
 *   - Straight-alpha blending precision & boundary cases
 */

#include "test_framework.h"

#include <limits.h>
#include <math.h>
#include <stdint.h>

#include "gfx_tokens.h"

static double srgb_channel_to_linear(uint8_t c)
{
    double v = (double)c / 255.0;
    if (v <= 0.03928) {
        return v / 12.92;
    }
    return pow((v + 0.055) / 1.055, 2.4);
}

static double relative_luminance(uint32_t argb)
{
    uint8_t r = (uint8_t)((argb >> 16) & 0xFFu);
    uint8_t g = (uint8_t)((argb >> 8) & 0xFFu);
    uint8_t b = (uint8_t)(argb & 0xFFu);
    return 0.2126 * srgb_channel_to_linear(r)
         + 0.7152 * srgb_channel_to_linear(g)
         + 0.0722 * srgb_channel_to_linear(b);
}

static double wcag_contrast(uint32_t c1, uint32_t c2)
{
    double l1 = relative_luminance(c1);
    double l2 = relative_luminance(c2);
    if (l1 < l2) {
        double tmp = l1;
        l1 = l2;
        l2 = tmp;
    }
    return (l1 + 0.05) / (l2 + 0.05);
}

static void check_opaque_argb(uint32_t c)
{
    assert_eq(0xFFu, (c >> 24) & 0xFFu);
}

static void test_m3_palettes_complete_and_shell03_exact(void)
{
    for (int seed = 0; seed < GFX_SEED_COUNT; seed++) {
        for (int dark = 0; dark < 2; dark++) {
            const gfx_color_scheme_t *p = gfx_palette_get((gfx_seed_t)seed, dark);
            assert_true(p == &g_m3_palettes[seed][dark]);
            check_opaque_argb(p->primary);
            check_opaque_argb(p->on_primary);
            check_opaque_argb(p->primary_container);
            check_opaque_argb(p->on_primary_container);
            check_opaque_argb(p->secondary);
            check_opaque_argb(p->on_secondary);
            check_opaque_argb(p->secondary_container);
            check_opaque_argb(p->on_secondary_container);
            check_opaque_argb(p->surface);
            check_opaque_argb(p->surface_container_low);
            check_opaque_argb(p->surface_container);
            check_opaque_argb(p->surface_container_high);
            check_opaque_argb(p->surface_container_highest);
            check_opaque_argb(p->on_surface);
            check_opaque_argb(p->on_surface_variant);
            check_opaque_argb(p->outline);
            check_opaque_argb(p->outline_variant);
            check_opaque_argb(p->error);
            check_opaque_argb(p->on_error);
        }
    }

    assert_eq(0xFF386A38u, g_m3_palettes[GFX_SEED_SAGE][0].primary);
    assert_eq(0xFF9AD196u, g_m3_palettes[GFX_SEED_SAGE][1].primary);
    assert_eq(0xFF345EA8u, g_m3_palettes[GFX_SEED_SLATE][0].primary);
    assert_eq(0xFFADC6FFu, g_m3_palettes[GFX_SEED_SLATE][1].primary);
    assert_eq(0xFF744C9Eu, g_m3_palettes[GFX_SEED_ORCHID][0].primary);
    assert_eq(0xFFDAB9FFu, g_m3_palettes[GFX_SEED_ORCHID][1].primary);
    assert_eq(0xFF994624u, g_m3_palettes[GFX_SEED_CLAY][0].primary);
    assert_eq(0xFFFFB59Au, g_m3_palettes[GFX_SEED_CLAY][1].primary);

    assert_true(gfx_palette_get((gfx_seed_t)99, 0) == &g_m3_palettes[GFX_SEED_SAGE][0]);
    assert_true(gfx_palette_get((gfx_seed_t)-1, 1) == &g_m3_palettes[GFX_SEED_SAGE][1]);
}

static void test_m3_palettes_wcag_contrast_thresholds(void)
{
    for (int seed = 0; seed < GFX_SEED_COUNT; seed++) {
        for (int dark = 0; dark < 2; dark++) {
            const gfx_color_scheme_t *p = gfx_palette_get((gfx_seed_t)seed, dark);

            assert_true(wcag_contrast(p->on_primary, p->primary) >= 4.5);
            assert_true(wcag_contrast(p->on_primary_container, p->primary_container) >= 4.5);
            assert_true(wcag_contrast(p->on_secondary, p->secondary) >= 4.5);
            assert_true(wcag_contrast(p->on_secondary_container, p->secondary_container) >= 4.5);
            assert_true(wcag_contrast(p->on_surface, p->surface) >= 4.5);
            assert_true(wcag_contrast(p->on_surface, p->surface_container_highest) >= 4.5);
            assert_true(wcag_contrast(p->on_surface_variant, p->surface) >= 4.5);
            assert_true(wcag_contrast(p->on_error, p->error) >= 4.5);

            assert_true(wcag_contrast(p->primary, p->surface) >= 3.0);
            assert_true(wcag_contrast(p->outline, p->surface) >= 3.0);

            double l0 = relative_luminance(p->surface);
            double l1 = relative_luminance(p->surface_container_low);
            double l2 = relative_luminance(p->surface_container);
            double l3 = relative_luminance(p->surface_container_high);
            double l4 = relative_luminance(p->surface_container_highest);
            if (!dark) {
                assert_true(l0 > l1 && l1 > l2 && l2 > l3 && l3 > l4);
            } else {
                assert_true(l0 < l1 && l1 < l2 && l2 < l3 && l3 < l4);
            }
        }
    }
}

static void test_m3_hidpi_integer_math_and_tokens(void)
{
    assert_eq(100u, gui_clamp_scale_pct(0u));
    assert_eq(100u, gui_clamp_scale_pct(50u));
    assert_eq(100u, gui_clamp_scale_pct(100u));
    assert_eq(150u, gui_clamp_scale_pct(150u));
    assert_eq(300u, gui_clamp_scale_pct(300u));
    assert_eq(300u, gui_clamp_scale_pct(999u));

    assert_eq(0, gui_dp_to_px(0, 150u));
    assert_eq(8, gui_dp_to_px(8, 100u));
    assert_eq(12, gui_dp_to_px(8, 150u));
    assert_eq(2, gui_dp_to_px(1, 150u));
    assert_eq(-2, gui_dp_to_px(-1, 150u));
    assert_eq(102, gui_dp_to_px(68, 150u));
    assert_eq(64, gui_dp_to_px(32, 200u));

    assert_eq(INT32_MAX, gui_dp_to_px(INT32_MAX, 300u));
    assert_eq(INT32_MIN, gui_dp_to_px(INT32_MIN, 300u));

    assert_eq(1, gui_hairline_px(100u));
    assert_eq(1, gui_hairline_px(150u));
    assert_eq(1, gui_hairline_px(199u));
    assert_eq(2, gui_hairline_px(200u));
    assert_eq(2, gui_hairline_px(300u));

    assert_eq(8, GFX_RADIUS_WINDOW);
    assert_eq(16, GFX_RADIUS_CARD);
    assert_eq(26, GFX_RADIUS_SHEET);
    assert_eq(16, GFX_RADIUS_MOBILE_ICON);
    assert_eq(9999, GFX_RADIUS_PILL);
    assert_eq(0, GFX_FOCUS_RING_DP_DEFAULT);
    assert_eq(42, GFX_TEXT_DISPLAY);
    assert_eq(20, GFX_TEXT_HEADLINE);
    assert_eq(15, GFX_TEXT_TITLE);
    assert_eq(13, GFX_TEXT_BODY);
    assert_eq(11, GFX_TEXT_LABEL);

    assert_eq(0xFF102030u, gfx_blend_straight_alpha(0xFF102030u, 0x00FFFFFFu, 0u));
    assert_eq(0xFFAABBCCu, gfx_blend_straight_alpha(0xFF102030u, 0x00AABBCCu, 255u));
    assert_eq(0xFF808080u, gfx_blend_straight_alpha(0xFF000000u, 0x00FFFFFFu, 128u));
}

HOST_CASE(gui_m3_tokens, palettes_complete_and_shell03_exact, NULL,
          test_m3_palettes_complete_and_shell03_exact, NULL);
HOST_CASE(gui_m3_tokens, palettes_wcag_contrast_thresholds, NULL,
          test_m3_palettes_wcag_contrast_thresholds, NULL);
HOST_CASE(gui_m3_tokens, hidpi_integer_math_and_tokens, NULL,
          test_m3_hidpi_integer_math_and_tokens, NULL);

HOST_CASE_MAIN("hosttests")
