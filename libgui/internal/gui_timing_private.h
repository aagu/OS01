#ifndef _GUI_TIMING_PRIVATE_H
#define _GUI_TIMING_PRIVATE_H

#include <stdbool.h>
#include <stdint.h>
#include <gui/gui_timing.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 平台内嵌的帧时序状态（零堆分配，约 1.2 KiB） */
typedef struct {
    uint32_t width;
    uint32_t height;
    uint32_t resolution_changes;
    uint32_t window_head;
    uint32_t window_count;
    uint32_t reserved;
    uint64_t frames_total;
    uint64_t min_total_ns;
    uint64_t max_total_ns;
    uint64_t sum_total_ns;
    uint64_t sum_layout_ns;
    uint64_t sum_draw_ns;
    uint64_t sum_blit_ns;
    uint64_t sum_present_ns;
    uint64_t total_upload_bytes;
    gui_frame_sample_t last;
    uint64_t samples_total_ns[GUI_TIMING_WINDOW_CAPACITY];
} gui_timing_state_t;

/* 单步内暂存的渲染阶段耗时（由 gui_render_frame 写入，platform_step_body 汇总提交） */
typedef struct {
    bool     rendered;
    uint8_t  full_frame;
    uint8_t  reserved[2];
    uint32_t dirty_rects;
    uint64_t layout_ns;
    uint64_t draw_ns;
    uint64_t blit_ns;
    uint64_t upload_bytes;
} gui_step_timing_scratch_t;

void gui_timing_init(gui_timing_state_t *st, uint32_t width, uint32_t height);
void gui_timing_on_resize(gui_timing_state_t *st, uint32_t width, uint32_t height);
void gui_timing_reset(gui_timing_state_t *st);
void gui_timing_record(gui_timing_state_t *st, const gui_frame_sample_t *sample);
void gui_timing_summarize(const gui_timing_state_t *st, gui_timing_summary_t *out);

static inline uint64_t gui_timing_delta_ns(uint64_t start_ns, uint64_t end_ns)
{
    return (end_ns >= start_ns) ? (end_ns - start_ns) : 0ULL;
}

static inline uint64_t gui_timing_sat_add(uint64_t a, uint64_t b)
{
    return (UINT64_MAX - a < b) ? UINT64_MAX : (a + b);
}

#ifdef __cplusplus
}
#endif

#endif /* _GUI_TIMING_PRIVATE_H */
