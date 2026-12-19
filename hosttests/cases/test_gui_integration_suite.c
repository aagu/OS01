/* @os01-test
 * id: test_gui_integration_suite
 * layer: host
 * subsystem: gui
 * timing: strict
 * tier: nightly
 * scenarios: []
 */
/*
 * Aggregated GUI integration suite combining:
 *   - test_gui_lvgl_integration (3 cases)
 *   - test_gui_font (5 cases)
 *   - test_gui_widgets_ext (3 cases)
 */
#define HOSTTEST_SUITE_ID gui_integration_suite
#include "test_framework.h"
#include <gui/gui_layout.h>
#include <gui/gui_platform.h>
#include <gui/gui_theme.h>
#include <gui/gui_widget.h>
#include <gui_assert.h>
#include <gui_platform_private.h>
#include <gui_pool_private.h>
#include <gui_tick.h>
#include "gui_test_runtime.h"
#include <errno.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

bool g_gui_test_tamper_header = false;

static void reset_tamper(void)
{
    g_gui_test_tamper_header = false;
}

/* ══ Section 1: lvgl_integration ══ */


static void set_box(gui_platform_t *p, gui_widget_t w, int32_t x, int32_t y,
                    int32_t width, int32_t height, gui_color_role_t bg)
{
    gui_geometry_t geom = {
        .x = x,
        .y = y,
        .width = GUI_SIZE_PX(width),
        .height = GUI_SIZE_PX(height),
    };
    assert_eq(0, gui_widget_set_geometry(p, w, &geom));

    gui_appearance_t ap = GUI_APPEARANCE_DEFAULT; ap.bg_role = bg; ap.filled = true;
    ap.rounded = false;
    ap.bordered = false;
    ap.elevation = GUI_THEME_ELEVATION_0;
    assert_eq(0, gui_widget_set_appearance(p, w, &ap));
}

static void test_real_lvgl_rendering(void)
{
    gui_test_reset();

    gui_config_t cfg = {
        .mode = GUI_MODE_OFFSCREEN,
        .width = 40,
        .height = 30,
        .buffer_lines = 7
    };

    gui_platform_t *p = gui_platform_create(&cfg);
    assert_not_null(p);

    const gui_theme_colors_t *c = gui_theme_colors();

    /* 原生根容器 + 满屏底色容器（无圆角/阴影/边框） */
    gui_widget_t root = GUI_WIDGET_NONE;
    assert_eq(0, gui_widget_create(p, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));
    gui_widget_t bg_box = GUI_WIDGET_NONE;
    assert_eq(0, gui_widget_create(p, root, GUI_WIDGET_CONTAINER, &bg_box));
    set_box(p, bg_box, 0, 0, 40, 30, GUI_COLOR_INVERSE_SURFACE);

    /* 主色矩形 (覆盖 x: 8..23, y: 4..19) */
    gui_widget_t rect = GUI_WIDGET_NONE;
    assert_eq(0, gui_widget_create(p, root, GUI_WIDGET_CONTAINER, &rect));
    set_box(p, rect, 8, 4, 16, 16, GUI_COLOR_PRIMARY);

    /* 亮块 (覆盖 x: 26..35, y: 5..16) */
    gui_widget_t white_box = GUI_WIDGET_NONE;
    assert_eq(0, gui_widget_create(p, root, GUI_WIDGET_CONTAINER, &white_box));
    set_box(p, white_box, 26, 5, 10, 12, GUI_COLOR_ON_PRIMARY);

    /* 执行单步原生渲染 */
    uint32_t next_delay = 0;
    gui_status_t status = gui_platform_step(p, &next_delay);
    assert_eq(GUI_STATUS_OK, status);
    assert_true(next_delay <= 100);

    uint32_t bg = c->inverse_surface;
    uint32_t blue = c->primary;
    uint32_t white = c->on_primary;

    /* 1. 画布四角采样 */
    assert_eq(bg, gui_platform_get_pixel(p, 0, 0));
    assert_eq(bg, gui_platform_get_pixel(p, 39, 0));
    assert_eq(bg, gui_platform_get_pixel(p, 0, 29));
    assert_eq(bg, gui_platform_get_pixel(p, 39, 29));

    /* 2. 背景采样点 */
    assert_eq(bg, gui_platform_get_pixel(p, 2, 10));
    assert_eq(bg, gui_platform_get_pixel(p, 38, 10));
    assert_eq(bg, gui_platform_get_pixel(p, 20, 2));
    assert_eq(bg, gui_platform_get_pixel(p, 20, 28));

    /* 3. 主色矩形内部采样 */
    assert_eq(blue, gui_platform_get_pixel(p, 12, 10));
    assert_eq(blue, gui_platform_get_pixel(p, 8, 4));
    assert_eq(blue, gui_platform_get_pixel(p, 23, 19));

    /* 4. 亮块内部采样 */
    assert_eq(white, gui_platform_get_pixel(p, 26, 5));
    assert_eq(white, gui_platform_get_pixel(p, 30, 10));
    assert_eq(white, gui_platform_get_pixel(p, 35, 16));

    /* 5. 跨行采样验证 */
    assert_eq(bg, gui_platform_get_pixel(p, 2, 6));
    assert_eq(bg, gui_platform_get_pixel(p, 2, 7));
    assert_eq(bg, gui_platform_get_pixel(p, 2, 13));
    assert_eq(bg, gui_platform_get_pixel(p, 2, 14));

    assert_eq(blue, gui_platform_get_pixel(p, 12, 6));
    assert_eq(blue, gui_platform_get_pixel(p, 12, 7));
    assert_eq(blue, gui_platform_get_pixel(p, 12, 13));
    assert_eq(blue, gui_platform_get_pixel(p, 12, 14));

    assert_eq(white, gui_platform_get_pixel(p, 30, 6));
    assert_eq(white, gui_platform_get_pixel(p, 30, 7));
    assert_eq(white, gui_platform_get_pixel(p, 30, 13));
    assert_eq(white, gui_platform_get_pixel(p, 30, 14));

    /* 6. 像素 X 掩码核对 */
    uint32_t px = gui_platform_get_pixel(p, 12, 10);
    assert_eq(0, px & 0xFF000000u);

    /* 7. 越界查询返回 0xFFFFFFFF 且设置 EINVAL */
    errno = 0;
    assert_eq(0xFFFFFFFFu, gui_platform_get_pixel(p, 40, 0));
    assert_eq(EINVAL, errno);

    gui_platform_destroy(p);
}

