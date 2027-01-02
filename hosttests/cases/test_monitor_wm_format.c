/* @os01-test
 * id: test_monitor_wm_format
 * layer: host
 * subsystem: monitor
 * timing: strict
 * tier: pr
 * scenarios: [monitor.monitor.wm_format]
 */
#include "test_framework.h"
#include <monitor/monitor_wm_fmt.h>
#include <string.h>

TEST_FUNC(test_wm_fmt_summaries_invalid_and_valid)
{
    struct monitor_model m;
    memset(&m, 0, sizeof(m));

    char buf[96];
    monitor_wm_fmt_cpu_summary(&m, buf, sizeof(buf));
    assert_eq(strcmp(buf, "CPU: -- (0 cores)"), 0);

    m.ncpu_rows = 1u;
    monitor_wm_fmt_cpu_summary(&m, buf, sizeof(buf));
    assert_eq(strcmp(buf, "CPU: -- (1 core)"), 0);

    monitor_wm_fmt_mem_summary(&m, buf, sizeof(buf));
    assert_eq(strcmp(buf, "MEM: --"), 0);

    monitor_wm_fmt_thermal_summary(&m, buf, sizeof(buf));
    assert_eq(strcmp(buf, "TEMP: -- | Freq: -- | Tasks: 0"), 0);

    m.total_cpu.valid = true;
    m.total_cpu.percent_10000 = 4255u; /* rounds to 42.6% */
    m.ncpu_rows = 16u;
    monitor_wm_fmt_cpu_summary(&m, buf, sizeof(buf));
    assert_eq(strcmp(buf, "CPU: 42.6% (16 cores)"), 0);

    m.mem_valid = true;
    m.mem_total_bytes = 512ULL * 1024ULL * 1024ULL;
    m.mem_used_bytes  = 128ULL * 1024ULL * 1024ULL;
    m.mem_pct.valid = true;
    m.mem_pct.percent_10000 = 2500u;
    monitor_wm_fmt_mem_summary(&m, buf, sizeof(buf));
    assert_eq(strcmp(buf, "MEM: 128/512 MiB (25.0%)"), 0);

    m.thermal_valid = true;
    m.thermal.state = MONITOR_THERMAL_STATE_OK;
    m.thermal.temp_mc = 48350;
    m.nproc_rows = 7u;
    monitor_wm_fmt_thermal_summary(&m, buf, sizeof(buf));
    assert_eq(strcmp(buf, "TEMP: 48.3C | Freq: -- | Tasks: 7"), 0);
}

TEST_FUNC(test_wm_fmt_cpu_rows)
{
    char buf[64];
    struct monitor_cpu_row row;
    memset(&row, 0, sizeof(row));
    row.cpu_id = 3u;
    row.online = true;
    row.pct.valid = true;
    row.pct.percent_10000 = 10000u;
    monitor_wm_fmt_cpu_row(&row, buf, sizeof(buf));
    assert_eq(strcmp(buf, "cpu3  100.0%         --"), 0);

    row.online = false;
    monitor_wm_fmt_cpu_row(&row, buf, sizeof(buf));
    assert_eq(strcmp(buf, "cpu3  off         --"), 0);
}

TEST_FUNC(test_wm_fmt_proc_row_sanitizes_control_bytes)
{
    char buf[96];
    struct monitor_process_row pr;
    memset(&pr, 0, sizeof(pr));
    pr.pid = 42u;
    pr.state = 'R';
    pr.cpu.valid = true;
    pr.cpu.percent_10000 = 1230u;
    pr.rss_valid = true;
    pr.rss_bytes = 256ULL * 1024ULL;
    memcpy(pr.comm, "ash\x1b\n!", 7u);

    monitor_wm_fmt_proc_row(&pr, buf, sizeof(buf));
    assert_true(strstr(buf, "42") != NULL);
    assert_true(strstr(buf, "12.3%") != NULL);
    assert_true(strstr(buf, "256K") != NULL);
    assert_true(strstr(buf, "ash?\?!") != NULL);
    assert_true(strchr(buf, 0x1b) == NULL);
    assert_true(strchr(buf, '\n') == NULL);
}


TEST_FUNC(test_wm_fmt_freq_summary_and_rows)
{
    char buf[96];
    struct monitor_model m;
    memset(&m, 0, sizeof(m));

    monitor_wm_fmt_freq_summary(&m, buf, sizeof(buf));
    assert_eq(strcmp(buf, "Freq: --"), 0);

    m.cpufreq_available = true;
    m.freq_ok_count = 2u;
    m.freq_min_cur_khz = 1800000u;
    m.freq_max_cur_khz = 3842000u;
    monitor_wm_fmt_freq_summary(&m, buf, sizeof(buf));
    assert_eq(strcmp(buf, "Freq: 1.80-3.84 GHz"), 0);

    monitor_wm_fmt_thermal_summary(&m, buf, sizeof(buf));
    assert_eq(strcmp(buf, "TEMP: -- | Freq: 1.80-3.84 GHz | Tasks: 0"), 0);

    m.freq_ok_count = 0u;
    m.freq_min_cur_khz = 0u;
    m.freq_max_cur_khz = 0u;
    m.freq_cap_max_khz = 2600000u;
    monitor_wm_fmt_freq_summary(&m, buf, sizeof(buf));
    assert_eq(strcmp(buf, "Freq: -- (cap 2.60 GHz)"), 0);

    struct monitor_cpu_row row;
    memset(&row, 0, sizeof(row));
    row.cpu_id = 0u;
    row.online = true;
    row.pct.valid = true;
    row.pct.percent_10000 = 5000u;
    row.freq_valid = true;
    row.freq_khz = 3842000u;
    monitor_wm_fmt_cpu_row(&row, buf, sizeof(buf));
    assert_eq(strcmp(buf, "cpu0   50.0%   3.84 GHz"), 0);

    /* Invalid/absent frequency keeps the fixed-width column. */
    row.freq_valid = false;
    row.freq_khz = 0u;
    monitor_wm_fmt_cpu_row(&row, buf, sizeof(buf));
    assert_eq(strcmp(buf, "cpu0   50.0%         --"), 0);
}

HOST_CASE(monitor_wm_format, test_wm_fmt_summaries_invalid_and_valid, NULL, test_wm_fmt_summaries_invalid_and_valid, NULL);
HOST_CASE(monitor_wm_format, test_wm_fmt_cpu_rows, NULL, test_wm_fmt_cpu_rows, NULL);
HOST_CASE(monitor_wm_format, test_wm_fmt_proc_row_sanitizes_control_bytes, NULL, test_wm_fmt_proc_row_sanitizes_control_bytes, NULL);

HOST_CASE(monitor_wm_format, test_wm_fmt_freq_summary_and_rows, NULL, test_wm_fmt_freq_summary_and_rows, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
