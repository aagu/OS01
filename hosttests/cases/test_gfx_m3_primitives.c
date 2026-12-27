/* @os01-test
 * id: test_gfx_m3_primitives
 * layer: host
 * subsystem: gui
 * timing: strict
 * tier: pr
 * scenarios: [gui.m3.primitives]
 */

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "test_framework.h"
#include "gfx_m3.h"

static void test_corner_lut_footprint_and_fallback_parity(void)
{
    /* Spec requirement: LUT total size strictly < 4 KiB (3,192 bytes). */
    size_t lut_bytes = gfx_m3_corner_lut_bytes();
    assert_true(lut_bytes > 0u);
    assert_true(lut_bytes < 4096u);

    static const int32_t lut_radii[] = { 4, 6, 8, 12, 16, 20, 24, 26, 32 };
    for (size_t k = 0; k < sizeof(lut_radii) / sizeof(lut_radii[0]); k++) {
        int32_t r = lut_radii[k];
        for (int32_t dy = 0; dy < r; dy++) {
            for (int32_t dx = 0; dx < r; dx++) {
                uint8_t a_lut = gfx_m3_corner_alpha(r, dx, dy);
                uint8_t a_fb = gfx_m3_corner_alpha_fallback(r, dx, dy);
                int diff = (int)a_lut - (int)a_fb;
                if (diff < 0) diff = -diff;
                assert_true(diff <= 1);
                /* Quarter-circle symmetry: alpha(dx, dy) == alpha(dy, dx). */
                assert_eq(a_lut, gfx_m3_corner_alpha(r, dy, dx));
            }
        }
        /* Outer corner pixel (0,0) must have very low alpha; inner (r-1,r-1) must be opaque. */
        assert_true(gfx_m3_corner_alpha(r, 0, 0) < 64u);
        assert_eq(255u, gfx_m3_corner_alpha(r, r - 1, r - 1));
    }

    /* Odd non-LUT radius fallback (e.g. pill r=13). */
    assert_eq(0u, gfx_m3_corner_alpha(13, 0, 0));
    assert_eq(255u, gfx_m3_corner_alpha(13, 12, 12));
}

static void test_fill_rrect_and_stroke_and_pill(void)
{
    enum { W = 96, H = 64 };
    uint32_t buf[W * H];
    for (int i = 0; i < W * H; i++) {
        buf[i] = 0xFF102030u;
    }

    gfx_surface_t s;
    gfx_surface_init(&s, buf, W, H, W);

    /* Draw a 40x24 pill (radius 9999 clamped to 12) at (10, 10). */
    gfx_m3_fill_rrect(&s, 10, 10, 40, 24, GFX_RADIUS_PILL, 0xFF386A38u);

    /* Outer corner (10, 10) must stay background color (coverage 0). */
    assert_eq(0xFF102030u, buf[10 * W + 10]);
    /* Interior center (30, 22) must be exact solid fill color. */
    assert_eq(0xFF386A38u, buf[22 * W + 30]);
    /* 4-way corner symmetry check. */
    assert_eq(buf[11 * W + 11], buf[11 * W + 48]);
    assert_eq(buf[11 * W + 11], buf[32 * W + 11]);
    assert_eq(buf[11 * W + 11], buf[32 * W + 48]);

    /* Stroke rrect leaves interior untouched. */
    gfx_m3_stroke_rrect(&s, 54, 10, 32, 32, 8, 2, 0xFFFFFFFFu);
    assert_eq(0xFF102030u, buf[26 * W + 70]); /* center untouched */
    assert_eq(0xFFFFFFFFu, buf[10 * W + 70]); /* top border stroke */
    assert_eq(0xFF102030u, buf[10 * W + 54]); /* outer corner untouched */
}

