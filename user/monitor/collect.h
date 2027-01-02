#ifndef MONITOR_COLLECT_H
#define MONITOR_COLLECT_H

/*
 * user/monitor/collect.h — monitor plan Task 6: user-space collection
 * and strict parsing of the procfs statistics files.
 *
 * Spec: docs/superpowers/specs/2026-10-09-monitor-design.md §4.1, §5.2,
 * §6.  This module owns everything /proc: it reads /proc/stat,
 * /proc/thermal, /proc/meminfo, /proc/cpufreq and /proc/<pid>/status
 * with bounded reads, parses the OS01 key-value format strictly, and
 * hands the rest of the monitor (model/render) plain structs.  It never
 * keeps a pointer into file text: every string (process Name) is
 * decoded into an owned buffer inside the output struct.
 *
 * Validity contract (spec §6), per file:
 *   - unknown fields are ignored; field order and whitespace count do
 *     not matter;
 *   - Version must be present and equal 1; /proc/stat TickHz must be
 *     positive (the parser does not hardcode the current 100 Hz rate);
 *   - a required field missing, a recognized field duplicated, a
 *     numeric overflow or an illegal value make the WHOLE file invalid
 *     (monitor_parse_* -> -EINVAL).  The single exception is status: a
 *     malformed per-PID file only drops that one process.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Protocol scale: the monitor's user-side parse cap is 64 CPUs.  The
 * kernel sizes /proc/stat and /proc/cpufreq from the boot-time topology
 * (num_cpus), which can exceed this cap; the read caps below mirror the
 * kernel snapshot capacities in kernel/fs/procfs_snap.c / procfs_fmt.h. */
#define MONITOR_MAX_CPU          64
#define MONITOR_STAT_HDR_CAP     128
#define MONITOR_STAT_LINE_CAP    128
#define MONITOR_CPUFREQ_HDR_CAP  192
#define MONITOR_CPUFREQ_LINE_CAP 256
#define MONITOR_CPUFREQ_BACKEND_MAX 24

/* comm/Name cap: 63 data bytes + terminator (kernel PROCFS_COMM_MAX). */
#define MONITOR_COMM_MAX 64

/* Read caps per statistics file (byte-matched to procfs_snap.c / procfs_fmt.h):
 *   status 4096; stat 8320 = 128 + 64 * 128; cpufreq 16576 = 192 + 64 * 256;
 *   thermal/meminfo 512.  A file longer than its cap is invalid, never
 *   silently truncated. */
#define MONITOR_STATUS_CAP  4096
#define MONITOR_STAT_CAP    (MONITOR_STAT_HDR_CAP + MONITOR_MAX_CPU * MONITOR_STAT_LINE_CAP)
#define MONITOR_CPUFREQ_CAP (MONITOR_CPUFREQ_HDR_CAP + MONITOR_MAX_CPU * MONITOR_CPUFREQ_LINE_CAP)
#define MONITOR_THERMAL_CAP 512
#define MONITOR_MEMINFO_CAP 512

/* ── One CPU's published accounting (sched/accounting.h fields plus
 * its cpu_id; tick_hz comes from the file-wide TickHz line) ──────── */
struct monitor_cpu_sample {
    uint32_t cpu_id;
    uint32_t online;
    uint32_t valid;          /* 0 = tick source never started */
    uint64_t epoch;          /* changes on reset / re-onlining */
    uint64_t busy_ticks;
    uint64_t idle_ticks;
    uint32_t tick_hz;
};

struct monitor_stat_sample {
    uint64_t sampled_ns;
    uint32_t tick_hz;
    uint32_t ncpu;           /* populated entries in cpu[] */
    struct monitor_cpu_sample cpu[MONITOR_MAX_CPU];
};

/* PMM picture in BYTES (meminfo keeps kB on the wire; §4.1):
 * T = managed, U = used (PMM-occupied, incl. pool retention),
 * F = free; a normal snapshot satisfies T == U + F.  T == 0 means the
 * memory sample is unavailable. */
struct monitor_mem_sample {
    uint64_t sampled_ns;
    uint64_t total_bytes;    /* T */
    uint64_t used_bytes;     /* U */
    uint64_t free_bytes;     /* F */
};

/* Mirrors the kernel enum thermal_state (arch/thermal.h) plus a marker
 * for state strings outside the fixed table. */
enum monitor_thermal_state {
    MONITOR_THERMAL_STATE_OK = 0,
    MONITOR_THERMAL_STATE_UNSUPPORTED,
    MONITOR_THERMAL_STATE_INVALID,
    MONITOR_THERMAL_STATE_READ_ERROR,
    MONITOR_THERMAL_STATE_STALE,
    MONITOR_THERMAL_STATE_UNKNOWN,
};

