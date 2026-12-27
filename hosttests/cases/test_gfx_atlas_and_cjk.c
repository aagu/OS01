/* @os01-test
 * id: test_gfx_atlas_and_cjk
 * layer: host
 * subsystem: gui
 * timing: strict
 * tier: pr
 * scenarios: [gui.m3.atlas_and_cjk]
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "test_framework.h"
#include "gfx_icon.h"
#include "gfx_cjk_font.h"

static void test_icon_atlas_22_icons_and_tinting(void)
{
    assert_eq(22, GFX_ICON_COUNT);
    assert_eq(18304u, gfx_icon_atlas_bytes());

    enum { W = 48, H = 48 };
    uint32_t buf[W * H];
    gfx_surface_t s;
    gfx_surface_init(&s, buf, W, H, W);

    for (int id = 0; id < GFX_ICON_COUNT; id++) {
        int32_t dim16 = 0, dim24 = 0;
        const uint8_t *m16 = gfx_icon_get_mask((gfx_icon_id_t)id, 16, &dim16);
        const uint8_t *m24 = gfx_icon_get_mask((gfx_icon_id_t)id, 24, &dim24);
        assert_true(m16 != NULL && dim16 == 16);
        assert_true(m24 != NULL && dim24 == 24);

        /* Every icon must have non-zero alpha pixels in both 16x16 and 24x24 masks. */
        uint32_t sum16 = 0, sum24 = 0;
        for (int i = 0; i < 256; i++) sum16 += m16[i];
        for (int i = 0; i < 576; i++) sum24 += m24[i];
        assert_true(sum16 > 0u);
        assert_true(sum24 > 0u);
    }

    /* Invalid icon id returns NULL safely. */
    assert_true(gfx_icon_get_mask(GFX_ICON_COUNT, 16, NULL) == NULL);

    /* Tinted draw at 150% HiDPI (36x36) modifies buffer toward tint color. */
    for (int i = 0; i < W * H; i++) buf[i] = 0xFF000000u;
    gfx_draw_icon(&s, GFX_ICON_SETTINGS, 6, 6, 36, 0xFF386A38u);
    int tinted_pixels = 0;
    for (int i = 0; i < W * H; i++) {
        if (buf[i] != 0xFF000000u) {
            tinted_pixels++;
            /* Green channel must be >= red/blue for Sage green tint 0x386A38. */
            uint32_t r = (buf[i] >> 16) & 0xFFu;
            uint32_t g = (buf[i] >> 8) & 0xFFu;
            assert_true(g >= r);
        }
    }
    assert_true(tinted_pixels > 20);
}

static void test_cjk_atlas_budget_lookup_and_tofu(void)
{
    assert_eq(500u, gfx_cjk_glyph_count());
    assert_eq(67000u, gfx_cjk_atlas_bytes());
    assert_true(gfx_cjk_atlas_bytes() < 128u * 1024u);

    /* UTF-8 decoding for mixed ASCII + CJK ("设置/OS"). */
    const char *text = "\xE8\xAE\xBE\xE7\xBD\xAE/OS"; /* 设置/OS */
    const char *p = text;
    assert_eq(0x8BBEu, gfx_cjk_decode_utf8(&p)); /* 设 */
    assert_eq(0x7F6Eu, gfx_cjk_decode_utf8(&p)); /* 置 */
    assert_eq((uint32_t)'/', gfx_cjk_decode_utf8(&p));
    assert_eq((uint32_t)'O', gfx_cjk_decode_utf8(&p));
    assert_eq((uint32_t)'S', gfx_cjk_decode_utf8(&p));
    assert_eq(0u, gfx_cjk_decode_utf8(&p));

    /* Core OS UI characters must be present in the 500-char subset. */
    assert_true(gfx_cjk_lookup(0x8BBEu) >= 0); /* 设 */
    assert_true(gfx_cjk_lookup(0x7F6Eu) >= 0); /* 置 */
    assert_true(gfx_cjk_lookup(0x7EC8u) >= 0); /* 终 */
    assert_true(gfx_cjk_lookup(0x7AEFu) >= 0); /* 端 */
    assert_true(gfx_cjk_lookup(0x6587u) >= 0); /* 文 */
    assert_true(gfx_cjk_lookup(0x4EF6u) >= 0); /* 件 */

    /* Rare unmapped CJK character must miss lookup and render Tofu box. */
    const uint32_t rare_cp = 0x9F9Fu; /* 龜 */
    assert_eq(-1, gfx_cjk_lookup(rare_cp));

    enum { W = 96, H = 48 };
    uint32_t buf[W * H];
    for (int i = 0; i < W * H; i++) buf[i] = 0xFFFFFFFFu;

    gfx_surface_t s;
    gfx_surface_init(&s, buf, W, H, W);

    /* Render mapped glyph at 150% (24px) and unmapped Tofu at 200% (32px). */
    int32_t adv1 = gfx_cjk_draw_glyph(&s, 0x8BBEu, 4, 4, 150u, 0xFF1A1C19u);
    assert_eq(24, adv1);

    int32_t adv2 = gfx_cjk_draw_glyph(&s, rare_cp, 32, 4, 200u, 0xFF1A1C19u);
    assert_eq(32, adv2);

    /* Both glyphs must have drawn dark ink onto the white surface. */
    int ink_mapped = 0, ink_tofu = 0;
    for (int y = 4; y < 28; y++) {
        for (int x = 4; x < 28; x++) {
            if (buf[y * W + x] != 0xFFFFFFFFu) ink_mapped++;
        }
    }
    for (int y = 4; y < 36; y++) {
        for (int x = 32; x < 64; x++) {
            if (buf[y * W + x] != 0xFFFFFFFFu) ink_tofu++;
        }
    }
    assert_true(ink_mapped > 30);
    assert_true(ink_tofu > 30);

    /* Measurement matches integer scaling. */
    assert_eq(56, gfx_cjk_measure_text(text, 100u)); /* 16+16+8+8+8 */
    assert_eq(84, gfx_cjk_measure_text(text, 150u)); /* 24+24+12+12+12 */
}

HOST_CASE(gui_m3_atlas, icon_atlas_22_icons_and_tinting, NULL,
          test_icon_atlas_22_icons_and_tinting, NULL);
HOST_CASE(gui_m3_atlas, cjk_atlas_budget_lookup_and_tofu, NULL,
          test_cjk_atlas_budget_lookup_and_tofu, NULL);

HOST_CASE_MAIN("hosttests")
