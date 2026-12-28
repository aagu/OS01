/* @os01-test
 * id: test_gfx_font_ttf
 * layer: host
 * subsystem: gui
 * timing: strict
 * tier: pr
 * link: gfx-font-ttf
 * scenarios: [gui.font.ttf]
 */

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "test_framework.h"
#include "gfx_font.h"

static void test_ttf_open_metrics_and_refcount(void)
{
    gfx_font_default_reset_for_test();
    gfx_font_set_search_dir(NULL);

    gfx_font_face_t *sans = gfx_font_face_open("sans.ttf", 0u, 0u);
    assert_true(sans != NULL);
    assert_eq(1u, gfx_font_face_refcount(sans));
    assert_true(gfx_font_face_glyph_count(sans) >= 95u);

    gfx_font_face_ref(sans);
    assert_eq(2u, gfx_font_face_refcount(sans));
    assert_eq(0, gfx_font_face_unref(sans));
    assert_eq(1u, gfx_font_face_refcount(sans));

    /* Metrics scale monotonically with pixel_height. */
    gfx_font_metrics_t m12, m24, m48;
    assert_true(gfx_font_get_metrics(sans, 12u, &m12));
    assert_true(gfx_font_get_metrics(sans, 24u, &m24));
    assert_true(gfx_font_get_metrics(sans, 48u, &m48));
    assert_true(m12.line_height >= 10u);
    assert_true(m24.line_height > m12.line_height);
    assert_true(m48.line_height > m24.line_height);
    assert_true(m24.ascender > m12.ascender);
    assert_eq(0u, m24.advance_mono); /* proportional sans */

    /* Monospace font reports non-zero advance_mono. */
    gfx_font_face_t *mono = gfx_font_face_open("mono.ttf", 0u, 0u);
    assert_true(mono != NULL);
    gfx_font_metrics_t mm16, mm32;
    assert_true(gfx_font_get_metrics(mono, 16u, &mm16));
    assert_true(gfx_font_get_metrics(mono, 32u, &mm32));
    assert_true(mm16.advance_mono >= 6u);
    assert_true(mm32.advance_mono > mm16.advance_mono);

    assert_eq(0, gfx_font_face_unref(mono));
    assert_eq(0, gfx_font_face_unref(sans));
}

static void test_ttf_lru_eviction_and_rendering(void)
{
    /* Force tiny 4 KiB LRU cache and render 95 ASCII glyphs at 32px to exercise eviction. */
    gfx_font_face_t *sans = gfx_font_face_open("sans.ttf", 0u, GFX_FONT_MIN_CACHE_BYTES);
    assert_true(sans != NULL);

    for (uint32_t cp = 0x21u; cp <= 0x7Eu; cp++) {
        gfx_glyph_view_t gv;
        assert_true(gfx_font_get_glyph(sans, 32u, cp, &gv));
        assert_true(!gv.is_tofu);
        assert_true(gv.advance > 0u);
        assert_true(gv.bitmap != NULL);
    }

    /* Mixed ASCII + CJK text measurement scales strictly across sizes. */
    gfx_font_face_t *cjk = gfx_font_face_open("cjk.ttf", 0u, 0u);
    assert_true(cjk != NULL);
    assert_true(gfx_font_face_glyph_count(cjk) >= 3500u);

    const char *sample = "OS01 \xE7\xB3\xBB\xE7\xBB\x9F\xE8\xAE\xBE\xE7\xBD\xAE"; /* OS01 系统设置 */
    int32_t w14 = gfx_font_measure_text(sans, cjk, 14u, sample);
    int32_t w28 = gfx_font_measure_text(sans, cjk, 28u, sample);
    assert_true(w14 > 40);
    assert_true(w28 > w14 + 30);

    enum { W = 320, H = 64 };
    uint32_t buf[W * H];
    for (int i = 0; i < W * H; i++) buf[i] = 0xFFFFFFFFu;
    gfx_surface_t s;
    gfx_surface_init(&s, buf, W, H, W);
    int32_t drawn = gfx_font_draw_text(&s, sans, cjk, 24u, sample, 8, 8, 0xFF1A1C19u);
    assert_true(drawn > 60);

    int ink = 0;
    for (int i = 0; i < W * H; i++) {
        if (buf[i] != 0xFFFFFFFFu) ink++;
    }
    assert_true(ink > 150);

    assert_eq(0, gfx_font_face_unref(cjk));
    assert_eq(0, gfx_font_face_unref(sans));
}

