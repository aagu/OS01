#include "monitor_wm_fmt.h"

#include <stdio.h>
#include <string.h>

static void fmt_pct(const struct monitor_pct *p, char *out, size_t cap)
{
    if (!out || cap == 0u) return;
    if (!p || !p->valid) {
        snprintf(out, cap, "--");
        return;
    }
    uint32_t tenths = (p->percent_10000 + 5u) / 10u;
    snprintf(out, cap, "%u.%u%%", tenths / 10u, tenths % 10u);
}

static void fmt_rss(bool valid, uint64_t bytes, char *out, size_t cap)
{
    if (!out || cap == 0u) return;
    if (!valid) {
        snprintf(out, cap, "--");
        return;
    }
    uint64_t kib = bytes / 1024ULL;
    if (kib < 1024ULL) {
        snprintf(out, cap, "%lluK", (unsigned long long)kib);
    } else {
        uint64_t mib_tenths = (bytes * 10ULL) / (1024ULL * 1024ULL);
        snprintf(out, cap, "%llu.%lluM",
                 (unsigned long long)(mib_tenths / 10ULL),
                 (unsigned long long)(mib_tenths % 10ULL));
    }
}

static void fmt_khz_safe(uint32_t khz, char *out, size_t cap)
{
    if (monitor_fmt_khz(khz, out, cap) != 0)
        snprintf(out, cap, "--");
}

void monitor_wm_fmt_freq_summary(const struct monitor_model *m, char *out, size_t cap)
{
    if (!out || cap == 0u) return;
    if (!m || !m->cpufreq_available) {
        snprintf(out, cap, "Freq: --");
        return;
    }
    if (m->freq_ok_count > 0u) {
        char lo[16];
        char hi[16];
        fmt_khz_safe(m->freq_min_cur_khz, lo, sizeof(lo));
        if (m->freq_min_cur_khz == m->freq_max_cur_khz) {
            snprintf(out, cap, "Freq: %s", lo);
        } else {
            fmt_khz_safe(m->freq_max_cur_khz, hi, sizeof(hi));
            const char *lo_sp = strchr(lo, ' ');
            const char *hi_sp = strchr(hi, ' ');
            if (lo_sp && hi_sp && strcmp(lo_sp, hi_sp) == 0) {
                snprintf(out, cap, "Freq: %.*s-%s",
                         (int)(lo_sp - lo), lo, hi);
            } else {
                snprintf(out, cap, "Freq: %s-%s", lo, hi);
            }
        }
        return;
    }
    if (m->freq_cap_max_khz > 0u) {
        char cap_str[16];
        fmt_khz_safe(m->freq_cap_max_khz, cap_str, sizeof(cap_str));
        snprintf(out, cap, "Freq: -- (cap %s)", cap_str);
        return;
    }
    snprintf(out, cap, "Freq: --");
}

void monitor_wm_fmt_cpu_summary(const struct monitor_model *m, char *out, size_t cap)
{
    if (!out || cap == 0u) return;
    if (!m) {
        snprintf(out, cap, "CPU: --");
        return;
    }
    char pct[16];
    fmt_pct(&m->total_cpu, pct, sizeof(pct));
    snprintf(out, cap, "CPU: %s (%u %s)", pct, (unsigned)m->ncpu_rows,
             m->ncpu_rows == 1 ? "core" : "cores");
}

void monitor_wm_fmt_mem_summary(const struct monitor_model *m, char *out, size_t cap)
{
    if (!out || cap == 0u) return;
    if (!m || !m->mem_valid || m->mem_total_bytes == 0ULL) {
        snprintf(out, cap, "MEM: --");
        return;
    }
    char pct[16];
    fmt_pct(&m->mem_pct, pct, sizeof(pct));
    uint64_t used_mb = m->mem_used_bytes / (1024ULL * 1024ULL);
    uint64_t tot_mb = m->mem_total_bytes / (1024ULL * 1024ULL);
    snprintf(out, cap, "MEM: %llu/%llu MiB (%s)",
             (unsigned long long)used_mb,
             (unsigned long long)tot_mb,
             pct);
}

void monitor_wm_fmt_thermal_summary(const struct monitor_model *m, char *out, size_t cap)
{
    if (!out || cap == 0u) return;
    char freq[40];
    bool show_freq = (m && m->cpufreq_available);
    if (show_freq)
        monitor_wm_fmt_freq_summary(m, freq, sizeof(freq));

    if (!m || !m->thermal_valid || m->thermal.state != MONITOR_THERMAL_STATE_OK) {
        if (show_freq) {
            snprintf(out, cap, "TEMP: -- | %s | Tasks: %u",
                     freq, (unsigned)m->nproc_rows);
        } else {
            snprintf(out, cap, "TEMP: -- | Tasks: %u",
                     m ? (unsigned)m->nproc_rows : 0u);
        }
        return;
    }
    int32_t mc = m->thermal.temp_mc;
    int neg = (mc < 0);
    uint32_t amc = neg ? (uint32_t)(-(int64_t)mc) : (uint32_t)mc;
    uint32_t whole = amc / 1000u;
    uint32_t tenth = (amc % 1000u) / 100u;
    if (show_freq) {
        snprintf(out, cap, "TEMP: %s%u.%uC | %s | Tasks: %u",
                 neg ? "-" : "", whole, tenth, freq, (unsigned)m->nproc_rows);
    } else {
        snprintf(out, cap, "TEMP: %s%u.%uC | Tasks: %u",
                 neg ? "-" : "", whole, tenth, (unsigned)m->nproc_rows);
    }
}

void monitor_wm_fmt_cpu_row(const struct monitor_cpu_row *row, char *out, size_t cap)
{
    if (!out || cap == 0u) return;
    if (!row) {
        out[0] = '\0';
        return;
    }
    if (!row->online) {
        snprintf(out, cap, "cpu%-2u off", (unsigned)row->cpu_id);
        return;
    }
    char pct[16];
    fmt_pct(&row->pct, pct, sizeof(pct));
    if (row->freq_valid) {
        char fstr[16];
        fmt_khz_safe(row->freq_khz, fstr, sizeof(fstr));
        snprintf(out, cap, "cpu%-2u %6s %10s", (unsigned)row->cpu_id, pct, fstr);
    } else {
        snprintf(out, cap, "cpu%-2u %6s", (unsigned)row->cpu_id, pct);
    }
}

void monitor_wm_fmt_proc_row(const struct monitor_process_row *row, char *out, size_t cap)
{
    if (!out || cap == 0u) return;
    if (!row) {
        out[0] = '\0';
        return;
    }
    char pct[16];
    char rss[16];
    if (row->stale) {
        snprintf(pct, sizeof(pct), "--");
    } else {
        fmt_pct(&row->cpu, pct, sizeof(pct));
    }
    fmt_rss(row->rss_valid, row->rss_bytes, rss, sizeof(rss));

    char clean_name[32];
    size_t j = 0u;
    for (size_t i = 0u; row->comm[i] != '\0' && j + 1u < sizeof(clean_name); ++i) {
        unsigned char ch = (unsigned char)row->comm[i];
        clean_name[j++] = (ch >= 0x20u && ch <= 0x7Eu) ? (char)ch : '?';
    }
    clean_name[j] = '\0';

    snprintf(out, cap, "%5llu  %c  %6s  %6s  %s",
             (unsigned long long)row->pid,
             (row->state >= 0x20 && row->state <= 0x7E) ? row->state : '?',
             pct,
             rss,
             clean_name);
}
