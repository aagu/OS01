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
#include "gfx_font.h"
#include "gfx_cjk_font.h"

static void test_icon_atlas_22_icons_and_tinting(void)
{
    assert_eq(26, GFX_ICON_COUNT);
    assert_eq(0u, gfx_icon_atlas_bytes());
    assert_true(gfx_icon_glyph_count() >= 26u);

    int32_t legacy_dim = 99;
    assert_true(gfx_icon_get_mask(GFX_ICON_TERMINAL, 16, &legacy_dim) == NULL);
    assert_eq(0, legacy_dim);
    assert_true(gfx_icon_get_mask(GFX_ICON_COUNT, 16, NULL) == NULL);
    assert_eq(0u, gfx_icon_codepoint(GFX_ICON_COUNT));

    gfx_font_face_t *icon_face = gfx_font_default(GFX_FONT_FAMILY_ICONS);
    assert_true(icon_face != NULL);

    static const uint16_t k_sizes[] = { 14u, 16u, 20u, 24u, 28u, 36u, 48u };
    for (int id = 0; id < GFX_ICON_COUNT; id++) {
        uint32_t cp = gfx_icon_codepoint((gfx_icon_id_t)id);
        assert_true(cp != 0u);
        assert_true(gfx_font_has_codepoint(icon_face, cp));

        for (size_t si = 0; si < sizeof(k_sizes) / sizeof(k_sizes[0]); si++) {
            uint16_t sz = k_sizes[si];
            gfx_glyph_view_t gv;
            assert_true(gfx_font_get_glyph(icon_face, sz, cp, &gv));
            assert_true(!gv.is_tofu);
            assert_true(gv.bitmap != NULL && gv.width > 0u && gv.height > 0u);

            uint8_t peak = 0u;
            size_t n = (size_t)gv.width * (size_t)gv.height;
            for (size_t k = 0; k < n; k++) {
                if (gv.bitmap[k] > peak) peak = gv.bitmap[k];
            }
            assert_true(peak >= 240u);
            if (sz >= 20u || id == GFX_ICON_TERMINAL || id == GFX_ICON_MINIMIZE ||
                id == GFX_ICON_MAXIMIZE || id == GFX_ICON_FILES) {
                assert_eq(255u, (uint32_t)peak);
            }
        }
    }

    enum { W = 48, H = 48 };
    uint32_t buf[W * H];
    gfx_surface_t s;
    gfx_surface_init(&s, buf, W, H, W);

    for (int i = 0; i < W * H; i++) buf[i] = 0xFF000000u;
    gfx_draw_icon(&s, GFX_ICON_SETTINGS, 6, 6, 36, 0xFF386A38u);
    int tinted_pixels = 0;
    for (int i = 0; i < W * H; i++) {
        if (buf[i] != 0xFF000000u) {
            tinted_pixels++;
            uint32_t r = (buf[i] >> 16) & 0xFFu;
            uint32_t g = (buf[i] >> 8) & 0xFFu;
            assert_true(g >= r);
        }
    }
    assert_true(tinted_pixels > 20);
}

