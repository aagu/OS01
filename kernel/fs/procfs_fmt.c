/*
 * kernel/fs/procfs_fmt.c — pure formatting + Name encoding for the
 * procfs statistics files (monitor plan Task 4, spec §5.2/§6).
 *
 * See fs/procfs_fmt.h for the contract.  This file never takes a lock
 * and never allocates: procfs_snap.c copies each data source under its
 * own lock into the plain snapshot structs and formats here, outside.
 */

#include <fs/procfs_fmt.h>
#include <sched/capacity_types.h>
#include <arch/thermal.h>
#include <arch/cpufreq.h>

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* ── emit: one checked snprintf step ────────────────────────────────
 * Any overrun (negative return or truncation) aborts with -EOVERFLOW —
 * the caller discards the whole buffer, so truncated text is never
 * attached to a file. */
static int emit(char *buf, size_t bufsz, size_t *off, const char *fmt, ...)
{
    if (*off >= bufsz)
        return -EOVERFLOW;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf + *off, bufsz - *off, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= bufsz - *off)
        return -EOVERFLOW;
    *off += (size_t)n;
    return 0;
}

/* ── Name encoding (spec §6) ──────────────────────────────────────── */
int procfs_encode_name(const char *comm, char *out, size_t outsz)
{
    if (!comm || !out || outsz == 0)
        return -EINVAL;

    size_t len = strnlen(comm, PROCFS_COMM_MAX);
    if (len > PROCFS_COMM_DATA_MAX)
        len = PROCFS_COMM_DATA_MAX;

    static const char hex[] = "0123456789abcdef";
    size_t o = 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)comm[i];
        if (c >= 0x20 && c <= 0x7e && c != '\\') {
            if (o + 1 >= outsz) return -EOVERFLOW;
            out[o++] = (char)c;
        } else if (c == '\\') {
            if (o + 2 >= outsz) return -EOVERFLOW;
            out[o++] = '\\';
            out[o++] = '\\';
        } else {
            if (o + 4 >= outsz) return -EOVERFLOW;
            out[o++] = '\\';
            out[o++] = 'x';
            out[o++] = hex[c >> 4];
            out[o++] = hex[c & 0x0f];
        }
    }
    out[o] = '\0';
    return (int)o;
}

/* ── /proc/<pid>/status ──────────────────────────────────────────────
 * Keeps every pre-existing field (Name/Pid/PPid/State/CPU/Priority)
 * and adds the monitor identity block.  Every statistics file carries
 * Version + SampleNs (brief Step 4). */
int procfs_fmt_status(const struct procfs_task_snap *s,
                      char *buf, size_t bufsz)
{
    if (!s || !buf || bufsz == 0)
        return -EINVAL;

    char name[PROCFS_NAME_ENC_MAX];
    int nlen = procfs_encode_name(s->comm, name, sizeof(name));
    if (nlen < 0)
        return nlen;

    size_t off = 0;
    int rc;
    if ((rc = emit(buf, bufsz, &off, "Version:\t1\n")) < 0) return rc;
    if ((rc = emit(buf, bufsz, &off, "Name:\t%s\n", name)) < 0) return rc;
    if ((rc = emit(buf, bufsz, &off, "Pid:\t%lu\n",
                   (unsigned long)s->pid)) < 0) return rc;
    if ((rc = emit(buf, bufsz, &off, "PPid:\t%lu\n",
                   (unsigned long)s->ppid)) < 0) return rc;
    if ((rc = emit(buf, bufsz, &off, "State:\t%c\n", s->state_c)) < 0) return rc;
    if ((rc = emit(buf, bufsz, &off, "CPU:\t%u\n",
                   (unsigned)s->last_cpu)) < 0) return rc;
    if ((rc = emit(buf, bufsz, &off, "Priority:\t%d\n",
                   (int)s->priority)) < 0) return rc;
    if ((rc = emit(buf, bufsz, &off, "BirthId:\t%lu\n",
                   (unsigned long)s->birth_id)) < 0) return rc;
    if ((rc = emit(buf, bufsz, &off, "StartNs:\t%lu\n",
                   (unsigned long)s->start_ns)) < 0) return rc;
    if ((rc = emit(buf, bufsz, &off, "SampleNs:\t%lu\n",
                   (unsigned long)s->sample_ns)) < 0) return rc;
    if ((rc = emit(buf, bufsz, &off, "RuntimeTicks:\t%lu\n",
                   (unsigned long)s->runtime_ticks)) < 0) return rc;
    if ((rc = emit(buf, bufsz, &off, "UTimeTicks:\t%lu\n",
                   (unsigned long)s->utime_ticks)) < 0) return rc;
    if ((rc = emit(buf, bufsz, &off, "STimeTicks:\t%lu\n",
                   (unsigned long)s->stime_ticks)) < 0) return rc;
    if ((rc = emit(buf, bufsz, &off, "SigPnd:\t%016lx\n",
                   (unsigned long)s->sig_pnd)) < 0) return rc;
    if ((rc = emit(buf, bufsz, &off, "SigBlk:\t%016lx\n",
                   (unsigned long)s->sig_blk)) < 0) return rc;
    if ((rc = emit(buf, bufsz, &off, "SigIgn:\t%016lx\n",
                   (unsigned long)s->sig_ign)) < 0) return rc;
    if ((rc = emit(buf, bufsz, &off, "SigCgt:\t%016lx\n",
                   (unsigned long)s->sig_cgt)) < 0) return rc;
    if (s->has_vm_rss) {
        if ((rc = emit(buf, bufsz, &off, "VmRSS:\t%lu kB\n",
                       (unsigned long)s->vm_rss_kb)) < 0) return rc;
    }
    return (int)off;
}

