/* @os01-test
 * id: test_gui_lifecycle
 * layer: host
 * subsystem: gui
 * timing: strict
 * tier: pr
 * scenarios: [gui.lifecycle.surface_layer_oom_pool_exhaustion, gui.timing.distribution_and_resize]
 */
/*
 * test_gui_lifecycle.c — WB-4 surface/layer 显式引用计数、反复创建/销毁、低内存故障注入与内存池耗尽恢复回归
 */

#include "test_framework.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <gui/gui.h>
#include <gui/gui_resource.h>

#include "gui_platform_private.h"
#include "gui_pool_private.h"
#include "gui_resource_private.h"
#include "gui_test_runtime.h"

static gui_platform_t *make_offscreen(uint32_t w, uint32_t h)
{
    gui_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.mode = GUI_MODE_OFFSCREEN;
    cfg.width = w;
    cfg.height = h;
    cfg.buffer_lines = 64;
    return gui_platform_create(&cfg);
}

static gui_platform_t *make_onscreen(uint32_t w, uint32_t h)
{
    g_gui_test_fb_info.width = w;
    g_gui_test_fb_info.height = h;
    g_gui_test_fb_info.stride = w * 4u;
    g_gui_test_fb_info.bpp = 32;
    g_gui_test_fb_info.format = FB_FORMAT_RGB32;

    gui_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.mode = GUI_MODE_ONSCREEN;
    cfg.width = 0;
    cfg.height = 0;
    cfg.buffer_lines = 64;
    return gui_platform_create(&cfg);
}

/* 1. 平台反复创建/销毁（50 轮）：mmap == munmap，零泄露，池状态干净 */
TEST_FUNC(test_lifecycle_platform_churn_50_rounds)
{
    gui_test_reset();

    for (int round = 0; round < 50; round++) {
        gui_platform_t *p = (round % 2 == 0)
            ? make_offscreen(160, 120)
            : make_onscreen(320, 240);
        assert_not_null(p);

        gui_pool_stats_t ps;
        gui_pool_get_stats(p->pool, &ps);
        assert_eq(0, (long)ps.used);
        assert_true(ps.total >= 512u * 1024u);

        gui_widget_t root = GUI_WIDGET_NONE;
        gui_widget_t lbl = GUI_WIDGET_NONE;
        assert_eq(0, gui_widget_create(p, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));
        assert_eq(0, gui_widget_create(p, root, GUI_WIDGET_LABEL, &lbl));
        assert_eq(0, gui_widget_set_text(p, lbl, "churn"));

        uint32_t delay = 0;
        assert_eq(GUI_STATUS_OK, gui_platform_step(p, &delay));

        gui_platform_destroy(p);
        assert_eq((long)g_gui_test_counts.mmap, (long)g_gui_test_counts.munmap);
    }
}

/* 2. 控件树反复创建/销毁（500 轮）：pool_used 归零、峰值有界 */
TEST_FUNC(test_lifecycle_widget_churn_500_rounds)
{
    gui_test_reset();
    gui_platform_t *p = make_offscreen(240, 160);
    assert_not_null(p);

    size_t peak_after_10 = 0;
    for (int round = 0; round < 500; round++) {
        gui_widget_t root = GUI_WIDGET_NONE;
        gui_widget_t lbl = GUI_WIDGET_NONE;
        gui_widget_t btn = GUI_WIDGET_NONE;
        gui_widget_t sld = GUI_WIDGET_NONE;
        gui_widget_t inp = GUI_WIDGET_NONE;

        assert_eq(0, gui_widget_create(p, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));
        assert_eq(0, gui_widget_create(p, root, GUI_WIDGET_LABEL, &lbl));
        assert_eq(0, gui_widget_create(p, root, GUI_WIDGET_BUTTON, &btn));
        assert_eq(0, gui_widget_create(p, root, GUI_WIDGET_SLIDER, &sld));
        assert_eq(0, gui_widget_create(p, root, GUI_WIDGET_TEXTINPUT, &inp));

        char buf[96];
        snprintf(buf, sizeof(buf), "round-%03d-payload-abcdefghijklmnopqrstuvwxyz", round);
        assert_eq(0, gui_widget_set_text(p, lbl, buf));
        gui_widget_t btn_lbl = GUI_WIDGET_NONE;
        assert_eq(0, gui_widget_create(p, btn, GUI_WIDGET_LABEL, &btn_lbl));
        assert_eq(0, gui_widget_set_text(p, btn_lbl, "OK"));
        assert_eq(0, gui_widget_set_text(p, inp, buf));

        assert_eq(0, gui_widget_destroy(p, root));

        if (round == 10) {
            gui_pool_stats_t ps;
            gui_pool_get_stats(p->pool, &ps);
            peak_after_10 = ps.max_used;
        }
    }

    assert_eq(0, (long)p->stat_widgets_live);
    gui_pool_stats_t ps;
    gui_pool_get_stats(p->pool, &ps);
    assert_eq(0, (long)ps.used);
    /* 峰值应稳定有界，绝不随 500 轮线性增长 */
    assert_true(ps.max_used <= peak_after_10 + 4096u);

    gui_platform_destroy(p);
    assert_eq((long)g_gui_test_counts.mmap, (long)g_gui_test_counts.munmap);
}

