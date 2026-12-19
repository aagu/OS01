/* @os01-test
 * id: test_gui_lvgl_integration
 * layer: host
 * subsystem: gui
 * timing: strict
 * tier: nightly
 * scenarios: []
 */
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

TEST_FUNC(test_real_lvgl_rendering)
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

TEST_FUNC(test_real_lvgl_lifecycle)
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

TEST_FUNC(test_real_lvgl_pool_oom_fatal)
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

TEST_LIST_BEGIN
    TEST_ENTRY(test_real_lvgl_rendering),
    TEST_ENTRY(test_real_lvgl_lifecycle),
    TEST_ENTRY(test_real_lvgl_pool_oom_fatal),
TEST_LIST_END

int main(void)
{
    RUN_ALL_TESTS();
    return __test_stats.failed > 0 ? 1 : 0;
}
