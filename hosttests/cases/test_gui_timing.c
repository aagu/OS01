/* @os01-test
 * id: test_gui_timing
 * layer: host
 * subsystem: gui
 * timing: strict
 * tier: pr
 * scenarios: [gui.timing.distribution_and_resize]
 */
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

    gui_platform_t *p = make_offscreen(320, 240);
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
    gui_platform_t *p = make_onscreen(320, 240);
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
    gui_platform_t *off = make_offscreen(160, 120);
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
    gui_platform_t *on = make_onscreen(200, 128);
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
    gui_platform_t *p = make_onscreen(128, 64);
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
    gui_platform_t *p = make_offscreen(640, 480);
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