/* 3. surface / layer 显式引用计数、预算上限、池满回退 mmap 与溢出保护 */
TEST_FUNC(test_lifecycle_surface_layer_refcount_and_budget)
{
    gui_test_reset();
    gui_platform_t *p = make_offscreen(160, 120);
    assert_not_null(p);

    /* 非法参数防御 */
    errno = 0;
    assert_null(gui_surface_create(NULL, 16, 16, GUI_PIXEL_FORMAT_XRGB8888));
    assert_eq(EINVAL, errno);
    assert_null(gui_surface_create(p, 0, 16, GUI_PIXEL_FORMAT_XRGB8888));
    assert_eq(EINVAL, errno);
    assert_null(gui_surface_create(p, GUI_SURFACE_MAX_DIM + 1u, 4, GUI_PIXEL_FORMAT_XRGB8888));
    assert_eq(EINVAL, errno);
    assert_null(gui_surface_create(p, 16, 16, GUI_PIXEL_FORMAT_UNKNOWN));
    assert_eq(EINVAL, errno);

    /* 小表面（<= 64 KiB）走原生池 */
    gui_surface_t *s_small = gui_surface_create(p, 64, 64, GUI_PIXEL_FORMAT_XRGB8888);
    assert_not_null(s_small);
    assert_eq(1, (long)gui_surface_refcount(s_small));
    assert_eq(64, (long)gui_surface_get_width(s_small));
    assert_eq(64, (long)gui_surface_get_height(s_small));
    assert_eq(64, (long)gui_surface_get_stride_px(s_small));
    assert_eq(GUI_PIXEL_FORMAT_XRGB8888, gui_surface_get_format(s_small));
    assert_not_null(gui_surface_pixels(s_small));
    assert_eq(0, (long)gui_surface_pixels(s_small)[0]); /* 创建时清零 */

    gui_resource_stats_t rs;
    assert_eq(0, gui_platform_get_resource_stats(p, &rs));
    assert_eq(1, (long)rs.live_surfaces);
    assert_eq((long)(64u * 64u * 4u), (long)rs.surface_pool_bytes);
    assert_eq(0, (long)rs.surface_mmap_bytes);
    assert_eq((long)GUI_SURFACE_BUDGET_BYTES, (long)rs.surface_budget_bytes);

    /* 大表面（> 64 KiB）走匿名 mmap */
    gui_surface_t *s_large = gui_surface_create(p, 256, 256, GUI_PIXEL_FORMAT_ARGB8888);
    assert_not_null(s_large);
    assert_eq(0, gui_platform_get_resource_stats(p, &rs));
    assert_eq(2, (long)rs.live_surfaces);
    assert_eq((long)(256u * 256u * 4u), (long)rs.surface_mmap_bytes);

    /* ref / unref 计数与 UINT32_MAX 溢出保护 */
    assert_true(gui_surface_ref(s_small) == s_small);
    assert_eq(2, (long)gui_surface_refcount(s_small));
    s_small->refcount = UINT32_MAX;
    errno = 0;
    assert_null(gui_surface_ref(s_small));
    assert_eq(EOVERFLOW, errno);
    s_small->refcount = 2u;
    gui_surface_unref(s_small);
    assert_eq(1, (long)gui_surface_refcount(s_small));

    /* 图层绑定表面时的引用计数增减与同表面幂等 */
    gui_layer_t *layer = gui_layer_create(p, 10, 10, 1);
    assert_not_null(layer);
    assert_eq(1, (long)gui_layer_refcount(layer));
    assert_eq(0, gui_layer_set_surface(layer, s_small));
    assert_eq(2, (long)gui_surface_refcount(s_small));
    assert_true(gui_layer_get_surface(layer) == s_small);

    /* 同表面重复 set 幂等，不重复 ref */
    assert_eq(0, gui_layer_set_surface(layer, s_small));
    assert_eq(2, (long)gui_surface_refcount(s_small));

    /* 切换表面：先 ref 新，再 unref 旧 */
    assert_eq(0, gui_layer_set_surface(layer, s_large));
    assert_eq(1, (long)gui_surface_refcount(s_small));
    assert_eq(2, (long)gui_surface_refcount(s_large));

    /* 预算上限测试（16 MiB）：超过直接 ENOMEM 且不破坏已有表面 */
    gui_surface_t *s_huge1 = gui_surface_create(p, 2048, 2048, GUI_PIXEL_FORMAT_XRGB8888); /* 16 MiB，但已有 s_small + s_large -> 超限 */
    assert_null(s_huge1);
    assert_eq(ENOMEM, errno);

    /* 图层数上限（32）：再建 31 个后第 33 个返回 ENOSPC */
    gui_layer_t *extra_layers[GUI_LAYER_MAX];
    for (uint32_t i = 0; i < GUI_LAYER_MAX - 1u; i++) {
        extra_layers[i] = gui_layer_create(p, 0, 0, (int32_t)i);
        assert_not_null(extra_layers[i]);
    }
    errno = 0;
    assert_null(gui_layer_create(p, 0, 0, 99));
    assert_eq(ENOSPC, errno);

    for (uint32_t i = 0; i < GUI_LAYER_MAX - 1u; i++) {
        gui_layer_unref(extra_layers[i]);
    }
    gui_layer_unref(layer);
    gui_surface_unref(s_small);
    gui_surface_unref(s_large);

    assert_eq(0, gui_platform_get_resource_stats(p, &rs));
    assert_eq(0, (long)rs.live_surfaces);
    assert_eq(0, (long)rs.live_layers);
    assert_eq(0, (long)rs.attached_layers);
    assert_eq(0, (long)rs.surface_bytes);

    gui_platform_destroy(p);
    assert_eq((long)g_gui_test_counts.mmap, (long)g_gui_test_counts.munmap);
}

