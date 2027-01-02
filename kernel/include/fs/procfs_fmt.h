#ifndef _FS_PROCFS_FMT_H
#define _FS_PROCFS_FMT_H

/*
 * fs/procfs_fmt.h — pure formatting + Name encoding for the procfs
 * statistics files (monitor design §5.2/§6, plan Task 4).
 *
 * Everything here is lock-free and allocation-free: the caller copies a
 * consistent snapshot from its data-source lock FIRST (procfs_snap.c)
 * and formats outside the lock.  Every formatter checks snprintf's
 * return value and returns -EOVERFLOW instead of silently truncating
 * into plausible-looking data (spec §6: "不能静默截断成合法数据").
 *
 * This TU is deliberately standalone (no kernel headers beyond stdint/
 * stddef) so the host harness compiles it unmodified.
 */

#include <stddef.h>
#include <stdint.h>

/* task_t comm is NUL-terminated and holds at most 63 bytes + NUL. */
#define PROCFS_COMM_MAX 64
#define PROCFS_COMM_DATA_MAX (PROCFS_COMM_MAX - 1)

/* §6: every comm byte encodes to at most 4 output bytes ('\xHH'), so
 * the encoded Name buffer reserves 63*4 bytes plus the terminator. */
#define PROCFS_NAME_ENC_MAX (PROCFS_COMM_DATA_MAX * 4 + 1)

/* ── Copied-out snapshots (no pointers — safe to format unlocked) ── */

/* /proc/<pid>/status — identity fields copied under task_list_lock. */
struct procfs_task_snap {
    uint64_t pid;
    uint64_t ppid;
    uint64_t pgrp;
    uint64_t sid;
    uint64_t birth_id;
    uint64_t start_ns;
    uint64_t runtime_ticks;
    uint64_t utime_ticks;
    uint64_t stime_ticks;
    uint64_t sig_pnd;
    uint64_t sig_blk;
    uint64_t sig_ign;
    uint64_t sig_cgt;
    uint64_t sample_ns;
    uint32_t last_cpu;
    int32_t  priority;
    uint64_t vm_rss_kb;                  /* resident user RAM in KiB */
    uint8_t  has_vm_rss;                 /* 1 => emit optional VmRSS line */
    char     state_c;                    /* mapped from task state flags */
    char     comm[PROCFS_COMM_MAX];
};

/* /proc/stat text budget (remove-nr-cpus §3.3.3): the header (Version +
 * SampleNs + TickHz) fits PROCFS_STAT_HDR_CAP, and one cpuN: line —
 * "cpu<u32>:\tonline=1 valid=1 epoch=<u64> busy=<u64> idle=<u64>\n" —
 * is at most PROCFS_STAT_LINE_CAP bytes even with every field at its
 * u32/u64 maximum (112 bytes).  build_stat() allocates
 * PROCFS_STAT_HDR_CAP + num_cpus * PROCFS_STAT_LINE_CAP so any
 * approved CPU count formats in one pass without -EOVERFLOW. */
#define PROCFS_STAT_HDR_CAP   128u
#define PROCFS_STAT_LINE_CAP  128u

/* /proc/stat — one per-CPU entry per published CPU. */
struct procfs_stat_cpu {
    uint32_t online;
    uint32_t valid;
    uint32_t tick_hz;
    uint64_t epoch;
    uint64_t busy_ticks;
    uint64_t idle_ticks;
};

struct procfs_stat_snap {
    uint64_t sample_ns;
    uint32_t ncpu;                      /* number of valid cpu[] entries */
    struct procfs_stat_cpu cpu[];       /* flexible: ncpu entries */
};

/* /proc/cpuinfo — per-CPU heterogeneous capacity & tier topology. */
#define PROCFS_CPUINFO_HDR_CAP   128u
#define PROCFS_CPUINFO_LINE_CAP   96u

struct procfs_cpuinfo_cpu {
    uint32_t online;
    uint32_t capacity;
    uint32_t tier;                      /* enum sched_cpu_tier */
    uint32_t arch_id;                   /* AArch64 MIDR_EL1[31:0], 0 on x86_64 */
};

struct procfs_cpuinfo_snap {
    uint32_t asymmetric;
    uint32_t max_capacity;
    uint32_t min_capacity;
    uint32_t ncpu;
    struct procfs_cpuinfo_cpu cpu[];
};

/* /proc/cpufreq — read-only per-CPU frequency telemetry (CPUFREQ-S0). */
#define PROCFS_CPUFREQ_MAX_CPUS   64u
#define PROCFS_CPUFREQ_HDR_CAP   192u
#define PROCFS_CPUFREQ_LINE_CAP  256u
#define PROCFS_CPUFREQ_CAP \
    (PROCFS_CPUFREQ_HDR_CAP + PROCFS_CPUFREQ_MAX_CPUS * PROCFS_CPUFREQ_LINE_CAP)

