#ifndef _GUI_TIMING_H
#define _GUI_TIMING_H

#include <stdint.h>
#include <gui/gui_platform.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 滑动窗口容量：保留最近 128 帧总耗时用于 P50/P95/P99 计算 */
#define GUI_TIMING_WINDOW_CAPACITY 128u

/* 单帧阶段耗时与上传字节样本（纯整数、纳秒精度） */
typedef struct {
    uint64_t frame_seq;       /* 当前分辨率下 1-based 单调帧序号 */
    uint32_t width;           /* 本帧视口宽 */
    uint32_t height;          /* 本帧视口高 */
    uint64_t layout_ns;       /* 布局更新耗时（ns） */
    uint64_t draw_ns;         /* 控件树/图层/光标软件光栅化耗时（ns） */
    uint64_t blit_ns;         /* 条带 gfx_sprite_blit 或 WM SHM 拷贝耗时（ns） */
    uint64_t present_ns;      /* gfx_present* / wm_surface_commit 提交耗时（ns） */
    uint64_t total_ns;        /* 本帧各阶段测量总耗时（ns） */
    uint64_t upload_bytes;    /* 本帧上传/拷贝像素字节数 */
    uint32_t dirty_rects;     /* 本帧渲染/提交脏矩形数（全屏重绘为 1） */
    uint8_t  full_frame;      /* 1 = 全屏重绘/提交，0 = 局部脏矩形 */
    uint8_t  present_retried; /* 1 = 本步 present 返回 EAGAIN 进入重试 */
    uint8_t  reserved[2];
} gui_frame_sample_t;

/* 平台级统一帧耗时分布摘要（跨分辨率切换时自动隔离重置） */
typedef struct {
    uint32_t width;              /* 当前统计绑定的分辨率宽 */
    uint32_t height;             /* 当前统计绑定的分辨率高 */
    uint32_t resolution_changes; /* 平台创建以来发生的分辨率切换次数 */
    uint32_t window_samples;     /* 滑动窗口内有效样本数（0..GUI_TIMING_WINDOW_CAPACITY） */
    uint32_t window_capacity;    /* 固定为 GUI_TIMING_WINDOW_CAPACITY（128） */
    uint32_t reserved;
    uint64_t frames_total;       /* 当前分辨率下累计已记录帧数（自创建/重置/切换起） */
    uint64_t min_total_ns;       /* 当前分辨率历史最小 total_ns（无样本为 0） */
    uint64_t max_total_ns;       /* 当前分辨率历史最大 total_ns（无样本为 0） */
    uint64_t avg_total_ns;       /* 当前分辨率累计均值 sum_total_ns / frames_total */
    uint64_t p50_total_ns;       /* 滑动窗口内 total_ns P50（最近秩整数算法） */
    uint64_t p95_total_ns;       /* 滑动窗口内 total_ns P95 */
    uint64_t p99_total_ns;       /* 滑动窗口内 total_ns P99 */
    uint64_t avg_layout_ns;      /* 当前分辨率累计 layout 均值 */
    uint64_t avg_draw_ns;        /* 当前分辨率累计 draw 均值 */
    uint64_t avg_blit_ns;        /* 当前分辨率累计 blit 均值 */
    uint64_t avg_present_ns;     /* 当前分辨率累计 present 均值 */
    uint64_t total_upload_bytes; /* 当前分辨率累计上传字节数 */
    gui_frame_sample_t last;     /* 最近一帧原始样本（无样本则全零） */
} gui_timing_summary_t;

/* 查询平台当前帧耗时分布摘要（零堆分配、纯整数百分位计算） */
int gui_platform_get_frame_timing(const gui_platform_t *platform,
                                  gui_timing_summary_t *out);

/* 清空当前分辨率下的滑动窗口与累计统计（保留当前 width/height/resolution_changes） */
int gui_platform_reset_frame_timing(gui_platform_t *platform);

#ifdef __cplusplus
}
#endif

#endif /* _GUI_TIMING_H */