/* 4. 平台先于 surface / layer 销毁：pool 迁出 mmap、迁出失败清零、layer 返回 ESTALE */
TEST_FUNC(test_lifecycle_platform_destroy_before_resources)
{
    gui_test_reset();
    gui_platform_t *p = make_offscreen(128, 128);
    assert_not_null(p);

    gui_surface_t *s_pool = gui_surface_create(p, 32, 32, GUI_PIXEL_FORMAT_XRGB8888);
    gui_surface_t *s_pool_fail = gui_surface_create(p, 16, 16, GUI_PIXEL_FORMAT_XRGB8888);
    gui_surface_t *s_mmap = gui_surface_create(p, 200, 200, GUI_PIXEL_FORMAT_XRGB8888);
    gui_layer_t *layer = gui_layer_create(p, 0, 0, 5);
    assert_not_null(s_pool);
    assert_not_null(s_pool_fail);
    assert_not_null(s_mmap);
    assert_not_null(layer);

    gui_surface_pixels(s_pool)[0] = 0xFF112233u;
    gui_surface_pixels(s_pool)[1023] = 0xFF445566u;
    gui_surface_pixels(s_mmap)[0] = 0xFF778899u;
    assert_eq(0, gui_layer_set_surface(layer, s_pool));

    /* 链表头插入顺序：s_mmap -> s_pool_fail -> s_pool。
     * s_mmap 无需迁出；第 1 次迁出 mmap 给 s_pool_fail，故意注入失败；
     * 第 2 次迁出 mmap 给 s_pool，成功并保留像素数据。 */
    g_gui_test_fail_mmap_n = 1;
    gui_platform_destroy(p);

    /* 已解绑图层变更应返回 ESTALE */
    errno = 0;
    assert_eq(-1, gui_layer_set_pos(layer, 5, 5));
    assert_eq(ESTALE, errno);
    assert_eq(-1, gui_layer_set_visible(layer, false));
    assert_eq(ESTALE, errno);

    /* 迁出失败的 pool 表面已安全清零，绝无悬空指针 */
    assert_null(gui_surface_pixels(s_pool_fail));
    assert_eq(0, (long)gui_surface_get_width(s_pool_fail));

    /* 迁出成功的 pool 表面像素完整可读 */
    assert_not_null(gui_surface_pixels(s_pool));
    assert_eq(0xFF112233u, (long)gui_surface_pixels(s_pool)[0]);
    assert_eq(0xFF445566u, (long)gui_surface_pixels(s_pool)[1023]);
    assert_eq(0xFF778899u, (long)gui_surface_pixels(s_mmap)[0]);

    /* 延迟释放：无 UAF 且 mmap == munmap 精确平衡 */
    gui_layer_unref(layer);
    gui_surface_unref(s_pool);
    gui_surface_unref(s_pool_fail);
    gui_surface_unref(s_mmap);

    /* 注意：g_gui_test_counts.mmap 含 1 次故意失败返回 MAP_FAILED 的调用（未配对 munmap） */
    assert_eq((long)(g_gui_test_counts.mmap - 1u), (long)g_gui_test_counts.munmap);
}