/* Mirrors the kernel's fixed transport table (procfs_thermal_reason_str)
 * plus an unknown marker: a Reason string outside the table is kept as
 * UNKNOWN and never mistaken for a normal/expected condition. */
enum monitor_thermal_reason {
    MONITOR_THERMAL_REASON_NONE = 0,
    MONITOR_THERMAL_REASON_BACKEND_UNAVAILABLE,
    MONITOR_THERMAL_REASON_HYPERVISOR,
    MONITOR_THERMAL_REASON_VENDOR,
    MONITOR_THERMAL_REASON_NO_DTS,
    MONITOR_THERMAL_REASON_MODEL,
    MONITOR_THERMAL_REASON_NOT_READY,
    MONITOR_THERMAL_REASON_WORKER_START,
    MONITOR_THERMAL_REASON_MSR,
    MONITOR_THERMAL_REASON_TARGET,
    MONITOR_THERMAL_REASON_READING,
    MONITOR_THERMAL_REASON_UNKNOWN,
};

enum monitor_thermal_source {
    MONITOR_THERMAL_SOURCE_NONE = 0,
    MONITOR_THERMAL_SOURCE_CORE_DTS,
    MONITOR_THERMAL_SOURCE_PACKAGE_DTS,
    MONITOR_THERMAL_SOURCE_SOC_SENSOR,
    MONITOR_THERMAL_SOURCE_UNKNOWN,
};

struct monitor_thermal_sample {
    enum monitor_thermal_state state;    /* usability is decided here */
    enum monitor_thermal_reason reason;
    enum monitor_thermal_source source;
    int32_t temp_mc;         /* millidegrees; only when state == OK */
    uint32_t cpu_id;
    uint64_t sampled_ns;
};

/* Mirrors kernel enum cpufreq_state / reason / source / cpc_space
 * (kernel/include/arch/cpufreq.h) for /proc/cpufreq v1. */
enum monitor_cpufreq_state {
    MONITOR_CPUFREQ_STATE_OK = 0,
    MONITOR_CPUFREQ_STATE_STATIC_META,
    MONITOR_CPUFREQ_STATE_UNSUPPORTED,
    MONITOR_CPUFREQ_STATE_READ_ERROR,
    MONITOR_CPUFREQ_STATE_STALE,
    MONITOR_CPUFREQ_STATE_UNKNOWN,
};

enum monitor_cpufreq_reason {
    MONITOR_CPUFREQ_REASON_NONE = 0,
    MONITOR_CPUFREQ_REASON_BACKEND_UNAVAILABLE,
    MONITOR_CPUFREQ_REASON_HYPERVISOR,
    MONITOR_CPUFREQ_REASON_NO_APERF_MPERF,
    MONITOR_CPUFREQ_REASON_NO_INVARIANT_TSC,
    MONITOR_CPUFREQ_REASON_NO_BASE_FREQ,
    MONITOR_CPUFREQ_REASON_NO_CPC,
    MONITOR_CPUFREQ_REASON_CPC_PCC_ONLY,
    MONITOR_CPUFREQ_REASON_CPC_META_ONLY,
    MONITOR_CPUFREQ_REASON_REG_READ,
    MONITOR_CPUFREQ_REASON_INVALID_DELTA,
    MONITOR_CPUFREQ_REASON_UNKNOWN,
};

enum monitor_cpufreq_source {
    MONITOR_CPUFREQ_SOURCE_NONE = 0,
    MONITOR_CPUFREQ_SOURCE_X86_APERF,
    MONITOR_CPUFREQ_SOURCE_ACPI_CPPC_META,
    MONITOR_CPUFREQ_SOURCE_UNKNOWN,
};

enum monitor_cpufreq_cpc_space {
    MONITOR_CPUFREQ_CPC_SPACE_NONE = 0,
    MONITOR_CPUFREQ_CPC_SPACE_SYSMEM,
    MONITOR_CPUFREQ_CPC_SPACE_PCC,
    MONITOR_CPUFREQ_CPC_SPACE_FFH,
    MONITOR_CPUFREQ_CPC_SPACE_OTHER,
    MONITOR_CPUFREQ_CPC_SPACE_UNKNOWN,
};

struct monitor_cpufreq_cpu_sample {
    uint32_t cpu_id;
    uint32_t online;
    enum monitor_cpufreq_state state;
    enum monitor_cpufreq_reason reason;
    enum monitor_cpufreq_source source;
    enum monitor_cpufreq_cpc_space cpc_space;
    uint32_t cur_khz;
    uint32_t base_khz;
    uint32_t min_khz;
    uint32_t max_khz;
    uint64_t sampled_ns;
};