static void test_real_lvgl_lifecycle(void)
{
    gui_test_reset();

    gui_config_t cfg = {
        .mode = GUI_MODE_OFFSCREEN,
        .width = 64,
        .height = 32,
        .buffer_lines = 8
    };

    /* 基准轮：测定初始原生池可用量 */
    gui_platform_t *p0 = gui_platform_create(&cfg);
    assert_not_null(p0);
    gui_pool_stats_t st0;
    gui_platform_pool_stats(p0, &st0);
    size_t baseline_free = st0.free_bytes;
    assert_true(baseline_free > 0);
    gui_platform_destroy(p0);

    /* 50 次 create -> 控件 -> step -> destroy */
    for (int iter = 0; iter < 50; iter++) {
        uint32_t mmap_before = g_gui_test_counts.mmap;
        uint32_t munmap_before = g_gui_test_counts.munmap;

        gui_platform_t *p = gui_platform_create(&cfg);
        assert_not_null(p);

        gui_pool_stats_t st;
        gui_platform_pool_stats(p, &st);
        assert_eq(baseline_free, st.free_bytes);

        gui_widget_t root = GUI_WIDGET_NONE;
        gui_widget_t btn = GUI_WIDGET_NONE;
        assert_eq(0, gui_widget_create(p, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));
        assert_eq(0, gui_widget_create(p, root, GUI_WIDGET_BUTTON, &btn));
        gui_geometry_t bg = { .x = 10, .y = 5, .width = GUI_SIZE_PX(20), .height = GUI_SIZE_PX(10) };
        assert_eq(0, gui_widget_set_geometry(p, btn, &bg));

        uint32_t next_delay = 0;
        gui_status_t rc = gui_platform_step(p, &next_delay);
        assert_eq(GUI_STATUS_OK, rc);

        gui_platform_destroy(p);

        /* 逐轮追踪平台映射/释放对数 (native_pool + shadow_canvas) */
        uint32_t delta_mmap = g_gui_test_counts.mmap - mmap_before;
        uint32_t delta_munmap = g_gui_test_counts.munmap - munmap_before;
        assert_eq(delta_mmap, delta_munmap);
        assert_true(delta_mmap >= 2);
        assert_eq(g_gui_test_counts.mmap, g_gui_test_counts.munmap);

        gui_test_advance_now(50);
    }

    /* 离屏所有设备 open/ownership 计数必须为 0 */
    assert_eq(0, g_gui_test_counts.acquire);
    assert_eq(0, g_gui_test_counts.present);
    assert_eq(0, g_gui_test_counts.release);
    assert_eq(0, g_gui_test_counts.close);
}