/* 5. 离屏模式图层合成像素级验证：z_order < 0 在控件下，z_order >= 0 在控件上，opacity / ARGB / visible */
TEST_FUNC(test_lifecycle_layer_compositing_pixels)
{
    gui_test_reset();
    gui_platform_t *p = make_offscreen(64, 64);
    assert_not_null(p);

    /* 背景层（z=-1）：纯红 0xFFFF0000 覆盖 [0..64, 0..64) */
    gui_surface_t *s_bg = gui_surface_create(p, 64, 64, GUI_PIXEL_FORMAT_XRGB8888);
    assert_not_null(s_bg);
    uint32_t *bg_px = gui_surface_pixels(s_bg);
    for (uint32_t i = 0; i < 64u * 64u; i++) {
        bg_px[i] = 0xFFFF0000u;
    }
    gui_layer_t *l_bg = gui_layer_create(p, 0, 0, -1);
    assert_not_null(l_bg);
    assert_eq(0, gui_layer_set_surface(l_bg, s_bg));

    /* 前景层（z=+2）：16x16 ARGB8888 纯蓝 50% alpha（0x800000FF）在 (10, 10) */
    gui_surface_t *s_fg = gui_surface_create(p, 16, 16, GUI_PIXEL_FORMAT_ARGB8888);
    assert_not_null(s_fg);
    uint32_t *fg_px = gui_surface_pixels(s_fg);
    for (uint32_t i = 0; i < 16u * 16u; i++) {
        fg_px[i] = 0x800000FFu;
    }
    gui_layer_t *l_fg = gui_layer_create(p, 10, 10, 2);
    assert_not_null(l_fg);
    assert_eq(0, gui_layer_set_surface(l_fg, s_fg));

    uint32_t delay = 0;
    assert_eq(GUI_STATUS_OK, gui_platform_step(p, &delay));

    /* (2, 2) 仅被背景层覆盖：纯红 0xFFFF0000 */
    uint32_t p_bg = p->shadow_canvas[2u * 64u + 2u];
    assert_eq((long)0xFFFF0000u, (long)p_bg);

    /* (12, 12) 被纯红背景 + 50% 蓝前景叠加：R ≈ 127, G == 0, B ≈ 128 */
    uint32_t p_mix = p->shadow_canvas[12u * 64u + 12u];
    uint32_t r = (p_mix >> 16) & 0xFFu;
    uint32_t g = (p_mix >> 8) & 0xFFu;
    uint32_t b = p_mix & 0xFFu;
    assert_true(r >= 120u && r <= 135u);
    assert_eq(0, (long)g);
    assert_true(b >= 120u && b <= 135u);

    /* 隐藏前景层后，(12, 12) 恢复纯红 */
    assert_eq(0, gui_layer_set_visible(l_fg, false));
    assert_eq(GUI_STATUS_OK, gui_platform_step(p, &delay));
    assert_eq((long)0xFFFF0000u, (long)p->shadow_canvas[12u * 64u + 12u]);

    gui_layer_unref(l_fg);
    gui_layer_unref(l_bg);
    gui_surface_unref(s_fg);
    gui_surface_unref(s_bg);
    gui_platform_destroy(p);
    assert_eq((long)g_gui_test_counts.mmap, (long)g_gui_test_counts.munmap);
}

/* 6. 低内存故障注入（mmap / calloc 失败）完整回滚 */
TEST_FUNC(test_lifecycle_low_memory_fault_injection)
{
    /* 逐次注入第 1、2、3 次 mmap 失败，覆盖 draw_buf / shadow_canvas / pool */
    for (int fail_n = 1; fail_n <= 3; fail_n++) {
        gui_test_reset();
        g_gui_test_fail_mmap_n = fail_n;
        gui_platform_t *p = make_offscreen(160, 120);
        assert_null(p);
        /* 失败那次 mmap 返回 MAP_FAILED 不配对 munmap，其余所有已成功 mmap 必须全部回滚 */
        assert_eq((long)(g_gui_test_counts.mmap - 1u), (long)g_gui_test_counts.munmap);
    }

    /* calloc 失败注入：平台创建与表面/图层创建均优雅失败 */
    gui_test_reset();
    g_gui_test_fail_calloc = true;
    assert_null(make_offscreen(160, 120));
    assert_eq(0, (long)g_gui_test_counts.mmap);

    g_gui_test_fail_calloc = false;
    gui_platform_t *p = make_offscreen(160, 120);
    assert_not_null(p);

    /* 表面大缓冲 mmap 失败回滚 */
    uint32_t mmap_before = g_gui_test_counts.mmap;
    g_gui_test_fail_mmap_n = 1;
    assert_null(gui_surface_create(p, 256, 256, GUI_PIXEL_FORMAT_XRGB8888));
    assert_eq((long)(mmap_before + 1u), (long)g_gui_test_counts.mmap);

    gui_resource_stats_t rs;
    assert_eq(0, gui_platform_get_resource_stats(p, &rs));
    assert_eq(0, (long)rs.live_surfaces);
    assert_eq(0, (long)rs.surface_bytes);

    gui_platform_destroy(p);
    assert_eq((long)(g_gui_test_counts.mmap - 1u), (long)g_gui_test_counts.munmap);
}

