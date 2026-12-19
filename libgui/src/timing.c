#include "gui_timing_private.h"
#include "gui_platform_private.h"

#include <errno.h>
#include <string.h>

static void timing_clear_samples(gui_timing_state_t *st)
{
    st->window_head = 0;
    st->window_count = 0;
    st->frames_total = 0;
    st->min_total_ns = 0;
    st->max_total_ns = 0;
    st->sum_total_ns = 0;
    st->sum_layout_ns = 0;
    st->sum_draw_ns = 0;
    st->sum_blit_ns = 0;
    st->sum_present_ns = 0;
    st->total_upload_bytes = 0;
    memset(&st->last, 0, sizeof(st->last));
    memset(st->samples_total_ns, 0, sizeof(st->samples_total_ns));
}

void gui_timing_init(gui_timing_state_t *st, uint32_t width, uint32_t height)
{
    if (!st) {
        return;
    }
    memset(st, 0, sizeof(*st));
    st->width = width;
    st->height = height;
}

void gui_timing_on_resize(gui_timing_state_t *st, uint32_t width, uint32_t height)
{
    if (!st) {
        return;
    }
    if (st->width == width && st->height == height) {
        return;
    }
    timing_clear_samples(st);
    st->width = width;
    st->height = height;
    if (st->resolution_changes < UINT32_MAX) {
        st->resolution_changes++;
    }
}

void gui_timing_reset(gui_timing_state_t *st)
{
    if (!st) {
        return;
    }
    timing_clear_samples(st);
}

void gui_timing_record(gui_timing_state_t *st, const gui_frame_sample_t *sample)
{
    if (!st || !sample) {
        return;
    }

    st->frames_total++;

    gui_frame_sample_t recorded = *sample;
    recorded.frame_seq = st->frames_total;
    recorded.width = st->width;
    recorded.height = st->height;
    st->last = recorded;

    uint64_t total = recorded.total_ns;
    if (st->frames_total == 1ULL) {
        st->min_total_ns = total;
        st->max_total_ns = total;
    } else {
        if (total < st->min_total_ns) {
            st->min_total_ns = total;
        }
        if (total > st->max_total_ns) {
            st->max_total_ns = total;
        }
    }

    st->sum_total_ns = gui_timing_sat_add(st->sum_total_ns, total);
    st->sum_layout_ns = gui_timing_sat_add(st->sum_layout_ns, recorded.layout_ns);
    st->sum_draw_ns = gui_timing_sat_add(st->sum_draw_ns, recorded.draw_ns);
    st->sum_blit_ns = gui_timing_sat_add(st->sum_blit_ns, recorded.blit_ns);
    st->sum_present_ns = gui_timing_sat_add(st->sum_present_ns, recorded.present_ns);
    st->total_upload_bytes = gui_timing_sat_add(st->total_upload_bytes, recorded.upload_bytes);

    st->samples_total_ns[st->window_head] = total;
    st->window_head = (st->window_head + 1u) % GUI_TIMING_WINDOW_CAPACITY;
    if (st->window_count < GUI_TIMING_WINDOW_CAPACITY) {
        st->window_count++;
    }
}

static uint64_t percentile_nearest_rank(const uint64_t *sorted, uint32_t n, uint32_t pct)
{
    if (!sorted || n == 0u) {
        return 0ULL;
    }
    uint32_t rank = (n * pct + 99u) / 100u;
    uint32_t idx = (rank > 0u) ? (rank - 1u) : 0u;
    if (idx >= n) {
        idx = n - 1u;
    }
    return sorted[idx];
}

void gui_timing_summarize(const gui_timing_state_t *st, gui_timing_summary_t *out)
{
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (!st) {
        return;
    }

    out->width = st->width;
    out->height = st->height;
    out->resolution_changes = st->resolution_changes;
    out->window_samples = st->window_count;
    out->window_capacity = GUI_TIMING_WINDOW_CAPACITY;
    out->frames_total = st->frames_total;
    out->min_total_ns = st->min_total_ns;
    out->max_total_ns = st->max_total_ns;
    out->total_upload_bytes = st->total_upload_bytes;
    out->last = st->last;

    if (st->frames_total > 0ULL) {
        out->avg_total_ns = st->sum_total_ns / st->frames_total;
        out->avg_layout_ns = st->sum_layout_ns / st->frames_total;
        out->avg_draw_ns = st->sum_draw_ns / st->frames_total;
        out->avg_blit_ns = st->sum_blit_ns / st->frames_total;
        out->avg_present_ns = st->sum_present_ns / st->frames_total;
    }

    if (st->window_count > 0u) {
        uint64_t sorted[GUI_TIMING_WINDOW_CAPACITY];
        uint32_t n = st->window_count;
        if (n > GUI_TIMING_WINDOW_CAPACITY) {
            n = GUI_TIMING_WINDOW_CAPACITY;
        }
        memcpy(sorted, st->samples_total_ns, n * sizeof(uint64_t));
        for (uint32_t i = 1u; i < n; i++) {
            uint64_t key = sorted[i];
            uint32_t j = i;
            while (j > 0u && sorted[j - 1u] > key) {
                sorted[j] = sorted[j - 1u];
                j--;
            }
            sorted[j] = key;
        }
        out->p50_total_ns = percentile_nearest_rank(sorted, n, 50u);
        out->p95_total_ns = percentile_nearest_rank(sorted, n, 95u);
        out->p99_total_ns = percentile_nearest_rank(sorted, n, 99u);
    }
}

int gui_platform_get_frame_timing(const gui_platform_t *platform,
                                  gui_timing_summary_t *out)
{
    if (!out) {
        errno = EINVAL;
        return -1;
    }
    if (!platform) {
        memset(out, 0, sizeof(*out));
        errno = EINVAL;
        return -1;
    }
    gui_timing_summarize(&platform->timing, out);
    return 0;
}

int gui_platform_reset_frame_timing(gui_platform_t *platform)
{
    if (!platform) {
        errno = EINVAL;
        return -1;
    }
    gui_timing_reset(&platform->timing);
    return 0;
}