/* ── /proc/<pid>/stat ──────────────────────────────────────────────
 * Linux-style single-line per-process summary (fields 1..24):
 * pid (comm) state ppid pgrp sid tty_nr tpgid flags minflt cminflt
 * majflt cmajflt utime stime cutime cstime priority nice num_threads
 * itrealvalue starttime vsize rss. */
int procfs_fmt_pid_stat(const struct procfs_task_snap *s,
                        char *buf, size_t bufsz)
{
    if (!s || !buf || bufsz == 0)
        return -EINVAL;

    char name[PROCFS_NAME_ENC_MAX];
    int nlen = procfs_encode_name(s->comm, name, sizeof(name));
    if (nlen < 0)
        return nlen;

    size_t off = 0;
    int rc = emit(buf, bufsz, &off,
                  "%lu (%s) %c %lu %lu %lu 0 -1 0 0 0 0 0 %lu %lu 0 0 %d 0 1 0 %lu 0 %lu\n",
                  (unsigned long)s->pid,
                  name,
                  s->state_c,
                  (unsigned long)s->ppid,
                  (unsigned long)s->pgrp,
                  (unsigned long)s->sid,
                  (unsigned long)s->utime_ticks,
                  (unsigned long)s->stime_ticks,
                  (int)s->priority,
                  (unsigned long)(s->start_ns / 10000000ULL),
                  (unsigned long)s->vm_rss_kb);
    if (rc < 0)
        return rc;
    return (int)off;
}

/* ── /proc/stat ──────────────────────────────────────────────────────
 * OS01's own key-value format, not the Linux fixed-column ABI (§6).
 * Cores whose tick source never started carry valid=0 — the snapshot
 * never fabricates per-CPU zeros for them.  ncpu is bounded only by the
 * snapshot the caller allocated (§3.3.3: one line per published CPU);
 * a buffer too small for any line fails with -EOVERFLOW. */
int procfs_fmt_stat(const struct procfs_stat_snap *s,
                    char *buf, size_t bufsz)
{
    if (!s || !buf || bufsz == 0)
        return -EINVAL;

    uint32_t tick_hz = 0;
    for (uint32_t i = 0; i < s->ncpu; i++) {
        if (s->cpu[i].valid) {
            tick_hz = s->cpu[i].tick_hz;
            break;
        }
    }

    size_t off = 0;
    int rc;
    if ((rc = emit(buf, bufsz, &off, "Version:\t1\n")) < 0) return rc;
    if ((rc = emit(buf, bufsz, &off, "SampleNs:\t%lu\n",
                   (unsigned long)s->sample_ns)) < 0) return rc;
    if ((rc = emit(buf, bufsz, &off, "TickHz:\t%u\n",
                   (unsigned)tick_hz)) < 0) return rc;
    for (uint32_t i = 0; i < s->ncpu; i++) {
        if ((rc = emit(buf, bufsz, &off,
                       "cpu%u:\tonline=%u valid=%u epoch=%lu busy=%lu idle=%lu\n",
                       (unsigned)i,
                       (unsigned)s->cpu[i].online,
                       (unsigned)s->cpu[i].valid,
                       (unsigned long)s->cpu[i].epoch,
                       (unsigned long)s->cpu[i].busy_ticks,
                       (unsigned long)s->cpu[i].idle_ticks)) < 0) return rc;
    }
    return (int)off;
}