static void test_rounded_clip_zero_scratch_buffer(void)
{
    enum { W = 64, H = 64 };
    uint32_t buf[W * H];
    for (int i = 0; i < W * H; i++) {
        buf[i] = 0xFF000000u;
    }

    gfx_surface_t s;
    gfx_surface_init(&s, buf, W, H, W);

    /* Apply 16px rounded clip over [8, 8, 48, 48] and flood-fill whole surface. */
    gfx_set_rounded_clip(&s, 8, 8, 48, 48, 16);
    gfx_m3_fill_rect(&s, 0, 0, W, H, 0xFFFFFFFFu);

    /* Pixels outside clip box must remain black. */
    assert_eq(0xFF000000u, buf[0]);
    assert_eq(0xFF000000u, buf[7 * W + 32]);
    /* Corner of clip box (8, 8) must remain black (clipped by radius=16). */
    assert_eq(0xFF000000u, buf[8 * W + 8]);
    assert_eq(0xFF000000u, buf[8 * W + 55]);
    assert_eq(0xFF000000u, buf[55 * W + 8]);
    assert_eq(0xFF000000u, buf[55 * W + 55]);
    /* Interior center must be white. */
    assert_eq(0xFFFFFFFFu, buf[32 * W + 32]);

    /* Clear clip restores full surface drawing. */
    gfx_clear_clip(&s);
    gfx_m3_fill_rect(&s, 0, 0, 4, 4, 0xFF123456u);
    assert_eq(0xFF123456u, buf[0]);
}

static void test_shadow_9slice_skips_interior_and_darkens_halo(void)
{
    enum { W = 128, H = 96 };
    uint32_t buf[W * H];
    const uint32_t bg = 0xFFF0F0F0u;
    for (int i = 0; i < W * H; i++) {
        buf[i] = bg;
    }

    gfx_surface_t s;
    gfx_surface_init(&s, buf, W, H, W);

    const int32_t x = 32, y = 24, w = 64, h = 40, r = 12;

    /* Elevation 0 is a no-op. */
    gfx_m3_draw_shadow(&s, x, y, w, h, r, GFX_ELEVATION_0, 0);
    assert_eq(bg, buf[(y + h + 2) * W + (x + w / 2)]);

    /* Elevation 2 (dark_mode=0): interior must be 100% untouched, halo darkened. */
    gfx_m3_draw_shadow(&s, x, y, w, h, r, GFX_ELEVATION_2, 0);

    for (int32_t py = y + r; py < y + h - r; py++) {
        for (int32_t px = x + r; px < x + w - r; px++) {
            assert_eq(bg, buf[py * W + px]);
        }
    }

    /* Bottom halo right below caster must be visibly darkened compared to bg. */
    uint32_t halo_px = buf[(y + h + 2) * W + (x + w / 2)];
    assert_true((halo_px & 0xFFu) < (bg & 0xFFu));

    /* Level-2 blur=14px must darken pixels 12px outside the straight edge. */
    uint32_t halo_left_px = buf[(y + h / 2) * W + (x - 12)];
    assert_true((halo_left_px & 0xFFu) < (bg & 0xFFu));

    /* Level-1 blur=6px must darken pixels 5px outside the straight edge. */
    uint32_t buf_l1[W * H];
    for (int i = 0; i < W * H; i++) buf_l1[i] = bg;
    gfx_surface_t s_l1;
    gfx_surface_init(&s_l1, buf_l1, W, H, W);
    gfx_m3_draw_shadow(&s_l1, x, y, w, h, r, GFX_ELEVATION_1, 0);
    assert_true((buf_l1[(y + h / 2) * W + (x - 5)] & 0xFFu) < (bg & 0xFFu));

    /* Far outside spread must remain untouched. */
    assert_eq(bg, buf[0]);
    assert_eq(bg, buf[(H - 1) * W + (W - 1)]);
}

HOST_CASE(gui_m3_primitives, corner_lut_footprint_and_fallback_parity, NULL,
          test_corner_lut_footprint_and_fallback_parity, NULL);
HOST_CASE(gui_m3_primitives, fill_rrect_and_stroke_and_pill, NULL,
          test_fill_rrect_and_stroke_and_pill, NULL);
HOST_CASE(gui_m3_primitives, rounded_clip_zero_scratch_buffer, NULL,
          test_rounded_clip_zero_scratch_buffer, NULL);
HOST_CASE(gui_m3_primitives, shadow_9slice_skips_interior_and_darkens_halo, NULL,
          test_shadow_9slice_skips_interior_and_darkens_halo, NULL);

HOST_CASE_MAIN("hosttests")