/* 7. 原生 1 MiB 内存池耗尽、小表面自动回退 mmap 及乱序释放合并恢复 */
TEST_FUNC(test_lifecycle_pool_exhaustion_and_coalescing_recovery)
{
    gui_test_reset();
    gui_platform_t *p = make_offscreen(160, 120);
    assert_not_null(p);

    gui_widget_t root = GUI_WIDGET_NONE;
    gui_widget_t lbl = GUI_WIDGET_NONE;
    assert_eq(0, gui_widget_create(p, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));
    assert_eq(0, gui_widget_create(p, root, GUI_WIDGET_LABEL, &lbl));
    assert_eq(0, gui_widget_set_text(p, lbl, "baseline"));

    /* 交替分配不同尺寸块填满原生内存池 */
    void *blocks[1024];
    size_t n_blocks = 0;
    size_t sizes[] = { 4096u, 1024u, 256u, 64u, 16u };
    for (size_t s = 0; s < sizeof(sizes) / sizeof(sizes[0]); s++) {
        while (n_blocks < 1024u) {
            void *ptr = gui_pool_alloc(p->pool, sizes[s]);
            if (!ptr) {
                break;
            }
            blocks[n_blocks++] = ptr;
        }
    }
    assert_true(n_blocks > 100u);

    /* 池已耗尽：gui_pool_alloc 与 gui_widget_set_text 优雅返回失败，原有文本完好 */
    assert_null(gui_pool_alloc(p->pool, 64u));
    assert_eq(-1, gui_widget_set_text(p, lbl, "this-longer-text-needs-pool-allocation-and-must-fail"));
    char cur[64];
    assert_eq(0, gui_widget_get_text(p, lbl, cur, sizeof(cur), NULL));
    assert_str_eq("baseline", cur);

    /* 池满时创建 <= 64 KiB 小表面应自动回退至匿名 mmap，并记入 surface_mmap_bytes */
    gui_surface_t *s_fb = gui_surface_create(p, 32, 32, GUI_PIXEL_FORMAT_XRGB8888);
    assert_not_null(s_fb);
    gui_resource_stats_t rs;
    assert_eq(0, gui_platform_get_resource_stats(p, &rs));
    assert_eq(0, (long)rs.surface_pool_bytes);
    assert_eq((long)(32u * 32u * 4u), (long)rs.surface_mmap_bytes);
    gui_surface_unref(s_fb);

    /* 乱序（先奇数下标再偶数下标）释放全部占位块，验证边界标记双向合并 */
    for (size_t i = 1; i < n_blocks; i += 2) {
        gui_pool_free(p->pool, blocks[i]);
    }
    for (size_t i = 0; i < n_blocks; i += 2) {
        gui_pool_free(p->pool, blocks[i]);
    }

    /* 释放后应合并为大块，可再次分配 512 KiB 连续块且文本更新恢复正常 */
    void *big = gui_pool_alloc(p->pool, 512u * 1024u);
    assert_not_null(big);
    gui_pool_free(p->pool, big);

    assert_eq(0, gui_widget_set_text(p, lbl, "recovered-after-coalesce"));
    assert_eq(0, gui_widget_get_text(p, lbl, cur, sizeof(cur), NULL));
    assert_str_eq("recovered-after-coalesce", cur);

    assert_eq(0, gui_widget_destroy(p, root));
    gui_pool_stats_t ps;
    gui_pool_get_stats(p->pool, &ps);
    assert_eq(0, (long)ps.used);

    gui_platform_destroy(p);
    assert_eq((long)g_gui_test_counts.mmap, (long)g_gui_test_counts.munmap);
}

HOST_CASE(gui_lifecycle, test_lifecycle_platform_churn_50_rounds, NULL, test_lifecycle_platform_churn_50_rounds, NULL);
HOST_CASE(gui_lifecycle, test_lifecycle_widget_churn_500_rounds, NULL, test_lifecycle_widget_churn_500_rounds, NULL);
HOST_CASE(gui_lifecycle, test_lifecycle_surface_layer_refcount_and_budget, NULL, test_lifecycle_surface_layer_refcount_and_budget, NULL);
HOST_CASE(gui_lifecycle, test_lifecycle_platform_destroy_before_resources, NULL, test_lifecycle_platform_destroy_before_resources, NULL);
HOST_CASE(gui_lifecycle, test_lifecycle_layer_compositing_pixels, NULL, test_lifecycle_layer_compositing_pixels, NULL);
HOST_CASE(gui_lifecycle, test_lifecycle_low_memory_fault_injection, NULL, test_lifecycle_low_memory_fault_injection, NULL);
HOST_CASE(gui_lifecycle, test_lifecycle_pool_exhaustion_and_coalescing_recovery, NULL, test_lifecycle_pool_exhaustion_and_coalescing_recovery, NULL);