static void test_real_lvgl_pool_oom_fatal(void)
{
    gui_test_reset();

    pid_t pid = fork();
    assert_true(pid >= 0);

    if (pid == 0) {
        gui_config_t cfg = {
            .mode = GUI_MODE_OFFSCREEN,
            .width = 100,
            .height = 50,
            .buffer_lines = 10
        };
        gui_platform_t *p = gui_platform_create(&cfg);
        if (!p) {
            _exit(3);
        }

        size_t chunk_sizes[] = { 4096, 256, 16, 1 };
        for (int i = 0; i < 4; i++) {
            size_t sz = chunk_sizes[i];
            while (1) {
                void *ptr = gui_platform_pool_alloc(p, sz);
                if (!ptr) {
                    break;
                }
            }
        }

        void *probe = gui_platform_pool_alloc(p, 1);
        if (probe != NULL) {
            _exit(4);
        }

        GUI_ASSERT_MALLOC(probe);
        _exit(2);
    }

    int status = 0;
    int waited_ms = 0;
    pid_t ret = 0;
    while (waited_ms < 5000) {
        ret = waitpid(pid, &status, WNOHANG);
        if (ret != 0) break;
        usleep(10000);
        waited_ms += 10;
    }

    if (ret == 0) {
        kill(pid, SIGKILL);
        waitpid(pid, &status, 0);
        assert_true(false);
    }

    assert_eq(pid, ret);
    assert_true(WIFEXITED(status));
    assert_eq(1, WEXITSTATUS(status));

    gui_config_t cfg_parent = {
        .mode = GUI_MODE_OFFSCREEN,
        .width = 40,
        .height = 30,
        .buffer_lines = 10
    };
    gui_platform_t *p_parent = gui_platform_create(&cfg_parent);
    assert_not_null(p_parent);
    gui_platform_destroy(p_parent);
}


/* ══ Section 2: font ══ */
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


/* ══ Section 3: widgets_ext ══ */
#include "test_framework.h"

#include <gui/gui.h>
#include <gui/gui_event.h>
#include <gui/gui_focus.h>
#include <gui/gui_input.h>
#include <gui/gui_layout.h>
#include <gui/gui_resource.h>
#include <gui/gui_widget.h>

#include "gui_input_private.h"
#include "gui_test_runtime.h"

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

typedef struct {
    int value_changed_count;
    int clicked_count;
    gui_widget_t last_target;
} ext_event_log_t;

static void on_ext_event(const gui_event_t *ev, void *user)
{
    ext_event_log_t *log = (ext_event_log_t *)user;
    if (!log || !ev) return;
    log->last_target = ev->target;
    if (ev->kind == GUI_EVENT_VALUE_CHANGED) {
        log->value_changed_count++;
    } else if (ev->kind == GUI_EVENT_ACTIVATE) {
        log->clicked_count++;
    }
}

static void feed_ps2_make_break(gui_input_t *input, uint8_t make_code, bool extended)
{
    uint8_t seq[4];
    size_t n = 0;
    if (extended) seq[n++] = 0xE0u;
    seq[n++] = make_code;
    if (extended) seq[n++] = 0xE0u;
    seq[n++] = (uint8_t)(make_code | 0x80u);
    gui_input_test_feed_keybytes(input, seq, n);
}