static void test_ttf_corrupt_and_missing_fallback(void)
{
    /* Missing file returns NULL with ENOENT. */
    assert_true(gfx_font_face_open("/nonexistent/os01_font_12345.ttf", 0u, 0u) == NULL);

    /* Truncated / corrupt file must be rejected cleanly with NULL. */
    char tmpl[] = "/tmp/os01_corrupt_font_XXXXXX";
    int fd = mkstemp(tmpl);
    assert_true(fd >= 0);
    const uint8_t garbage[32] = { 0x00, 0x01, 0x00, 0x00, 0xFF, 0xFF, 0x00, 0x00 };
    assert_eq((ssize_t)sizeof(garbage), write(fd, garbage, sizeof(garbage)));
    close(fd);

    assert_true(gfx_font_face_open(tmpl, 0u, 0u) == NULL);
    unlink(tmpl);

    /* NULL primary & fallback degrade safely to deterministic Tofu without crashing. */
    enum { W = 64, H = 32 };
    uint32_t buf[W * H];
    for (int i = 0; i < W * H; i++) buf[i] = 0xFFFFFFFFu;
    gfx_surface_t s;
    gfx_surface_init(&s, buf, W, H, W);

    int32_t adv = gfx_font_draw_text(&s, NULL, NULL, 16u, "AB", 4, 4, 0xFF000000u);
    assert_true(adv >= 12);
    int ink = 0;
    for (int i = 0; i < W * H; i++) {
        if (buf[i] != 0xFFFFFFFFu) ink++;
    }
    assert_true(ink > 20);
}

static uint8_t top_row_max(const gfx_glyph_view_t *gv)
{
    uint8_t mx = 0u;
    if (!gv || !gv->bitmap || gv->width == 0u || gv->height == 0u) {
        return 0u;
    }
    for (uint32_t x = 0u; x < gv->width; x++) {
        if (gv->bitmap[x] > mx) {
            mx = gv->bitmap[x];
        }
    }
    return mx;
}

static void test_ttf_hinting_and_cross_size_cache(void)
{
    /* Reject non-zero index for single SFNT font and high-bit named-instance index. */
    assert_true(gfx_font_face_open("sans.ttf", 1u, 0u) == NULL);
    assert_true(gfx_font_face_open("sans.ttf", 0x10000u, 0u) == NULL);

    gfx_font_face_t *sans = gfx_font_face_open("sans.ttf", 0u, GFX_FONT_DEFAULT_CACHE_BYTES);
    gfx_font_face_t *mono = gfx_font_face_open("mono.ttf", 0u, GFX_FONT_DEFAULT_CACHE_BYTES);
    gfx_font_face_t *cjk  = gfx_font_face_open("cjk.ttf",  0u, GFX_FONT_DEFAULT_CACHE_BYTES);
    assert_true(sans != NULL);
    assert_true(mono != NULL);
    assert_true(cjk  != NULL);

    gfx_glyph_view_t g_sans_14, g_mono_16, g_cjk_14;
    assert_true(gfx_font_get_glyph(sans, 14u, 'H',     &g_sans_14));
    assert_true(gfx_font_get_glyph(mono, 16u, 'H',     &g_mono_16));
    assert_true(gfx_font_get_glyph(cjk,  14u, 0x4E2Du, &g_cjk_14)); /* '中' */

    /* Hinting / auto-hint must snap horizontal top strokes to full 255 coverage. */
    assert_eq(255u, (unsigned)top_row_max(&g_sans_14));
    assert_eq(255u, (unsigned)top_row_max(&g_mono_16));
    assert_eq(255u, (unsigned)top_row_max(&g_cjk_14));

    /* Copy 14 px bitmap, switch to 28 px, then back to 14 px; contents must match. */
    size_t sz14 = (size_t)g_sans_14.width * (size_t)g_sans_14.height;
    uint8_t *copy14 = (uint8_t *)malloc(sz14);
    assert_true(copy14 != NULL);
    memcpy(copy14, g_sans_14.bitmap, sz14);
    uint16_t w14 = g_sans_14.width, h14 = g_sans_14.height;

    gfx_glyph_view_t g_sans_28, g_sans_14_again;
    assert_true(gfx_font_get_glyph(sans, 28u, 'H', &g_sans_28));
    assert_true(g_sans_28.height > h14);
    assert_true(gfx_font_get_glyph(sans, 14u, 'H', &g_sans_14_again));
    assert_eq((unsigned)w14, (unsigned)g_sans_14_again.width);
    assert_eq((unsigned)h14, (unsigned)g_sans_14_again.height);
    assert_eq(0, memcmp(copy14, g_sans_14_again.bitmap, sz14));
    free(copy14);

    assert_eq(0, gfx_font_face_unref(cjk));
    assert_eq(0, gfx_font_face_unref(mono));
    assert_eq(0, gfx_font_face_unref(sans));
}

HOST_CASE(gui_font_ttf, open_metrics_and_refcount, NULL,
          test_ttf_open_metrics_and_refcount, NULL);
HOST_CASE(gui_font_ttf, lru_eviction_and_rendering, NULL,
          test_ttf_lru_eviction_and_rendering, NULL);
HOST_CASE(gui_font_ttf, corrupt_and_missing_fallback, NULL,
          test_ttf_corrupt_and_missing_fallback, NULL);
HOST_CASE(gui_font_ttf, hinting_and_cross_size_cache, NULL,
          test_ttf_hinting_and_cross_size_cache, NULL);

HOST_CASE_MAIN("hosttests")