/* ======================================================================
 * Folded from hosttests/cases/test_gui_timing.c
 * ====================================================================== */

/*
 * test_gui_timing.c — WB-4 统一帧耗时统计、阶段拆解、滑窗百分位与跨分辨率隔离测试
 */

#include "test_framework.h"

#include <errno.h>
#include <stdint.h>
#include <string.h>

#include <gui/gui.h>
#include <gui/gui_timing.h>

#include "gui_platform_private.h"
#include "gui_test_runtime.h"

static gui_platform_t *timing_make_offscreen(uint32_t w, uint32_t h)
{
    gui_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.mode = GUI_MODE_OFFSCREEN;
    cfg.width = w;
    cfg.height = h;
    cfg.buffer_lines = 64;
    return gui_platform_create(&cfg);
}

static gui_platform_t *timing_make_onscreen(uint32_t w, uint32_t h)
{
    g_gui_test_fb_info.width = w;
    g_gui_test_fb_info.height = h;
    g_gui_test_fb_info.stride = w * 4u;
    g_gui_test_fb_info.bpp = 32;
    g_gui_test_fb_info.format = FB_FORMAT_RGB32;

    gui_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.mode = GUI_MODE_ONSCREEN;
    cfg.width = 0;
    cfg.height = 0;
    cfg.buffer_lines = 64;
    return gui_platform_create(&cfg);
}

/* 1. NULL / 错误参数防御 */
TEST_FUNC(test_timing_null_guards)
{
    gui_test_reset();
    gui_timing_summary_t s;
    memset(&s, 0xA5, sizeof(s));

    errno = 0;
    assert_eq(-1, gui_platform_get_frame_timing(NULL, &s));
    assert_eq(EINVAL, errno);
    assert_eq(0, (long)s.frames_total);
    assert_eq(0, (long)s.width);
    assert_eq(0, (long)s.window_capacity);

    gui_platform_t *p = timing_make_offscreen(320, 240);
    assert_not_null(p);

    errno = 0;
    assert_eq(-1, gui_platform_get_frame_timing(p, NULL));
    assert_eq(EINVAL, errno);

    errno = 0;
    assert_eq(-1, gui_platform_reset_frame_timing(NULL));
    assert_eq(EINVAL, errno);

    gui_platform_destroy(p);
}

/* 2. 空闲步进与 EAGAIN 退避期内步进不污染帧统计 */
TEST_FUNC(test_timing_idle_and_eagain_backoff_ignored)
{
    gui_test_reset();
    gui_platform_t *p = timing_make_onscreen(320, 240);
    assert_not_null(p);

    gui_timing_summary_t s;
    assert_eq(0, gui_platform_get_frame_timing(p, &s));
    assert_eq(320, (long)s.width);
    assert_eq(240, (long)s.height);
    assert_eq((long)GUI_TIMING_WINDOW_CAPACITY, (long)s.window_capacity);
    assert_eq(0, (long)s.frames_total);
    assert_eq(0, (long)s.window_samples);

    /* 先跑一帧完成初始渲染+提交 */
    uint32_t delay = 0;
    assert_eq(GUI_STATUS_OK, gui_platform_step(p, &delay));
    assert_eq(0, gui_platform_get_frame_timing(p, &s));
    assert_eq(1, (long)s.frames_total);

    /* 连续 10 次无脏区空闲步进：frames_total 绝不增长 */
    for (int i = 0; i < 10; i++) {
        gui_test_advance_now_ns(1000000ULL);
        assert_eq(GUI_STATUS_OK, gui_platform_step(p, &delay));
    }
    assert_eq(0, gui_platform_get_frame_timing(p, &s));
    assert_eq(1, (long)s.frames_total);

    /* 触发一次 EAGAIN present：记录 1 帧 present_retried=1 样本，并进入退避期 */
    gui_widget_t box = GUI_WIDGET_NONE;
    assert_eq(0, gui_widget_create(p, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &box));
    assert_true(gui_widget_is_valid(p, box));
    g_gui_test_fail_present_errno = EAGAIN;
    g_gui_test_present_blocking_ns = 50000ULL;
    assert_eq(GUI_STATUS_EAGAIN, gui_platform_step(p, &delay));
    assert_eq(0, gui_platform_get_frame_timing(p, &s));
    assert_eq(2, (long)s.frames_total);
    assert_eq(1, (long)s.last.present_retried);
    assert_eq(50000, (long)s.last.present_ns);

    /* 退避期内（仅前进 1ms < GFX_CLIENT_RETRY_MS）连续步进：不增加帧样本 */
    for (int i = 0; i < 5; i++) {
        gui_test_advance_now_ns(1000000ULL);
        assert_eq(GUI_STATUS_EAGAIN, gui_platform_step(p, &delay));
    }
    assert_eq(0, gui_platform_get_frame_timing(p, &s));
    assert_eq(2, (long)s.frames_total);

    /* 退避期结束后恢复成功 present */
    g_gui_test_fail_present_errno = 0;
    g_gui_test_present_blocking_ns = 80000ULL;
    gui_test_advance_now(300);
    assert_eq(GUI_STATUS_OK, gui_platform_step(p, &delay));
    assert_eq(0, gui_platform_get_frame_timing(p, &s));
    assert_eq(3, (long)s.frames_total);
    assert_eq(0, (long)s.last.present_retried);
    assert_eq(80000, (long)s.last.present_ns);

    gui_platform_destroy(p);
}