/* ── /proc/cpuinfo ─────────────────────────────────────────────────── */

static const char *cpuinfo_tier_str(uint32_t tier)
{
    switch ((enum sched_cpu_tier)tier) {
    case SCHED_CPU_TIER_BIG:    return "big";
    case SCHED_CPU_TIER_MID:    return "mid";
    case SCHED_CPU_TIER_LITTLE: return "little";
    case SCHED_CPU_TIER_SYM:
    default:                    return "sym";
    }
}

int procfs_fmt_cpuinfo(const struct procfs_cpuinfo_snap *s,
                       char *buf, size_t bufsz)
{
    if (!s || !buf || bufsz == 0)
        return -EINVAL;

    size_t off = 0;
    int rc;
    if ((rc = emit(buf, bufsz, &off, "Version:\t1\n")) < 0) return rc;
    if ((rc = emit(buf, bufsz, &off, "Asymmetric:\t%u\n",
                   (unsigned)(s->asymmetric ? 1u : 0u))) < 0) return rc;
    if ((rc = emit(buf, bufsz, &off, "MaxCapacity:\t%u\n",
                   (unsigned)s->max_capacity)) < 0) return rc;
    if ((rc = emit(buf, bufsz, &off, "MinCapacity:\t%u\n",
                   (unsigned)s->min_capacity)) < 0) return rc;
    for (uint32_t i = 0; i < s->ncpu; i++) {
        if ((rc = emit(buf, bufsz, &off,
                       "cpu%u:\tonline=%u capacity=%u tier=%s arch_id=0x%08x\n",
                       (unsigned)i,
                       (unsigned)s->cpu[i].online,
                       (unsigned)s->cpu[i].capacity,
                       cpuinfo_tier_str(s->cpu[i].tier),
                       (unsigned)s->cpu[i].arch_id)) < 0) return rc;
    }
    return (int)off;
}

/* ── /proc/thermal ─────────────────────────────────────────────────── */

static const char *thermal_state_str(uint32_t state)
{
    switch (state) {
    case THERMAL_OK:           return "ok";
    case THERMAL_UNSUPPORTED:  return "unsupported";
    case THERMAL_INVALID:      return "invalid";
    case THERMAL_READ_ERROR:   return "read_error";
    case THERMAL_STALE:        return "stale";
    default:                   return "unknown";
    }
}

/* Fixed reason table (brief Step 4) — exactly the ten transport
 * strings; out-of-range values cannot come from the enum but are still
 * mapped defensively instead of indexing out of bounds. */
const char *procfs_thermal_reason_str(uint32_t reason)
{
    switch (reason) {
    case THERMAL_REASON_NONE:               return "none";
    case THERMAL_REASON_BACKEND_UNAVAILABLE: return "backend_unavailable";
    case THERMAL_REASON_HYPERVISOR:         return "hypervisor";
    case THERMAL_REASON_VENDOR:             return "vendor";
    case THERMAL_REASON_NO_SENSOR:          return "no_dts";
    case THERMAL_REASON_MODEL:              return "model";
    case THERMAL_REASON_NOT_READY:          return "not_ready";
    case THERMAL_REASON_WORKER_START:       return "worker_start";
    case THERMAL_REASON_REG_READ:           return "msr";
    case THERMAL_REASON_CALIBRATION:        return "target";
    case THERMAL_REASON_READING:            return "reading";
    default:                                return "unknown";
    }
}

static const char *thermal_source_str(uint32_t source)
{
    switch (source) {
    case THERMAL_SOURCE_CORE_DTS:    return "core_dts";
    case THERMAL_SOURCE_PACKAGE_DTS: return "package_dts";
    case THERMAL_SOURCE_SOC_SENSOR:  return "soc_sensor";
    default:                         return "none";
    }
}