static void test_slider_contract_and_keyboard(void)
{
    gui_test_reset();
    gui_config_t cfg = { .mode = GUI_MODE_OFFSCREEN, .width = 320, .height = 200, .buffer_lines = 32 };
    gui_platform_t *plat = gui_platform_create(&cfg);
    assert_true(plat);
    gui_input_config_t icfg;
    memset(&icfg, 0, sizeof(icfg));
    icfg.mode = GUI_INPUT_SYNTHETIC;
    icfg.require_mouse = false;
    gui_input_t *input = gui_input_create(plat, &icfg);
    assert_true(input);

    gui_widget_t root = GUI_WIDGET_NONE;
    gui_widget_t slider = GUI_WIDGET_NONE;
    gui_widget_t child = GUI_WIDGET_NONE;
    assert_eq(gui_widget_create(plat, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root), 0);

    /* Slider cannot be root */
    errno = 0;
    assert_eq(gui_widget_create(plat, GUI_WIDGET_NONE, GUI_WIDGET_SLIDER, &slider), -1);
    assert_eq(errno, EINVAL);

    /* Create slider under root */
    assert_eq(gui_widget_create(plat, root, GUI_WIDGET_SLIDER, &slider), 0);
    gui_widget_kind_t kind = GUI_WIDGET_KIND_COUNT;
    assert_eq(gui_widget_get_kind(plat, slider, &kind), 0);
    assert_eq(kind, GUI_WIDGET_SLIDER);

    /* Slider is a leaf: cannot parent children */
    errno = 0;
    assert_eq(gui_widget_create(plat, slider, GUI_WIDGET_LABEL, &child), -1);
    assert_eq(errno, EINVAL);

    /* Invalid range (min >= max) rejected */
    errno = 0;
    assert_eq(gui_slider_set_range(plat, slider, 50, 50), -1);
    assert_eq(errno, EINVAL);
    errno = 0;
    assert_eq(gui_slider_set_range(plat, slider, 60, 10), -1);
    assert_eq(errno, EINVAL);

    /* Non-slider rejected with EOPNOTSUPP */
    errno = 0;
    assert_eq(gui_slider_set_range(plat, root, 0, 100), -1);
    assert_eq(errno, EOPNOTSUPP);

    /* Programmatic set_value clamps and does NOT fire VALUE_CHANGED */
    ext_event_log_t log = { 0 };
    assert_eq(gui_widget_set_event_handler(plat, slider, on_ext_event, &log), 0);
    assert_eq(gui_slider_set_range(plat, slider, 10, 50), 0);
    assert_eq(gui_slider_set_value(plat, slider, 999), 0);
    int32_t val = 0;
    assert_eq(gui_slider_get_value(plat, slider, &val), 0);
    assert_eq(val, 50);
    assert_eq(gui_slider_set_value(plat, slider, -5), 0);
    assert_eq(gui_slider_get_value(plat, slider, &val), 0);
    assert_eq(val, 10);
    assert_eq(log.value_changed_count, 0);

    /* Register focus and adjust slider via Right arrow (PS/2 E0 4D) */
    gui_geometry_t sg = { 20, 40, GUI_SIZE_PX(200), GUI_SIZE_PX(24) };
    assert_eq(gui_widget_set_geometry(plat, slider, &sg), 0);
    assert_eq(gui_focus_register(input, slider, GUI_FOCUS_TAB), 0);
    assert_eq(gui_focus_set(input, slider), 0);

    feed_ps2_make_break(input, 0x4Du, true); /* Right arrow */
    assert_eq(gui_input_dispatch(input, NULL, 0), 0);
    assert_eq(gui_platform_step(plat, NULL), GUI_STATUS_OK);
    assert_eq(gui_slider_get_value(plat, slider, &val), 0);
    assert_true(val > 10);
    assert_eq(log.value_changed_count, 1);
    assert_eq(log.last_target.id, slider.id);

    /* Render slider and verify pixels are drawn */
    gui_platform_step(plat, NULL);
    uint32_t bg = gui_platform_get_pixel(plat, 0, 0);
    int diff = 0;
    for (int y = 40; y < 64; y++) {
        for (int x = 20; x < 220; x++) {
            if (gui_platform_get_pixel(plat, (uint32_t)x, (uint32_t)y) != bg) diff++;
        }
    }
    assert_true(diff > 100);

    gui_input_destroy(input);
    gui_platform_destroy(plat);
}