static void test_cjk_atlas_budget_lookup_and_tofu(void)
{
    /* FONT-1: zero static embedded CJK atlas bytes; disk cjk.ttf carries >= 500 glyphs. */
    assert_eq(0u, gfx_cjk_atlas_bytes());
    assert_true(gfx_cjk_glyph_count() >= 500u);

    /* UTF-8 decoding for mixed ASCII + CJK ("设置/OS"). */
    const char *text = "\xE8\xAE\xBE\xE7\xBD\xAE/OS"; /* 设置/OS */
    const char *p = text;
    assert_eq(0x8BBEu, gfx_cjk_decode_utf8(&p)); /* 设 */
    assert_eq(0x7F6Eu, gfx_cjk_decode_utf8(&p)); /* 置 */
    assert_eq((uint32_t)'/', gfx_cjk_decode_utf8(&p));
    assert_eq((uint32_t)'O', gfx_cjk_decode_utf8(&p));
    assert_eq((uint32_t)'S', gfx_cjk_decode_utf8(&p));
    assert_eq(0u, gfx_cjk_decode_utf8(&p));

    /* Core OS UI characters must be present in disk cjk.ttf. */
    assert_true(gfx_cjk_lookup(0x8BBEu) >= 0); /* 设 */
    assert_true(gfx_cjk_lookup(0x7F6Eu) >= 0); /* 置 */
    assert_true(gfx_cjk_lookup(0x7EC8u) >= 0); /* 终 */
    assert_true(gfx_cjk_lookup(0x7AEFu) >= 0); /* 端 */
    assert_true(gfx_cjk_lookup(0x6587u) >= 0); /* 文 */
    assert_true(gfx_cjk_lookup(0x4EF6u) >= 0); /* 件 */

    /* Characters used by the gallery and widget labels must not render as Tofu. */
    assert_true(gfx_cjk_lookup(0x9898u) >= 0); /* 题 (主题) */
    assert_true(gfx_cjk_lookup(0x7A33u) >= 0); /* 稳 (稳定) */
    assert_true(gfx_cjk_lookup(0x50A8u) >= 0); /* 储 (存储) */
    assert_true(gfx_cjk_lookup(0x8DB3u) >= 0); /* 足 (充足) */
    assert_true(gfx_cjk_lookup(0x6B21u) >= 0); /* 次 (次要) */
    assert_true(gfx_cjk_lookup(0x64CDu) >= 0); /* 操 (操作) */
    assert_true(gfx_cjk_lookup(0x6216u) >= 0); /* 或 (或设置) */
    assert_true(gfx_cjk_lookup(0x90E8u) >= 0); /* 部 (全部) */

    /* Malformed UTF-8: surrogate halves must be rejected as U+FFFD. */
    const char *surrogate = "\xED\xA0\x80";
    const char *sp = surrogate;
    assert_eq(0xFFFDu, gfx_cjk_decode_utf8(&sp));
    assert_true(sp == surrogate + 1);

    /* Unmapped rare codepoint must miss lookup and render Tofu box. */
    const uint32_t rare_cp = 0x20000u; /* CJK Extension B, absent from subset */
    assert_eq(-1, gfx_cjk_lookup(rare_cp));

    enum { W = 96, H = 48 };
    uint32_t buf[W * H];
    for (int i = 0; i < W * H; i++) buf[i] = 0xFFFFFFFFu;

    gfx_surface_t s;
    gfx_surface_init(&s, buf, W, H, W);

    /* Render mapped glyph at 150% and unmapped Tofu at 200%. */
    int32_t adv1 = gfx_cjk_draw_glyph(&s, 0x8BBEu, 4, 4, 150u, 0xFF1A1C19u);
    assert_true(adv1 >= 14 && adv1 <= 28);

    int32_t adv2 = gfx_cjk_draw_glyph(&s, rare_cp, 32, 4, 200u, 0xFF1A1C19u);
    assert_true(adv2 >= 12 && adv2 <= 32);

    /* Both glyphs must have drawn dark ink onto the white surface. */
    int ink_mapped = 0, ink_tofu = 0;
    for (int y = 4; y < 32; y++) {
        for (int x = 4; x < 30; x++) {
            if (buf[y * W + x] != 0xFFFFFFFFu) ink_mapped++;
        }
    }
    for (int y = 4; y < 36; y++) {
        for (int x = 32; x < 64; x++) {
            if (buf[y * W + x] != 0xFFFFFFFFu) ink_tofu++;
        }
    }
    assert_true(ink_mapped > 20);
    assert_true(ink_tofu > 20);

    /* Measurement scales strictly with scale_pct. */
    int32_t m100 = gfx_cjk_measure_text(text, 100u);
    int32_t m150 = gfx_cjk_measure_text(text, 150u);
    int32_t m200 = gfx_cjk_measure_text(text, 200u);
    assert_true(m100 > 30);
    assert_true(m150 > m100 + 10);
    assert_true(m200 > m150 + 10);

    /* ASCII and fullwidth punctuation render real distinct non-empty glyphs. */
    uint32_t buf_a[32 * 32], buf_o[32 * 32], buf_fw_q[32 * 32];
    for (int i = 0; i < 32 * 32; i++) {
        buf_a[i] = buf_o[i] = buf_fw_q[i] = 0xFFFFFFFFu;
    }
    gfx_surface_t sa, so, sfq;
    gfx_surface_init(&sa, buf_a, 32, 32, 32);
    gfx_surface_init(&so, buf_o, 32, 32, 32);
    gfx_surface_init(&sfq, buf_fw_q, 32, 32, 32);
    gfx_cjk_draw_text(&sa, "A", 4, 4, 100u, 0xFF000000u);
    gfx_cjk_draw_text(&so, "O", 4, 4, 100u, 0xFF000000u);
    assert_true(memcmp(buf_a, buf_o, sizeof(buf_a)) != 0);
    int ink_a = 0, ink_fw_q = 0;
    for (int i = 0; i < 32 * 32; i++) {
        if (buf_a[i] != 0xFFFFFFFFu) ink_a++;
    }
    assert_true(ink_a > 10);

    gfx_cjk_draw_text(&sfq, "\xEF\xBC\x9F", 4, 4, 100u, 0xFF000000u); /* ？ */
    for (int i = 0; i < 32 * 32; i++) {
        if (buf_fw_q[i] != 0xFFFFFFFFu) ink_fw_q++;
    }
    assert_true(ink_fw_q > 10);
}

HOST_CASE(gui_m3_atlas, icon_atlas_22_icons_and_tinting, NULL,
          test_icon_atlas_22_icons_and_tinting, NULL);
HOST_CASE(gui_m3_atlas, cjk_atlas_budget_lookup_and_tofu, NULL,
          test_cjk_atlas_budget_lookup_and_tofu, NULL);

HOST_CASE_MAIN("hosttests")