struct monitor_cpufreq_sample {
    uint64_t sampled_ns;
    char backend[MONITOR_CPUFREQ_BACKEND_MAX];
    int8_t tsc_invariant;    /* 0, 1, or -1 ("na") */
    int8_t arat;             /* 0, 1, or -1 ("na") */
    uint32_t ncpu;
    struct monitor_cpufreq_cpu_sample cpu[MONITOR_MAX_CPU];
};

/* One task line (spec §5.1 process_sample plus start_ns).  comm is the
 * DECODED name, owned by this struct — never a pointer into file
 * text. */
struct monitor_process_sample {
    uint64_t pid, ppid, birth_id;
    uint64_t sampled_ns, start_ns, runtime_ticks;
    uint32_t last_cpu;       /* last/current scheduling CPU */
    /* R / S / D / T / Z, or '?' — the kernel's defensive fallback
     * (snap_state_char) for state bits matching none of the five; the
     * row is kept and display decides how to render it. */
    int rss_valid;           /* 1 when /proc/<pid>/status carried VmRSS */
    uint64_t rss_bytes;      /* resident RAM in bytes (0 is valid) */
    char state;
    char comm[MONITOR_COMM_MAX];
};

/* One full collection round.  The process array is dynamically
 * allocated and OWNED by this struct: release it with
 * monitor_sample_destroy (exactly once; idempotent afterwards). */
struct monitor_sample {
    int stat_valid;          /* 0 = /proc/stat unusable this round */
    struct monitor_stat_sample stat;

    int mem_valid;
    struct monitor_mem_sample mem;

    int thermal_valid;
    struct monitor_thermal_sample thermal;

    bool cpufreq_present;    /* true when /proc/cpufreq was read and parsed */
    bool cpufreq_error;      /* true on non-ENOENT read/overflow/parse failure */
    struct monitor_cpufreq_sample cpufreq;

    struct monitor_process_sample *processes;  /* owned array */
    uint32_t nprocesses;
    /* 1 = the /proc scan actually ran (opendir succeeded), so an
     * empty `processes` array means the system genuinely has no
     * visible tasks; 0 = the scan did not run this round (opendir
     * failed) and nprocesses carries no information.  monitor_parked
     * ⑪: without this flag the two cases were indistinguishable. */
    int procs_valid;
    uint32_t process_cap;    /* internal: allocated slots */
};

/* Initialize a freshly-allocated or stack struct monitor_sample.
 * Safe on an uninitialized (garbage) struct: zero-first, performs
 * no frees. */
static inline void monitor_sample_init(struct monitor_sample *out)
{
    if (out)
        memset(out, 0, sizeof(*out));
}

/* Collect one round.  Each primary metric (stat/mem/thermal/cpufreq)
 * that fails to read or parse is merely marked invalid in *out; the
 * round still succeeds.  Per-PID status problems drop only that process.
 * A failed opendir("/proc") is likewise not a round failure (rc 0),
 * but it clears procs_valid so the caller can tell "scan did not
 * run" from "scan ran and found no tasks".
 * Returns 0, or -ENOMEM when the round's process array could not be
 * provided (the partial array is freed and *out is left empty/valid to
 * destroy).
 * [PRECONDITION] *out must be initialized (via monitor_sample_init, {0},
 * or a prior monitor_collect call); any previous round is released first. */
int monitor_collect(struct monitor_sample *out);

/* Release the owned process array and reset *out to the zeroed state.
 * [PRECONDITION] *out must have been initialized via monitor_sample_init(),
 * {0}, or a previous successful monitor_collect() call.
 * NULL and already-destroyed structs are safe no-ops. */
void monitor_sample_destroy(struct monitor_sample *out);

/* ── Parsers: consume exactly len bytes of text (which need not be
 * NUL-terminated) and fill the output struct.  Return 0 on success,
 * -EINVAL for an invalid file, -EOVERFLOW if over protocol cap, -ENOMEM
 * if an allocation failed.  The output is zeroed on entry and left
 * zeroed on failure. ─────────────────────────────────────────────── */
int monitor_parse_stat(const char *text, size_t len,
                       struct monitor_stat_sample *out);
int monitor_parse_meminfo(const char *text, size_t len,
                          struct monitor_mem_sample *out);
int monitor_parse_status(const char *text, size_t len,
                         struct monitor_process_sample *out);
int monitor_parse_thermal(const char *text, size_t len,
                          struct monitor_thermal_sample *out);
int monitor_parse_cpufreq(const char *text, size_t len,
                          struct monitor_cpufreq_sample *out);

#ifdef __cplusplus
}
#endif

#endif /* MONITOR_COLLECT_H */