struct procfs_cpufreq_cpu {
    uint32_t online;
    uint32_t state;                     /* enum cpufreq_state */
    uint32_t reason;                    /* enum cpufreq_reason */
    uint32_t source;                    /* enum cpufreq_source */
    uint32_t cpc_space;                 /* enum cpufreq_cpc_space */
    uint32_t cur_khz;
    uint32_t base_khz;
    uint32_t min_khz;
    uint32_t max_khz;
    uint64_t sampled_ns;
};

struct procfs_cpufreq_snap {
    uint64_t sample_ns;
    char     backend[24];               /* "x86_aperf" | "acpi_cppc" | "none" */
    int8_t   tsc_invariant;             /* 1, 0, or -1 (na) */
    int8_t   arat;                      /* 1, 0, or -1 (na) */
    uint32_t ncpu;
    struct procfs_cpufreq_cpu cpu[];
};

/* /proc/thermal — group copy of the thermal cache entry. */
struct procfs_thermal_snap {
    int32_t  temp_mc;
    uint32_t state;                     /* enum thermal_state */
    uint32_t reason;                    /* enum thermal_reason */
    uint32_t cpu_id;
    uint32_t source;                    /* enum thermal_source */
    uint64_t sampled_ns;
};

/* /proc/meminfo — bytes in, kB out (spec §4.1 keeps the kB units). */
struct procfs_meminfo_snap {
    uint64_t sample_ns;
    uint64_t managed_bytes;
    uint64_t reserved_bytes;            /* PMM 已占用（含池保留页） */
    uint64_t free_bytes;
};

#define PROCFS_BLK_NAME_MAX 16
#define PROCFS_MNT_PATH_MAX 256
#define PROCFS_MNT_FS_MAX   32

/* /proc/block — one entry per registered block device. */
struct procfs_block_entry {
    char     name[PROCFS_BLK_NAME_MAX];
    char     parent[PROCFS_BLK_NAME_MAX];
    uint64_t sector_count;
    uint32_t sector_size;
    uint8_t  is_partition;
    uint8_t  ro;
    uint8_t  present;
};

/* /proc/mounts — one entry per mounted filesystem. */
struct procfs_mount_entry {
    char     source[PROCFS_BLK_NAME_MAX + 8];
    char     target[PROCFS_MNT_PATH_MAX];
    char     fstype[PROCFS_MNT_FS_MAX];
    uint32_t flags;
};

/* ── Name encoding (spec §6) ────────────────────────────────────────
 * Printable ASCII (0x20–0x7e) except backslash passes through verbatim;
 * backslash encodes as two 0x5c bytes; any other byte encodes as
 * 0x5c 0x78 + two lowercase hex digits.  The result therefore never
 * contains a newline and always fits one line.  out must have room for
 * the terminator.  Returns the encoded length or -EOVERFLOW (-EINVAL
 * on NULL arguments). */
int procfs_encode_name(const char *comm, char *out, size_t outsz);

/* ── Formatters: all return the byte count (excluding NUL) or
 * -EOVERFLOW / -EINVAL.  Output is always NUL-terminated on success. */
int procfs_fmt_status(const struct procfs_task_snap *s,
                      char *buf, size_t bufsz);
int procfs_fmt_pid_stat(const struct procfs_task_snap *s,
                        char *buf, size_t bufsz);
int procfs_fmt_stat(const struct procfs_stat_snap *s,
                    char *buf, size_t bufsz);
int procfs_fmt_cpuinfo(const struct procfs_cpuinfo_snap *s,
                       char *buf, size_t bufsz);
int procfs_fmt_cpufreq(const struct procfs_cpufreq_snap *s,
                       char *buf, size_t bufsz);
int procfs_fmt_thermal(const struct procfs_thermal_snap *s,
                       char *buf, size_t bufsz);
int procfs_fmt_meminfo(const struct procfs_meminfo_snap *s,
                       char *buf, size_t bufsz);
int procfs_fmt_block(const struct procfs_block_entry *entries, size_t count,
                     char *buf, size_t bufsz);
int procfs_fmt_mounts(const struct procfs_mount_entry *entries, size_t count,
                      char *buf, size_t bufsz);

/* Fixed reason→string table (spec §6 thermal output).  Returns one of
 * none/backend_unavailable/hypervisor/vendor/no_dts/model/not_ready/
 * worker_start/msr/target/reading, or "unknown" for an out-of-range
 * value (defensive — the enum cannot produce one). */
const char *procfs_thermal_reason_str(uint32_t reason);

#endif /* _FS_PROCFS_FMT_H */