/* 3. 离屏与屏幕模式阶段耗时与 upload_bytes 核验 */
TEST_FUNC(test_timing_stage_breakdown_offscreen_and_onscreen)
{
    /* 离屏模式：layout + draw > 0，blit == 0，present == 0 */
    gui_test_reset();
    gui_platform_t *off = timing_make_offscreen(160, 120);
    assert_not_null(off);

    gui_widget_t root = GUI_WIDGET_NONE;
    gui_widget_t lbl = GUI_WIDGET_NONE;
    assert_eq(0, gui_widget_create(off, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root));
    assert_eq(0, gui_widget_create(off, root, GUI_WIDGET_LABEL, &lbl));
    assert_true(gui_widget_is_valid(off, lbl));
    assert_eq(0, gui_widget_set_text(off, lbl, "timing"));

    g_gui_test_clock_auto_step_ns = 10000ULL; /* 每次 clock_gettime 前进 10us */
    uint32_t delay = 0;
    assert_eq(GUI_STATUS_OK, gui_platform_step(off, &delay));

    gui_timing_summary_t s;
    assert_eq(0, gui_platform_get_frame_timing(off, &s));
    assert_eq(1, (long)s.frames_total);
    assert_eq(1, (long)s.last.frame_seq);
    assert_eq(160, (long)s.last.width);
    assert_eq(120, (long)s.last.height);
    assert_true(s.last.layout_ns >= 10000ULL);
    assert_true(s.last.draw_ns >= 10000ULL);
    assert_eq(0, (long)s.last.blit_ns);
    assert_eq(0, (long)s.last.present_ns);
    assert_eq((long)(s.last.layout_ns + s.last.draw_ns), (long)s.last.total_ns);
    assert_eq((long)(160u * 120u * 4u), (long)s.last.upload_bytes);
    assert_eq(1, (long)s.last.full_frame);
    assert_eq(1, (long)s.last.dirty_rects);
    gui_platform_destroy(off);

    /* 屏幕模式：layout + draw + blit + present 全阶段非零 */
    gui_test_reset();
    gui_platform_t *on = timing_make_onscreen(200, 128);
    assert_not_null(on);

    g_gui_test_clock_auto_step_ns = 5000ULL;
    g_gui_test_present_blocking_ns = 25000ULL;
    assert_eq(GUI_STATUS_OK, gui_platform_step(on, &delay));

    assert_eq(0, gui_platform_get_frame_timing(on, &s));
    assert_eq(1, (long)s.frames_total);
    assert_true(s.last.draw_ns > 0ULL);
    assert_true(s.last.blit_ns > 0ULL);
    assert_true(s.last.present_ns >= 25000ULL);
    assert_eq((long)(s.last.layout_ns + s.last.draw_ns + s.last.blit_ns + s.last.present_ns),
              (long)s.last.total_ns);
    assert_eq((long)(200u * 128u * 4u), (long)s.last.upload_bytes);
    assert_eq((long)(200u * 128u * 4u), (long)s.total_upload_bytes);
    gui_platform_destroy(on);
}