static void test_textinput_editing_and_utf8_bounds(void)
{
    gui_test_reset();
    gui_config_t cfg = { .mode = GUI_MODE_OFFSCREEN, .width = 320, .height = 200, .buffer_lines = 32 };
    gui_platform_t *plat = gui_platform_create(&cfg);
    assert_true(plat);
    gui_input_config_t icfg;
    memset(&icfg, 0, sizeof(icfg));
    icfg.mode = GUI_INPUT_SYNTHETIC;
    icfg.require_mouse = false;
    gui_input_t *input = gui_input_create(plat, &icfg);
    assert_true(input);

    gui_widget_t root = GUI_WIDGET_NONE;
    gui_widget_t ti = GUI_WIDGET_NONE;
    assert_eq(gui_widget_create(plat, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root), 0);
    assert_eq(gui_widget_create(plat, root, GUI_WIDGET_TEXTINPUT, &ti), 0);

    /* set_text strips \r and \n */
    assert_eq(gui_widget_set_text(plat, ti, "ab\r\ncd\n"), 0);
    char buf[32];
    size_t len = 99;
    assert_eq(gui_widget_get_text(plat, ti, NULL, 0, &len), 0);
    assert_eq(len, 4u);
    assert_eq(gui_widget_get_text(plat, ti, buf, sizeof(buf), &len), 0);
    assert_true(strcmp(buf, "abcd") == 0);
    assert_eq(len, 4u);

    /* Small buffer truncation preserves NUL termination */
    char small[3];
    assert_eq(gui_widget_get_text(plat, ti, small, sizeof(small), &len), 0);
    assert_true(strcmp(small, "ab") == 0);
    assert_eq(len, 4u);

    /* UTF-8 safe truncation when shrinking max_len */
    assert_eq(gui_widget_set_text(plat, ti, "A\xE4\xB8\xAD" "B"), 0); /* 1 + 3 + 1 = 5 bytes */
    assert_eq(gui_textinput_set_max_len(plat, ti, 3), 0); /* cannot split 3-byte 中 -> keeps "A" */
    assert_eq(gui_widget_get_text(plat, ti, buf, sizeof(buf), &len), 0);
    assert_true(strcmp(buf, "A") == 0);
    assert_eq(len, 1u);

    size_t cur = 99;
    assert_eq(gui_textinput_get_cursor(plat, ti, &cur), 0);
    assert_eq(cur, 1u);

    /* Invalid max_len rejected */
    errno = 0;
    assert_eq(gui_textinput_set_max_len(plat, ti, 0), -1);
    assert_eq(errno, EINVAL);
    errno = 0;
    assert_eq(gui_textinput_set_max_len(plat, ti, GUI_TEXTINPUT_MAX_LEN_LIMIT + 1u), -1);
    assert_eq(errno, EINVAL);

    /* Restore max_len and test live keyboard editing + events */
    assert_eq(gui_textinput_set_max_len(plat, ti, 64), 0);
    assert_eq(gui_widget_set_text(plat, ti, ""), 0);

    ext_event_log_t log = { 0 };
    assert_eq(gui_widget_set_event_handler(plat, ti, on_ext_event, &log), 0);
    assert_eq(gui_focus_register(input, ti, GUI_FOCUS_TAB), 0);
    assert_eq(gui_focus_set(input, ti), 0);

    /* Type 'a' (0x1E), 'b' (0x30), Backspace (0x0E), 'c' (0x2E), Enter (0x1C) */
    feed_ps2_make_break(input, 0x1Eu, false); /* a */
    feed_ps2_make_break(input, 0x30u, false); /* b */
    feed_ps2_make_break(input, 0x0Eu, false); /* Backspace */
    feed_ps2_make_break(input, 0x2Eu, false); /* c */
    feed_ps2_make_break(input, 0x1Cu, false); /* Enter */
    assert_eq(gui_input_dispatch(input, NULL, 0), 0);
    assert_eq(gui_platform_step(plat, NULL), GUI_STATUS_OK);

    assert_eq(gui_widget_get_text(plat, ti, buf, sizeof(buf), &len), 0);
    assert_true(strcmp(buf, "ac") == 0);
    assert_eq(log.value_changed_count, 4);
    assert_eq(log.clicked_count, 0); /* Enter is consumed without inserting newline */

    gui_input_destroy(input);
    gui_platform_destroy(plat);
}