int procfs_fmt_thermal(const struct procfs_thermal_snap *s,
                       char *buf, size_t bufsz)
{
    if (!s || !buf || bufsz == 0)
        return -EINVAL;

    size_t off = 0;
    int rc;
    if ((rc = emit(buf, bufsz, &off, "Version:\t1\n")) < 0) return rc;
    if ((rc = emit(buf, bufsz, &off, "State:\t%s\n",
                   thermal_state_str(s->state))) < 0) return rc;
    if ((rc = emit(buf, bufsz, &off, "Reason:\t%s\n",
                   procfs_thermal_reason_str(s->reason))) < 0) return rc;
    if ((rc = emit(buf, bufsz, &off, "Source:\t%s\n",
                   thermal_source_str(s->source))) < 0) return rc;
    if ((rc = emit(buf, bufsz, &off, "SampleNs:\t%lu\n",
                   (unsigned long)s->sampled_ns)) < 0) return rc;
    if (s->state == THERMAL_OK) {
        if ((rc = emit(buf, bufsz, &off, "TempMilliC:\t%d\n",
                       (int)s->temp_mc)) < 0) return rc;
        if ((rc = emit(buf, bufsz, &off, "CpuId:\t%u\n",
                       (unsigned)s->cpu_id)) < 0) return rc;
    }
    return (int)off;
}

/* ── /proc/meminfo ───────────────────────────────────────────────────
 * Keeps the existing kB units; the snapshot is bytes (spec §4.1). */
int procfs_fmt_meminfo(const struct procfs_meminfo_snap *s,
                       char *buf, size_t bufsz)
{
    if (!s || !buf || bufsz == 0)
        return -EINVAL;

    size_t off = 0;
    int rc;
    if ((rc = emit(buf, bufsz, &off, "Version:\t1\n")) < 0) return rc;
    if ((rc = emit(buf, bufsz, &off, "SampleNs:\t%lu\n",
                   (unsigned long)s->sample_ns)) < 0) return rc;
    if ((rc = emit(buf, bufsz, &off, "MemTotal:\t%lu kB\n",
                   (unsigned long)(s->managed_bytes / 1024))) < 0) return rc;
    if ((rc = emit(buf, bufsz, &off, "MemFree:\t%lu kB\n",
                   (unsigned long)(s->free_bytes / 1024))) < 0) return rc;
    if ((rc = emit(buf, bufsz, &off, "MemUsed:\t%lu kB\n",
                   (unsigned long)(s->reserved_bytes / 1024))) < 0) return rc;
    if ((rc = emit(buf, bufsz, &off, "PageSize:\t2048 kB\n")) < 0) return rc;
    return (int)off;
}

/* ── /proc/block ───────────────────────────────────────────────────── */
int procfs_fmt_block(const struct procfs_block_entry *entries, size_t count,
                     char *buf, size_t bufsz)
{
    if (!buf || bufsz == 0 || (count > 0 && !entries))
        return -EINVAL;

    size_t off = 0;
    int rc = emit(buf, bufsz, &off,
                  "# name kind parent sector_size sector_count ro present\n");
    if (rc < 0)
        return rc;

    for (size_t i = 0; i < count; i++) {
        const struct procfs_block_entry *e = &entries[i];
        const char *kind = e->is_partition ? "part" : "disk";
        const char *parent = e->parent[0] ? e->parent : "-";
        rc = emit(buf, bufsz, &off, "%s %s %s %u %llu %u %u\n",
                  e->name, kind, parent,
                  (unsigned)e->sector_size,
                  (unsigned long long)e->sector_count,
                  (unsigned)(e->ro ? 1u : 0u),
                  (unsigned)(e->present ? 1u : 0u));
        if (rc < 0)
            return rc;
    }
    return (int)off;
}

/* ── /proc/mounts ──────────────────────────────────────────────────── */
int procfs_fmt_mounts(const struct procfs_mount_entry *entries, size_t count,
                      char *buf, size_t bufsz)
{
    if (!buf || bufsz == 0 || (count > 0 && !entries))
        return -EINVAL;

    size_t off = 0;
    if (count == 0) {
        buf[0] = '\0';
        return 0;
    }

    for (size_t i = 0; i < count; i++) {
        const struct procfs_mount_entry *e = &entries[i];
        const char *src = e->source[0] ? e->source : "none";
        const char *tgt = e->target[0] ? e->target : "/";
        const char *fst = e->fstype[0] ? e->fstype : "unknown";
        const char *opts = (e->flags & 1u) ? "ro" : "rw";
        int rc = emit(buf, bufsz, &off, "%s %s %s %s 0 0\n",
                      src, tgt, fst, opts);
        if (rc < 0)
            return rc;
    }
    return (int)off;
}

/* ── /proc/cpufreq ─────────────────────────────────────────────────── */

