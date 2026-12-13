/* @os01-test
 * id: test_gui_font
 * layer: host
 * subsystem: gui
 * timing: strict
 * tier: pr
 * scenarios: [gui.font.gfont_and_fallback]
 */
/*
 * test_gui_font.c — GUI-4 A8 内嵌字体、.gfont v1 按需加载、LRU 缓存与回退链测试
 */

#include "test_framework.h"

#include <gui/gui.h>
#include <gui/gui_resource.h>
#include <gui/gui_theme.h>
#include <gui/gui_widget.h>

#include "gui_font_private.h"
#include "gui_test_runtime.h"

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void wr_u16_le(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void wr_i16_le(uint8_t *p, int16_t v)
{
    wr_u16_le(p, (uint16_t)v);
}

static void wr_u32_le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

typedef struct {
    uint32_t codepoint;
    uint16_t width;
    uint16_t height;
    int8_t   bearing_x;
    int8_t   bearing_y;
    uint8_t  advance;
    uint8_t  fill_alpha;
} synth_glyph_t;

static int write_synth_gfont(const char *path, uint16_t pixel_height,
                             const synth_glyph_t *glyphs, uint32_t count)
{
    uint32_t index_offset = 32u;
    uint32_t bitmap_offset = index_offset + count * 16u;
    uint32_t total_bitmap = 0;

    for (uint32_t i = 0; i < count; i++) {
        total_bitmap += (uint32_t)glyphs[i].width * (uint32_t)glyphs[i].height;
    }

    size_t total_size = (size_t)bitmap_offset + (size_t)total_bitmap;
    uint8_t *buf = (uint8_t *)calloc(1, total_size);
    if (!buf) return -1;

    buf[0] = 'G'; buf[1] = 'F'; buf[2] = 'N'; buf[3] = 'T';
    wr_u16_le(buf + 4, GFONT_VERSION);
    wr_u16_le(buf + 6, GFONT_FLAG_A8);
    wr_u16_le(buf + 8, pixel_height);
    wr_i16_le(buf + 10, (int16_t)(pixel_height - 2u));
    wr_i16_le(buf + 12, -2);
    wr_u16_le(buf + 14, (uint16_t)(pixel_height + 2u));
    wr_u32_le(buf + 16, count);
    wr_u32_le(buf + 20, index_offset);
    wr_u32_le(buf + 24, bitmap_offset);
    wr_u32_le(buf + 28, 0u);

    uint32_t data_off = 0;
    for (uint32_t i = 0; i < count; i++) {
        uint8_t *e = buf + index_offset + i * 16u;
        uint32_t gsize = (uint32_t)glyphs[i].width * (uint32_t)glyphs[i].height;
        wr_u32_le(e + 0, glyphs[i].codepoint);
        wr_u32_le(e + 4, data_off);
        wr_u16_le(e + 8, glyphs[i].width);
        wr_u16_le(e + 10, glyphs[i].height);
        e[12] = (uint8_t)glyphs[i].bearing_x;
        e[13] = (uint8_t)glyphs[i].bearing_y;
        e[14] = glyphs[i].advance;
        e[15] = 0u;

        if (gsize > 0) {
            memset(buf + bitmap_offset + data_off, glyphs[i].fill_alpha, gsize);
        }
        data_off += gsize;
    }

    int fd = open(path, O_CREAT | O_TRUNC | O_WRONLY, 0600);
    if (fd < 0) {
        free(buf);
        return -1;
    }
    ssize_t wr = write(fd, buf, total_size);
    close(fd);
    free(buf);
    return (wr == (ssize_t)total_size) ? 0 : -1;
}

static void test_builtin_a8_fonts(void)
{
    static const uint16_t expected_sizes[GUI_THEME_FONT_ROLE_COUNT] = { 24, 20, 16, 14, 12 };

    for (uint32_t role = 0; role < GUI_THEME_FONT_ROLE_COUNT; role++) {
        const gui_builtin_font_t *bf = &g_gui_builtin_fonts[role];
        assert_eq(bf->pixel_height, expected_sizes[role]);
        assert_true(bf->ascender > 0);
        assert_true(bf->line_height >= bf->pixel_height);
        assert_true(bf->glyphs);
        assert_true(bf->bitmap_data);

        /* Verify space and printable ASCII 'A' have sensible metrics */
        const gui_builtin_glyph_t *sp = &bf->glyphs[0]; /* 0x20 */
        assert_true(sp->advance > 0);

        const gui_builtin_glyph_t *ga = &bf->glyphs['A' - GUI_BUILTIN_ASCII_FIRST];
        assert_true(ga->width > 0 && ga->height > 0);
        assert_true(ga->advance > 0);

        bool has_nonzero = false;
        size_t n = (size_t)ga->width * (size_t)ga->height;
        for (size_t i = 0; i < n; i++) {
            if (bf->bitmap_data[ga->data_offset + i] > 0) {
                has_nonzero = true;
                break;
            }
        }
        assert_true(has_nonzero);
    }
}

static void test_utf8_decode_cases(void)
{
    uint32_t cp = 0;
    const char *p = "A\xC3\xA9\xE4\xB8\xAD\xF0\x9F\x98\x80";

    cp = gui_font_utf8_next(&p);
    assert_eq(cp, (uint32_t)'A');

    cp = gui_font_utf8_next(&p);
    assert_eq(cp, 0x00E9u); /* é */

    cp = gui_font_utf8_next(&p);
    assert_eq(cp, 0x4E2Du); /* 中 */

    cp = gui_font_utf8_next(&p);
    assert_eq(cp, 0x1F600u); /* 😀 */

    cp = gui_font_utf8_next(&p);
    assert_eq(cp, 0u);

    /* Invalid continuation byte yields U+FFFD and advances */
    const char *bad = "\xFF" "Z";
    cp = gui_font_utf8_next(&bad);
    assert_eq(cp, 0xFFFDu);
    cp = gui_font_utf8_next(&bad);
    assert_eq(cp, (uint32_t)'Z');
}

static void test_gfont_load_fallback_and_render(void)
{
    char path[128];
    snprintf(path, sizeof(path), "/tmp/test_gui_font_%d.gfont", (int)getpid());

    synth_glyph_t glyphs[2] = {
        { 0x4E2Du, 12, 12, 1, 11, 14, 255u }, /* 中 */
        { 0x6587u, 12, 12, 1, 11, 14, 200u }, /* 文 */
    };
    assert_eq(write_synth_gfont(path, 14, glyphs, 2), 0);

    gui_font_t *font = gui_font_load_file(path, 0);
    assert_true(font);

    gui_test_reset();
    gui_config_t cfg = { .mode = GUI_MODE_OFFSCREEN, .width = 160, .height = 64, .buffer_lines = 16 };
    gui_platform_t *plat = gui_platform_create(&cfg);
    assert_true(plat);

    /* Bind fallback font to BODY role */
    assert_eq(gui_font_set_fallback(plat, GUI_THEME_FONT_BODY, font), 0);

    /* Idempotent re-bind to same role must not double refcount */
    assert_eq(gui_font_set_fallback(plat, GUI_THEME_FONT_BODY, font), 0);

    /* Unload while bound must fail with EBUSY */
    errno = 0;
    assert_eq(gui_font_unload(font), -1);
    assert_eq(errno, EBUSY);

    /* Create root + label with CJK UTF-8 text and render */
    gui_widget_t root = GUI_WIDGET_NONE;
    gui_widget_t lbl = GUI_WIDGET_NONE;
    assert_eq(gui_widget_create(plat, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root), 0);
    assert_eq(gui_widget_create(plat, root, GUI_WIDGET_LABEL, &lbl), 0);

    gui_geometry_t g = { 8, 8, GUI_SIZE_PX(120), GUI_SIZE_PX(32) };
    assert_eq(gui_widget_set_geometry(plat, lbl, &g), 0);
    assert_eq(gui_widget_set_text(plat, lbl, "\xE4\xB8\xAD\xE6\x96\x87"), 0);

    gui_platform_step(plat, NULL);

    /* Verify rendered label area contains pixels distinct from background */
    uint32_t bg = gui_platform_get_pixel(plat, 0, 0);
    int diff_pixels = 0;
    for (int y = 8; y < 36; y++) {
        for (int x = 8; x < 48; x++) {
            if (gui_platform_get_pixel(plat, (uint32_t)x, (uint32_t)y) != bg) {
                diff_pixels++;
            }
        }
    }
    assert_true(diff_pixels >= 100);

    /* Bind to second role, unbind first -> still EBUSY; unbind second -> unload succeeds */
    assert_eq(gui_font_set_fallback(plat, GUI_THEME_FONT_TITLE, font), 0);
    assert_eq(gui_font_set_fallback(plat, GUI_THEME_FONT_BODY, NULL), 0);
    errno = 0;
    assert_eq(gui_font_unload(font), -1);
    assert_eq(errno, EBUSY);

    /* Destroying platform releases remaining ref */
    gui_platform_destroy(plat);
    assert_eq(gui_font_unload(font), 0);

    unlink(path);
}

static void test_gfont_lru_eviction(void)
{
    char path[128];
    snprintf(path, sizeof(path), "/tmp/test_gui_font_lru_%d.gfont", (int)getpid());

    /* 12 glyphs * (32 * 32 = 1024 B) = 12 KiB > 4 KiB minimum cache */
    synth_glyph_t glyphs[12];
    for (uint32_t i = 0; i < 12; i++) {
        glyphs[i].codepoint = 0x5000u + i;
        glyphs[i].width = 32;
        glyphs[i].height = 32;
        glyphs[i].bearing_x = 0;
        glyphs[i].bearing_y = 28;
        glyphs[i].advance = 32;
        glyphs[i].fill_alpha = (uint8_t)(100u + i * 10u);
    }
    assert_eq(write_synth_gfont(path, 32, glyphs, 12), 0);

    /* Minimum cache_bytes (clamped to 4096 B) holds at most 4 glyphs */
    gui_font_t *font = gui_font_load_file(path, 4096u);
    assert_true(font);

    /* Touch all 12 glyphs, forcing LRU evictions, then re-read first glyph */
    for (uint32_t i = 0; i < 12; i++) {
        gui_glyph_view_t view;
        gui_font_lookup_glyph(GUI_THEME_FONT_BODY, font, 0x5000u + i, &view);
        assert_true(view.bitmap);
        assert_eq(view.width, 32u);
        assert_eq(view.height, 32u);
        assert_eq(view.bitmap[0], (uint8_t)(100u + i * 10u));
        assert_eq(view.bitmap[1023], (uint8_t)(100u + i * 10u));
    }

    /* Re-fetch glyph 0 (was evicted) and verify it reloads identically */
    gui_glyph_view_t reloaded;
    gui_font_lookup_glyph(GUI_THEME_FONT_BODY, font, 0x5000u, &reloaded);
    assert_true(reloaded.bitmap);
    assert_eq(reloaded.bitmap[0], 100u);
    assert_eq(reloaded.bitmap[1023], 100u);

    assert_eq(gui_font_unload(font), 0);
    unlink(path);
}

static void test_gfont_invalid_files(void)
{
    char path[128];
    snprintf(path, sizeof(path), "/tmp/test_gui_font_bad_%d.gfont", (int)getpid());

    /* NULL path -> EINVAL */
    errno = 0;
    assert_true((gui_font_load_file(NULL, 0) == NULL));
    assert_eq(errno, EINVAL);

    /* Non-existent path -> ENOENT */
    errno = 0;
    assert_true((gui_font_load_file("/tmp/does_not_exist_gui_font_99999.gfont", 0) == NULL));
    assert_eq(errno, ENOENT);

    /* Bad magic */
    {
        uint8_t bad[64];
        memset(bad, 0, sizeof(bad));
        bad[0] = 'X'; bad[1] = 'X'; bad[2] = 'X'; bad[3] = 'X';
        int fd = open(path, O_CREAT | O_TRUNC | O_WRONLY, 0600);
        assert_true(fd >= 0);
        assert_eq(write(fd, bad, sizeof(bad)), (ssize_t)sizeof(bad));
        close(fd);

        errno = 0;
        assert_true((gui_font_load_file(path, 0) == NULL));
        assert_eq(errno, EINVAL);
    }

    /* Unsorted codepoints */
    {
        synth_glyph_t unsorted[2] = {
            { 0x5002u, 8, 8, 0, 8, 8, 255u },
            { 0x5001u, 8, 8, 0, 8, 8, 255u },
        };
        assert_eq(write_synth_gfont(path, 14, unsorted, 2), 0);
        errno = 0;
        assert_true((gui_font_load_file(path, 0) == NULL));
        assert_eq(errno, EINVAL);
    }

    /* Oversized glyph dimension (> 128) */
    {
        synth_glyph_t big[1] = {
            { 0x5001u, 129, 8, 0, 8, 8, 255u },
        };
        assert_eq(write_synth_gfont(path, 14, big, 1), 0);
        errno = 0;
        assert_true((gui_font_load_file(path, 0) == NULL));
        assert_eq(errno, EINVAL);
    }

    /* NULL unload -> EINVAL */
    errno = 0;
    assert_eq(gui_font_unload(NULL), -1);
    assert_eq(errno, EINVAL);

    unlink(path);
}

TEST_LIST_BEGIN
    TEST_ENTRY(test_builtin_a8_fonts),
    TEST_ENTRY(test_utf8_decode_cases),
    TEST_ENTRY(test_gfont_load_fallback_and_render),
    TEST_ENTRY(test_gfont_lru_eviction),
    TEST_ENTRY(test_gfont_invalid_files),
TEST_LIST_END

TEST_MAIN()