static void test_scroll_and_icon_apis(void)
{
    gui_test_reset();
    gui_config_t cfg = { .mode = GUI_MODE_OFFSCREEN, .width = 240, .height = 160, .buffer_lines = 32 };
    gui_platform_t *plat = gui_platform_create(&cfg);
    assert_true(plat);

    gui_widget_t root = GUI_WIDGET_NONE;
    gui_widget_t box = GUI_WIDGET_NONE;
    gui_widget_t btn = GUI_WIDGET_NONE;
    gui_widget_t tall = GUI_WIDGET_NONE;
    assert_eq(gui_widget_create(plat, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root), 0);
    assert_eq(gui_widget_create(plat, root, GUI_WIDGET_CONTAINER, &box), 0);
    assert_eq(gui_widget_create(plat, box, GUI_WIDGET_CONTAINER, &tall), 0);
    assert_eq(gui_widget_create(plat, root, GUI_WIDGET_BUTTON, &btn), 0);

    gui_geometry_t bg_rect = { 0, 0, GUI_SIZE_PX(100), GUI_SIZE_PX(80) };
    gui_geometry_t tall_rect = { 0, 0, GUI_SIZE_PX(100), GUI_SIZE_PX(300) };
    assert_eq(gui_widget_set_geometry(plat, box, &bg_rect), 0);
    assert_eq(gui_widget_set_geometry(plat, tall, &tall_rect), 0);

    gui_scroll_t sc = { false, true, 0, 0 };
    assert_eq(gui_widget_set_scroll(plat, box, &sc), 0);
    assert_eq(gui_widget_set_scroll_pos(plat, box, 50, 100), 0);

    int32_t sx = -1, sy = -1;
    assert_eq(gui_widget_get_scroll(plat, box, &sx, &sy), 0);
    assert_eq(sx, 0);    /* horizontal scroll disabled -> clamped to 0 */
    assert_eq(sy, 100);  /* vertical scroll enabled and within 300 - 80 = 220 */

    /* Negative scroll clamps to 0 */
    assert_eq(gui_widget_set_scroll_pos(plat, box, -10, -20), 0);
    assert_eq(gui_widget_get_scroll(plat, box, &sx, &sy), 0);
    assert_eq(sx, 0);
    assert_eq(sy, 0);

    /* Icon API: valid on BUTTON, invalid on CONTAINER, invalid enum rejected */
    assert_eq(gui_widget_set_icon(plat, btn, GUI_ICON_TERMINAL), 0);
    errno = 0;
    assert_eq(gui_widget_set_icon(plat, box, GUI_ICON_TERMINAL), -1);
    assert_eq(errno, EOPNOTSUPP);
    errno = 0;
    assert_eq(gui_widget_set_icon(plat, btn, GUI_ICON_COUNT), -1);
    assert_eq(errno, EINVAL);

    /* Render button with icon */
    gui_geometry_t btn_g = { 120, 20, GUI_SIZE_PX(48), GUI_SIZE_PX(32) };
    assert_eq(gui_widget_set_geometry(plat, btn, &btn_g), 0);
    gui_platform_step(plat, NULL);

    /* Clear icon */
    assert_eq(gui_widget_set_icon(plat, btn, GUI_ICON_NONE), 0);

    gui_platform_destroy(plat);
}


HOST_CASE(HOSTTEST_SUITE_ID, lvgl_test_real_lvgl_rendering, reset_tamper, test_real_lvgl_rendering, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, lvgl_test_real_lvgl_lifecycle, reset_tamper, test_real_lvgl_lifecycle, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, lvgl_test_real_lvgl_pool_oom_fatal, reset_tamper, test_real_lvgl_pool_oom_fatal, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, font_test_builtin_a8_fonts, reset_tamper, test_builtin_a8_fonts, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, font_test_utf8_decode_cases, reset_tamper, test_utf8_decode_cases, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, font_test_gfont_load_fallback_and_render, reset_tamper, test_gfont_load_fallback_and_render, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, font_test_gfont_lru_eviction, reset_tamper, test_gfont_lru_eviction, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, font_test_gfont_invalid_files, reset_tamper, test_gfont_invalid_files, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, wext_test_slider_contract_and_keyboard, reset_tamper, test_slider_contract_and_keyboard, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, wext_test_textinput_editing_and_utf8_bounds, reset_tamper, test_textinput_editing_and_utf8_bounds, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, wext_test_scroll_and_icon_apis, reset_tamper, test_scroll_and_icon_apis, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