/* 4. 滑动窗口满容回绕（160 帧 > 128）与最近秩 P50/P95/P99 精确验证 */
TEST_FUNC(test_timing_rolling_window_and_percentiles)
{
    gui_test_reset();
    gui_platform_t *p = timing_make_onscreen(128, 64);
    assert_not_null(p);

    /* 连续注入 160 帧：total_ns 分别为 1000, 2000, ..., 160000 ns */
    uint64_t expected_sum = 0;
    for (uint64_t i = 1; i <= 160ULL; i++) {
        gui_frame_sample_t sample;
        memset(&sample, 0, sizeof(sample));
        sample.layout_ns = i * 100ULL;
        sample.draw_ns = i * 300ULL;
        sample.blit_ns = i * 200ULL;
        sample.present_ns = i * 400ULL;
        sample.total_ns = i * 1000ULL;
        sample.upload_bytes = 128ULL * 64ULL * 4ULL;
        sample.dirty_rects = 1u;
        sample.full_frame = 1u;
        gui_timing_record(&p->timing, &sample);
        expected_sum += sample.total_ns;
    }

    gui_timing_summary_t s;
    assert_eq(0, gui_platform_get_frame_timing(p, &s));
    assert_eq(160, (long)s.frames_total);
    assert_eq((long)GUI_TIMING_WINDOW_CAPACITY, (long)s.window_samples);
    assert_eq(1000, (long)s.min_total_ns);
    assert_eq(160000, (long)s.max_total_ns);
    assert_eq((long)(expected_sum / 160ULL), (long)s.avg_total_ns);
    assert_eq(160, (long)s.last.frame_seq);
    assert_eq(160000, (long)s.last.total_ns);

    /* 滑动窗口内保留最近 128 帧：33..160（乘 1000 ns）
     * 最近秩索引（0-based）：
     *   P50: (128 * 50 + 99) / 100 - 1 = 63 -> (33 + 63) * 1000 = 96000
     *   P95: (128 * 95 + 99) / 100 - 1 = 121 -> (33 + 121) * 1000 = 154000
     *   P99: (128 * 99 + 99) / 100 - 1 = 126 -> (33 + 126) * 1000 = 159000
     */
    assert_eq(96000, (long)s.p50_total_ns);
    assert_eq(154000, (long)s.p95_total_ns);
    assert_eq(159000, (long)s.p99_total_ns);

    /* 5. reset 清空窗口与累计统计，保留当前分辨率 */
    assert_eq(0, gui_platform_reset_frame_timing(p));
    assert_eq(0, gui_platform_get_frame_timing(p, &s));
    assert_eq(128, (long)s.width);
    assert_eq(64, (long)s.height);
    assert_eq(0, (long)s.resolution_changes);
    assert_eq(0, (long)s.frames_total);
    assert_eq(0, (long)s.window_samples);
    assert_eq(0, (long)s.p50_total_ns);
    assert_eq(0, (long)s.last.frame_seq);

    gui_platform_destroy(p);
}

/* 6. 分辨率切换自动重置统计并递增 resolution_changes */
TEST_FUNC(test_timing_resolution_change_resets_window)
{
    gui_test_reset();
    gui_platform_t *p = timing_make_offscreen(640, 480);
    assert_not_null(p);

    uint32_t delay = 0;
    g_gui_test_clock_auto_step_ns = 2000ULL;
    assert_eq(GUI_STATUS_OK, gui_platform_step(p, &delay));

    gui_timing_summary_t s;
    assert_eq(0, gui_platform_get_frame_timing(p, &s));
    assert_eq(640, (long)s.width);
    assert_eq(480, (long)s.height);
    assert_eq(1, (long)s.frames_total);
    assert_eq(0, (long)s.resolution_changes);

    /* 同分辨率调用不重置也不递增 */
    gui_timing_on_resize(&p->timing, 640, 480);
    assert_eq(0, gui_platform_get_frame_timing(p, &s));
    assert_eq(1, (long)s.frames_total);
    assert_eq(0, (long)s.resolution_changes);

    /* 切换至 1024x768：清空旧分辨率样本并递增 resolution_changes */
    gui_timing_on_resize(&p->timing, 1024, 768);
    assert_eq(0, gui_platform_get_frame_timing(p, &s));
    assert_eq(1024, (long)s.width);
    assert_eq(768, (long)s.height);
    assert_eq(0, (long)s.frames_total);
    assert_eq(0, (long)s.window_samples);
    assert_eq(0, (long)s.min_total_ns);
    assert_eq(0, (long)s.max_total_ns);
    assert_eq(1, (long)s.resolution_changes);

    /* 再次 reset 保留 resolution_changes == 1 */
    assert_eq(0, gui_platform_reset_frame_timing(p));
    assert_eq(0, gui_platform_get_frame_timing(p, &s));
    assert_eq(1024, (long)s.width);
    assert_eq(768, (long)s.height);
    assert_eq(1, (long)s.resolution_changes);

    gui_platform_destroy(p);
}

HOST_CASE(gui_timing, test_timing_null_guards, NULL, test_timing_null_guards, NULL);
HOST_CASE(gui_timing, test_timing_idle_and_eagain_backoff_ignored, NULL, test_timing_idle_and_eagain_backoff_ignored, NULL);
HOST_CASE(gui_timing, test_timing_stage_breakdown_offscreen_and_onscreen, NULL, test_timing_stage_breakdown_offscreen_and_onscreen, NULL);
HOST_CASE(gui_timing, test_timing_rolling_window_and_percentiles, NULL, test_timing_rolling_window_and_percentiles, NULL);
HOST_CASE(gui_timing, test_timing_resolution_change_resets_window, NULL, test_timing_resolution_change_resets_window, NULL);


HOST_CASE_MAIN(HOSTTEST_SUITE_ID)