#ifndef MONITOR_WM_FMT_H
#define MONITOR_WM_FMT_H

#include <stddef.h>
#include <stdint.h>
#include <monitor/model.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MONITOR_WM_MAX_CPU_LABELS 16u
#define MONITOR_WM_MAX_PROC_ROWS  12u

void monitor_wm_fmt_cpu_summary(const struct monitor_model *m, char *out, size_t cap);
void monitor_wm_fmt_mem_summary(const struct monitor_model *m, char *out, size_t cap);
void monitor_wm_fmt_thermal_summary(const struct monitor_model *m, char *out, size_t cap);
void monitor_wm_fmt_cpu_row(const struct monitor_cpu_row *row, char *out, size_t cap);
void monitor_wm_fmt_cpu_overflow(uint32_t ncpu, char *out, size_t cap);
void monitor_wm_fmt_proc_row(const struct monitor_process_row *row, char *out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* MONITOR_WM_FMT_H */