static const char *cpufreq_state_str(uint32_t state)
{
    switch (state) {
    case CPUFREQ_OK:          return "ok";
    case CPUFREQ_STATIC_META: return "static_meta";
    case CPUFREQ_UNSUPPORTED: return "unsupported";
    case CPUFREQ_READ_ERROR:  return "read_error";
    case CPUFREQ_STALE:       return "stale";
    default:                  return "unknown";
    }
}

static const char *cpufreq_reason_str(uint32_t reason)
{
    switch (reason) {
    case CPUFREQ_REASON_NONE:                return "none";
    case CPUFREQ_REASON_BACKEND_UNAVAILABLE: return "backend_unavailable";
    case CPUFREQ_REASON_HYPERVISOR:          return "hypervisor";
    case CPUFREQ_REASON_NO_APERF_MPERF:      return "no_aperf_mperf";
    case CPUFREQ_REASON_NO_INVARIANT_TSC:    return "no_invariant_tsc";
    case CPUFREQ_REASON_NO_BASE_FREQ:        return "no_base_freq";
    case CPUFREQ_REASON_NO_CPC:              return "no_cpc";
    case CPUFREQ_REASON_CPC_PCC_ONLY:        return "cpc_pcc_only";
    case CPUFREQ_REASON_CPC_META_ONLY:       return "cpc_meta_only";
    case CPUFREQ_REASON_REG_READ:            return "reg_read";
    case CPUFREQ_REASON_INVALID_DELTA:       return "invalid_delta";
    default:                                 return "unknown";
    }
}

static const char *cpufreq_source_str(uint32_t source)
{
    switch (source) {
    case CPUFREQ_SOURCE_NONE:            return "none";
    case CPUFREQ_SOURCE_X86_APERF_MPERF: return "x86_aperf";
    case CPUFREQ_SOURCE_ACPI_CPPC_META:  return "acpi_cppc_meta";
    default:                             return "unknown";
    }
}

static const char *cpufreq_cpc_space_str(uint32_t space)
{
    switch (space) {
    case CPUFREQ_CPC_SPACE_NONE:   return "none";
    case CPUFREQ_CPC_SPACE_SYSMEM: return "sysmem";
    case CPUFREQ_CPC_SPACE_PCC:    return "pcc";
    case CPUFREQ_CPC_SPACE_FFH:    return "ffh";
    case CPUFREQ_CPC_SPACE_OTHER:  return "other";
    default:                       return "unknown";
    }
}

static const char *cpufreq_tristate_str(int8_t v)
{
    if (v > 0) return "1";
    if (v == 0) return "0";
    return "na";
}

int procfs_fmt_cpufreq(const struct procfs_cpufreq_snap *s,
                       char *buf, size_t bufsz)
{
    if (!s || !buf || bufsz == 0)
        return -EINVAL;

    size_t off = 0;
    const char *backend = s->backend[0] ? s->backend : "none";
    int rc;

    if ((rc = emit(buf, bufsz, &off,
                   "Version: 1\n"
                   "SampleNs: %llu\n"
                   "Backend: %s\n"
                   "TscInvariant: %s\n"
                   "Arat: %s\n"
                   "CpuCount: %u\n",
                   (unsigned long long)s->sample_ns,
                   backend,
                   cpufreq_tristate_str(s->tsc_invariant),
                   cpufreq_tristate_str(s->arat),
                   (unsigned)s->ncpu)) < 0) {
        return rc;
    }

    for (uint32_t i = 0; i < s->ncpu; i++) {
        const struct procfs_cpufreq_cpu *c = &s->cpu[i];
        if ((rc = emit(buf, bufsz, &off,
                       "cpu%u:\tonline=%u state=%s reason=%s source=%s"
                       " cpc_space=%s cur_khz=%u base_khz=%u min_khz=%u"
                       " max_khz=%u sampled_ns=%llu\n",
                       (unsigned)i,
                       (unsigned)(c->online ? 1u : 0u),
                       cpufreq_state_str(c->state),
                       cpufreq_reason_str(c->reason),
                       cpufreq_source_str(c->source),
                       cpufreq_cpc_space_str(c->cpc_space),
                       (unsigned)c->cur_khz,
                       (unsigned)c->base_khz,
                       (unsigned)c->min_khz,
                       (unsigned)c->max_khz,
                       (unsigned long long)c->sampled_ns)) < 0) {
            return rc;
        }
    }
    return (int)off;
}
