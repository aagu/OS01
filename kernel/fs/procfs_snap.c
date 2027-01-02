/*
 * kernel/fs/procfs_snap.c — procfs statistics snapshot producers
 * (monitor plan Task 4, spec §5.1/§5.2/§6).
 *
 * The four statistics nodes (stat/thermal/meminfo/status) use the Task-1
 * per-file VFS hooks:
 *
 *   procfs_open_file    — allocates the fixed output buffer OUTSIDE any
 *                         data-source lock, copies each source under its
 *                         own lock into a plain snapshot struct, formats
 *                         outside the lock, and attaches the text to
 *                         f->fs_private.  Failure (-ENOMEM allocation,
 *                         -EOVERFLOW formatting, -ENOENT vanished PID)
 *                         leaves nothing attached: file_free's
 *                         release_file call treats NULL fs_private as
 *                         "nothing attached".
 *   procfs_read_file    — slices the open-time snapshot; EOF is the
 *                         stable snapshot length, so segmented reads
 *                         never mix two generations.  Nodes without a
 *                         snapshot (maps, fd entries) fall back to the
 *                         legacy node read.
 *   procfs_release_file — frees the snapshot exactly once (last put).
 *
 * Lock discipline (spec §5.1/§2.4):
 *   - status: find + full identity copy (incl. comm) under
 *     task_list_lock; NO task pointer is retained after unlock; the
 *     sample time is taken inside the same critical section; formatting
 *     happens after unlock.  No runqueue lock is ever taken here —
 *     State/CPU are single-field reads compatible with their rq-lock
 *     writers and are allowed to be mutually inconsistent.
 *   - stat: one sched_accounting_read() per published CPU, each copying
 *     under its own per-CPU lock and unlocking immediately; never nested
 *     with task_list_lock.  The snapshot tail and text buffer are sized
 *     by num_cpus (§3.3.3), so the output never fabricates per-CPU
 *     zeros for cores whose snapshot read fails or that report valid=0.
 *   - thermal: one thermal_read(0) group copy under the BSP cache lock.
 *   - meminfo: one pmm_get_stats() locked snapshot (Task 3).
 *
 * Split from procfs.c (which keeps readdir/legacy reads) so the lock-
 * taking producers + the pure formatters (procfs_fmt.c) are host-
 * testable (hosttests CASE=procfs) without the VFS/mmaps surface.
 */

#include <fs/procfs.h>
#include <log/klog_ring.h>
#include <fs/procfs_fmt.h>
#include <fs/file.h>
#include <fs/vfs.h>
#include <device/inspect.h>
#include <sched/task.h>
#include <memory/mm_rss.h>
#include <sched/accounting.h>
#include <sched/capacity_types.h>
#include <arch/thermal.h>
#include <arch/cpufreq.h>
#include <arch/clocksource.h>
#include <arch/spinlock.h>
#include <memory/pmm.h>
#include <memory/slab.h>
#include <percpu/percpu.h>      /* num_cpus: /proc/stat scales with it */

#include <errno.h>
#include <kernel.h>      /* container_of */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#ifdef CONFIG_KERNEL_EVENT_TRACE
#include <trace/export.h>
#endif

/* Fixed open-time capacities.  status reserves >= 4096 bytes (brief
 * Step 4); the encoded Name alone can need 63*4+1. */
#define PROCFS_STATUS_CAP   4096
#define PROCFS_PID_STAT_CAP 512
#define PROCFS_CMDLINE_CAP  TASK_CMDLINE_LEN
#define PROCFS_MAPS_CAP     4096
#define PROCFS_THERMAL_CAP 512
#define PROCFS_MEMINFO_CAP 512

struct procfs_snapshot {
    size_t len;
    char   data[];
};

// ── state char for status (same mapping as the old gen_status) ──
static char snap_state_char(int64_t state)
{
    if (state & TASK_RUNNING)         return 'R';
    if (state & TASK_INTERRUPTIBLE)   return 'S';
    if (state & TASK_UNINTERRUPTIBLE) return 'D';
    if (state & TASK_ZOMBIE)          return 'Z';
    if (state & TASK_STOPPED)         return 'T';
    return '?';
}

static int copy_task_snap(uint32_t pid, struct procfs_task_snap *ts)
{
    memset(ts, 0, sizeof(*ts));

    int found = 0;
    uint64_t tl_flags = spin_lock_irqsave(&task_list_lock);
    task_t *t = task_find_by_pid_locked((int)pid);
    if (t) {
        ts->pid  = (uint64_t)t->pid;
        /* parent's PID is read under the same lock that protects the
         * task lifetime — the pointer itself is NOT retained. */
        ts->ppid = t->parent ? (uint64_t)t->parent->pid : 0;
        ts->pgrp = (uint64_t)t->pgrp;
        ts->sid  = (uint64_t)t->session;
        ts->state_c = snap_state_char(t->state);
        ts->last_cpu = __atomic_load_n(&t->cpu, __ATOMIC_RELAXED);
        ts->priority = (int32_t)t->priority;
        memcpy(ts->comm, t->comm, sizeof(ts->comm));
        ts->comm[sizeof(ts->comm) - 1] = '\0';
        ts->birth_id = t->birth_id;
        ts->start_ns = t->start_ns;
        /* runtime is tick-accumulated on any CPU — atomic read (§2.4) */
        ts->runtime_ticks =
            __atomic_load_n(&t->runtime_ticks, __ATOMIC_RELAXED);
        ts->utime_ticks =
            __atomic_load_n(&t->utime_ticks, __ATOMIC_RELAXED);
        ts->stime_ticks =
            __atomic_load_n(&t->stime_ticks, __ATOMIC_RELAXED);
        ts->sig_pnd = (uint64_t)t->signal;
        ts->sig_blk = (uint64_t)t->blocked;
        uint64_t ign = 0, cgt = 0;
        for (int sig = 1; sig < NSIG; sig++) {
            uintptr_t h = (uintptr_t)t->sighand[sig].sa_handler;
            if (h == (uintptr_t)SIG_IGN)
                ign |= (1ULL << (sig - 1));
            else if (h != (uintptr_t)SIG_DFL)
                cgt |= (1ULL << (sig - 1));
        }
        ts->sig_ign = ign;
        ts->sig_cgt = cgt;
        mm_t *mm = t->mm;
        ts->has_vm_rss = 1;
        ts->vm_rss_kb = (mm && mm != &init_mm) ? (mm_rss_bytes(mm) >> 10) : 0;
        ts->sample_ns = arch_clocksource_read_ns();
        found = 1;
    }
    spin_unlock_irqrestore(&task_list_lock, tl_flags);
    return found ? 0 : -ENOENT;
}

// ── /proc/<pid>/status ────────────────────────────────────────────
static int build_status(uint32_t pid, struct procfs_snapshot **out)
{
    struct procfs_snapshot *s =
        kmalloc(sizeof(*s) + PROCFS_STATUS_CAP);
    if (!s)
        return -ENOMEM;

    struct procfs_task_snap ts;
    int rc = copy_task_snap(pid, &ts);
    if (rc < 0) {
        kfree(s);
        return rc;
    }

    /* Formatting runs OUTSIDE task_list_lock (spec §5.1: no formatting
     * under the task lock). */
    int n = procfs_fmt_status(&ts, s->data, PROCFS_STATUS_CAP);
    if (n < 0) {
        kfree(s);
        return n;
    }
    s->len = (size_t)n;
    *out = s;
    return 0;
}

// ── /proc/<pid>/stat ──────────────────────────────────────────────
static int build_pid_stat(uint32_t pid, struct procfs_snapshot **out)
{
    struct procfs_snapshot *s =
        kmalloc(sizeof(*s) + PROCFS_PID_STAT_CAP);
    if (!s)
        return -ENOMEM;

    struct procfs_task_snap ts;
    int rc = copy_task_snap(pid, &ts);
    if (rc < 0) {
        kfree(s);
        return rc;
    }

    int n = procfs_fmt_pid_stat(&ts, s->data, PROCFS_PID_STAT_CAP);
    if (n < 0) {
        kfree(s);
        return n;
    }
    s->len = (size_t)n;
    *out = s;
    return 0;
}

// ── /proc/<pid>/cmdline ───────────────────────────────────────────
static int build_cmdline(uint32_t pid, struct procfs_snapshot **out)
{
    struct procfs_snapshot *s =
        kmalloc(sizeof(*s) + PROCFS_CMDLINE_CAP);
    if (!s)
        return -ENOMEM;

    int found = 0;
    size_t len = 0;
    uint64_t tl_flags = spin_lock_irqsave(&task_list_lock);
    task_t *t = task_find_by_pid_locked((int)pid);
    if (t) {
        uint16_t clen = t->cmdline_len;
        if (clen > PROCFS_CMDLINE_CAP)
            clen = PROCFS_CMDLINE_CAP;
        if (clen > 0) {
            memcpy(s->data, t->cmdline, clen);
            len = clen;
        }
        found = 1;
    }
    spin_unlock_irqrestore(&task_list_lock, tl_flags);

    if (!found) {
        kfree(s);
        return -ENOENT;
    }
    s->len = len;
    *out = s;
    return 0;
}

// ── /proc/<pid>/maps ──────────────────────────────────────────────
static int build_maps(uint32_t pid, struct procfs_snapshot **out)
{
    struct procfs_snapshot *s =
        kmalloc(sizeof(*s) + PROCFS_MAPS_CAP);
    if (!s)
        return -ENOMEM;

    int n = procfs_generate_maps((int)pid, s->data, PROCFS_MAPS_CAP);
    if (n < 0) {
        kfree(s);
        return n;
    }
    s->len = (size_t)n;
    *out = s;
    return 0;
}

// ── /proc/stat ────────────────────────────────────────────────────
static int build_stat(struct procfs_snapshot **out)
{
    uint32_t ncpu = num_cpus;

    /* §3.3.3: header + one maximum-width line per published CPU.  The
     * size math is checked once here; for any real topology it cannot
     * overflow (ncpu is u32). */
    if ((size_t)ncpu > (SIZE_MAX - PROCFS_STAT_HDR_CAP) / PROCFS_STAT_LINE_CAP)
        return -EOVERFLOW;
    size_t text_cap = (size_t)PROCFS_STAT_HDR_CAP +
                      (size_t)ncpu * PROCFS_STAT_LINE_CAP;
    size_t snap_sz = sizeof(struct procfs_stat_snap) +
                     (size_t)ncpu * sizeof(struct procfs_stat_cpu);

    struct procfs_snapshot *s = kmalloc(sizeof(*s) + text_cap);
    if (!s)
        return -ENOMEM;

    struct procfs_stat_snap *ss = kmalloc(snap_sz);
    if (!ss) {
        kfree(s);
        return -ENOMEM;
    }
    memset(ss, 0, snap_sz);
    ss->sample_ns = arch_clocksource_read_ns();
    ss->ncpu = ncpu;

    for (uint32_t cpu = 0; cpu < ncpu; cpu++) {
        struct cpu_usage_snapshot cs;
        /* Per-CPU lock copy, unlocked immediately — never nested with
         * task_list_lock or any other lock (spec §2.4). */
        if (sched_accounting_read(cpu, &cs) != 0)
            continue;   /* slot stays zeroed; never fabricate a CPU */
        ss->cpu[cpu].online      = cs.online;
        ss->cpu[cpu].valid       = cs.valid;
        ss->cpu[cpu].tick_hz     = cs.tick_hz;
        ss->cpu[cpu].epoch       = cs.epoch;
        ss->cpu[cpu].busy_ticks  = cs.busy_ticks;
        ss->cpu[cpu].idle_ticks  = cs.idle_ticks;
    }

    int n = procfs_fmt_stat(ss, s->data, text_cap);
    kfree(ss);
    if (n < 0) {
        kfree(s);
        return n;
    }
    s->len = (size_t)n;
    *out = s;
    return 0;
}

// ── /proc/cpuinfo ─────────────────────────────────────────────────
static int build_cpufreq(struct procfs_snapshot **out)
{
    uint32_t ncpu = num_cpus;
    if (ncpu > PROCFS_CPUFREQ_MAX_CPUS)
        ncpu = PROCFS_CPUFREQ_MAX_CPUS;

    size_t text_cap = (size_t)PROCFS_CPUFREQ_HDR_CAP +
                      (size_t)ncpu * PROCFS_CPUFREQ_LINE_CAP;
    size_t snap_sz = sizeof(struct procfs_cpufreq_snap) +
                     (size_t)ncpu * sizeof(struct procfs_cpufreq_cpu);

    struct procfs_snapshot *s = kmalloc(sizeof(*s) + text_cap);
    if (!s)
        return -ENOMEM;

    struct procfs_cpufreq_snap *cs = kmalloc(snap_sz);
    if (!cs) {
        kfree(s);
        return -ENOMEM;
    }
    memset(cs, 0, snap_sz);

    struct cpufreq_global_info gi;
    arch_cpufreq_global_info(&gi);
    const char *bname = (gi.backend_name && gi.backend_name[0]) ? gi.backend_name : "none";
    strncpy(cs->backend, bname, sizeof(cs->backend) - 1u);
    cs->backend[sizeof(cs->backend) - 1u] = '\0';
    cs->tsc_invariant = gi.tsc_invariant;
    cs->arat          = gi.arat;
    cs->sample_ns     = arch_clocksource_read_ns();
    cs->ncpu          = ncpu;

    for (uint32_t cpu = 0; cpu < ncpu; cpu++) {
        uint32_t online = 0u;
        struct sched_cpu_capacity_info ci;
        if (sched_capacity_read_cpu(cpu, &ci) == 0)
            online = ci.online ? 1u : 0u;

        struct cpufreq_sample sample;
        cpufreq_read(cpu, &sample);

        cs->cpu[cpu].online     = online;
        cs->cpu[cpu].state      = sample.state;
        cs->cpu[cpu].reason     = sample.reason;
        cs->cpu[cpu].source     = sample.source;
        cs->cpu[cpu].cpc_space  = sample.cpc_space;
        cs->cpu[cpu].cur_khz    = sample.cur_khz;
        cs->cpu[cpu].base_khz   = sample.base_khz;
        cs->cpu[cpu].min_khz    = sample.min_khz;
        cs->cpu[cpu].max_khz    = sample.max_khz;
        cs->cpu[cpu].sampled_ns = sample.sampled_ns;
    }

    int n = procfs_fmt_cpufreq(cs, s->data, text_cap);
    kfree(cs);
    if (n < 0) {
        kfree(s);
        return n;
    }
    s->len = (size_t)n;
    *out = s;
    return 0;
}

static int build_cpuinfo(struct procfs_snapshot **out)
{
    uint32_t ncpu = num_cpus;

    if ((size_t)ncpu > (SIZE_MAX - PROCFS_CPUINFO_HDR_CAP) / PROCFS_CPUINFO_LINE_CAP)
        return -EOVERFLOW;
    size_t text_cap = (size_t)PROCFS_CPUINFO_HDR_CAP +
                      (size_t)ncpu * PROCFS_CPUINFO_LINE_CAP;
    size_t snap_sz = sizeof(struct procfs_cpuinfo_snap) +
                     (size_t)ncpu * sizeof(struct procfs_cpuinfo_cpu);

    struct procfs_snapshot *s = kmalloc(sizeof(*s) + text_cap);
    if (!s)
        return -ENOMEM;

    struct procfs_cpuinfo_snap *cs = kmalloc(snap_sz);
    if (!cs) {
        kfree(s);
        return -ENOMEM;
    }
    memset(cs, 0, snap_sz);
    cs->asymmetric   = sched_is_asymmetric() ? 1u : 0u;
    cs->max_capacity = sched_capacity_max();
    cs->min_capacity = sched_capacity_min();
    cs->ncpu         = ncpu;

    for (uint32_t cpu = 0; cpu < ncpu; cpu++) {
        struct sched_cpu_capacity_info ci;
        if (sched_capacity_read_cpu(cpu, &ci) != 0)
            continue;
        cs->cpu[cpu].online   = ci.online;
        cs->cpu[cpu].capacity = ci.capacity;
        cs->cpu[cpu].tier     = ci.tier;
        cs->cpu[cpu].arch_id  = ci.arch_id;
    }

    int n = procfs_fmt_cpuinfo(cs, s->data, text_cap);
    kfree(cs);
    if (n < 0) {
        kfree(s);
        return n;
    }
    s->len = (size_t)n;
    *out = s;
    return 0;
}

// ── /proc/thermal ─────────────────────────────────────────────────
static int build_thermal(struct procfs_snapshot **out)
{
    struct procfs_snapshot *s =
        kmalloc(sizeof(*s) + PROCFS_THERMAL_CAP);
    if (!s)
        return -ENOMEM;

    /* First version shows the BSP core reading only (spec §3.1) — the
     * group copy (state/reason/value/time) comes from thermal_read. */
    struct thermal_sample t;
    thermal_read(0, &t);

    struct procfs_thermal_snap ts;
    ts.temp_mc   = t.temp_mc;
    ts.state     = t.state;
    ts.reason    = t.reason;
    ts.cpu_id    = t.cpu_id;
    ts.source    = t.source;
    ts.sampled_ns = t.sampled_ns;

    int n = procfs_fmt_thermal(&ts, s->data, PROCFS_THERMAL_CAP);
    if (n < 0) {
        kfree(s);
        return n;
    }
    s->len = (size_t)n;
    *out = s;
    return 0;
}

// ── /proc/meminfo ─────────────────────────────────────────────────
static int build_meminfo(struct procfs_snapshot **out)
{
    struct procfs_snapshot *s =
        kmalloc(sizeof(*s) + PROCFS_MEMINFO_CAP);
    if (!s)
        return -ENOMEM;

    /* One locked PMM snapshot (Task 3); text built outside the lock. */
    struct pmm_stats ps;
    pmm_get_stats(&ps);

    struct procfs_meminfo_snap ms;
    ms.sample_ns     = arch_clocksource_read_ns();
    ms.managed_bytes = ps.managed_bytes;
    ms.reserved_bytes = ps.reserved_bytes;
    ms.free_bytes    = ps.free_bytes;

    int n = procfs_fmt_meminfo(&ms, s->data, PROCFS_MEMINFO_CAP);
    if (n < 0) {
        kfree(s);
        return n;
    }
    s->len = (size_t)n;
    *out = s;
    return 0;
}

extern size_t device_inspect_format(char *buf, size_t bufsz) __attribute__((weak));
extern int block_snapshot_procfs(struct procfs_block_entry *out, size_t max_entries) __attribute__((weak));
extern int vfs_snapshot_procfs_mounts(struct procfs_mount_entry *out, size_t max_entries) __attribute__((weak));

#define PROCFS_BLOCK_SNAP_MAX  64u
#define PROCFS_MOUNTS_SNAP_MAX 32u
#define PROCFS_BLOCK_CAP       4096u
#define PROCFS_MOUNTS_CAP      4096u

static int build_devices(struct procfs_snapshot **out)
{
    char *tmp = kmalloc(DEVICE_INSPECT_MAX_TEXT);
    if (!tmp)
        return -ENOMEM;

    size_t len = 0;
    if (device_inspect_format) {
        len = device_inspect_format(tmp, DEVICE_INSPECT_MAX_TEXT);
    } else {
        int n = snprintf(tmp, DEVICE_INSPECT_MAX_TEXT, "Version: 1\nsummary buses=0 devices=0\n");
        len = (n > 0) ? (size_t)n : 0u;
    }

    struct procfs_snapshot *s = kmalloc(sizeof(*s) + len + 1u);
    if (!s) {
        kfree(tmp);
        return -ENOMEM;
    }
    if (len > 0)
        memcpy(s->data, tmp, len);
    s->data[len] = '\0';
    s->len = len;
    kfree(tmp);
    *out = s;
    return 0;
}

static int build_block(struct procfs_snapshot **out)
{
    struct procfs_block_entry *entries =
        kmalloc(sizeof(*entries) * PROCFS_BLOCK_SNAP_MAX);
    if (!entries)
        return -ENOMEM;

    int cnt = 0;
    if (block_snapshot_procfs)
        cnt = block_snapshot_procfs(entries, PROCFS_BLOCK_SNAP_MAX);
    if (cnt < 0) {
        kfree(entries);
        return cnt;
    }

    struct procfs_snapshot *s = kmalloc(sizeof(*s) + PROCFS_BLOCK_CAP);
    if (!s) {
        kfree(entries);
        return -ENOMEM;
    }

    int n = procfs_fmt_block(entries, (size_t)cnt, s->data, PROCFS_BLOCK_CAP);
    kfree(entries);
    if (n < 0) {
        kfree(s);
        return n;
    }
    s->len = (size_t)n;
    *out = s;
    return 0;
}

static int build_mounts(struct procfs_snapshot **out)
{
    struct procfs_mount_entry *entries =
        kmalloc(sizeof(*entries) * PROCFS_MOUNTS_SNAP_MAX);
    if (!entries)
        return -ENOMEM;

    int cnt = 0;
    if (vfs_snapshot_procfs_mounts)
        cnt = vfs_snapshot_procfs_mounts(entries, PROCFS_MOUNTS_SNAP_MAX);
    if (cnt < 0) {
        kfree(entries);
        return cnt;
    }

    struct procfs_snapshot *s = kmalloc(sizeof(*s) + PROCFS_MOUNTS_CAP);
    if (!s) {
        kfree(entries);
        return -ENOMEM;
    }

    int n = procfs_fmt_mounts(entries, (size_t)cnt, s->data, PROCFS_MOUNTS_CAP);
    kfree(entries);
    if (n < 0) {
        kfree(s);
        return n;
    }
    s->len = (size_t)n;
    *out = s;
    return 0;
}

// ── Legacy no-file_t node read (Task 1 contract fallback) ─────────
// A direct vfs_lookup + vfs_read on the node — kernel-internal readers,
// the KERNEL_SELFTEST procfs case — never runs the open_file hook, and
// "无 hook 走旧 node read" keeps that path legal.  Regenerate CURRENT
// content here through the SAME snapshot producers the open_file hook
// uses, so there is exactly one source of formatting truth (the
// per-open stable snapshot remains the primary path for fd reads).
// Returns bytes written, or a negative errno (-ENOENT for a vanished
// status PID, -EOVERFLOW if the text exceeds cap).
int procfs_generate_node(uint32_t type, uint32_t pid, char *buf, size_t cap)
{
    if (!buf || cap == 0)
        return -EINVAL;

    struct procfs_snapshot *s = NULL;
    int rc;
    switch (type) {
    case PROCFS_TYPE_STATUS:
        rc = build_status(pid, &s);
        break;
    case PROCFS_TYPE_PID_STAT:
        rc = build_pid_stat(pid, &s);
        break;
    case PROCFS_TYPE_CMDLINE:
        rc = build_cmdline(pid, &s);
        break;
    case PROCFS_TYPE_STAT:
        rc = build_stat(&s);
        break;
    case PROCFS_TYPE_CPUINFO:
        rc = build_cpuinfo(&s);
        break;
    case PROCFS_TYPE_CPUFREQ:
        rc = build_cpufreq(&s);
        break;
    case PROCFS_TYPE_THERMAL:
        rc = build_thermal(&s);
        break;
    case PROCFS_TYPE_MEMINFO:
        rc = build_meminfo(&s);
        break;
    case PROCFS_TYPE_DEVICES:
        rc = build_devices(&s);
        break;
    case PROCFS_TYPE_BLOCK:
        rc = build_block(&s);
        break;
    case PROCFS_TYPE_MOUNTS:
        rc = build_mounts(&s);
        break;
    default:
        return -EINVAL;
    }
    if (rc < 0)
        return rc;

    /* Node reads return bytes, without the formatter's trailing NUL. */
    if (s->len > cap) {
        kfree(s);
        return -EOVERFLOW;
    }
    memcpy(buf, s->data, s->len);
    int n = (int)s->len;
    kfree(s);
    return n;
}

// ── Per-file snapshot lifecycle hooks (spec §6, Task 1 plumbing) ──

int procfs_open_file(struct file *f)
{
    if (!f || !f->node)
        return -EINVAL;

    uint32_t type = PROCFS_TYPE(f->node->fs_data);
    uint32_t pid  = PROCFS_PID(f->node->fs_data);

    /* "self" sentinel resolves to the current task's PID */
    if (pid == PROCFS_PID_SELF) {
        task_t *cur = current;
        if (!cur)
            return -ENOENT;
        pid = (uint32_t)cur->pid;
    }

    struct procfs_snapshot *s = NULL;
    int rc;
    switch (type) {
    case PROCFS_TYPE_STATUS:
        rc = build_status(pid, &s);
        break;
    case PROCFS_TYPE_PID_STAT:
        rc = build_pid_stat(pid, &s);
        break;
    case PROCFS_TYPE_CMDLINE:
        rc = build_cmdline(pid, &s);
        break;
    case PROCFS_TYPE_MAPS:
        rc = build_maps(pid, &s);
        break;
    case PROCFS_TYPE_STAT:
        rc = build_stat(&s);
        break;
    case PROCFS_TYPE_CPUINFO:
        rc = build_cpuinfo(&s);
        break;
    case PROCFS_TYPE_CPUFREQ:
        rc = build_cpufreq(&s);
        break;
    case PROCFS_TYPE_THERMAL:
        rc = build_thermal(&s);
        break;
    case PROCFS_TYPE_MEMINFO:
        rc = build_meminfo(&s);
        break;
    case PROCFS_TYPE_DEVICES:
        rc = build_devices(&s);
        break;
    case PROCFS_TYPE_BLOCK:
        rc = build_block(&s);
        break;
    case PROCFS_TYPE_MOUNTS:
        rc = build_mounts(&s);
        break;
    case PROCFS_TYPE_DMESG: {
        struct klog_reader *r = kmalloc(sizeof(*r));
        if (!r)
            return -ENOMEM;
        klog_reader_init(r);
        f->fs_private = r;
        return 0;
    }
#ifdef CONFIG_KERNEL_EVENT_TRACE
    case PROCFS_TYPE_TRACE: {
        /* sys_open_at already vetted the flags; vet them again for
         * kernel-internal opens.  The snapshot is attached only once it
         * is complete, so a failed open leaves nothing to release. */
        int rc = procfs_trace_open_check(f->node, f->flags);
        if (rc)
            return rc;
        struct event_snapshot *snap = NULL;
        rc = event_snapshot_create(&snap);
        if (rc)
            return rc;
        f->fs_private = snap;
        return 0;
    }
#endif
    default:
        /* fd entries keep the legacy regenerate-per-read path. */
        return 0;
    }

    if (rc < 0)
        return rc;   /* nothing attached — release stays a no-op */
    f->fs_private = s;
    return 0;
}

int64_t procfs_read_file(struct file *f, uint64_t offset,
                         uint64_t size, void *buffer)
{
    if (!f || !f->node || !buffer)
        return -EINVAL;

    if (PROCFS_TYPE(f->node->fs_data) == PROCFS_TYPE_DMESG) {
        struct klog_reader *r = (struct klog_reader *)f->fs_private;
        if (!r)
            return -EINVAL;
        return klog_reader_read(r, (char *)buffer, (size_t)size);
    }
#ifdef CONFIG_KERNEL_EVENT_TRACE
    if (procfs_is_trace_node(f->node)) {
        struct event_snapshot *snap = f->fs_private;
        if (!snap)
            return -EINVAL;
        return event_snapshot_read(snap, offset, size, buffer);
    }
#endif

    struct procfs_snapshot *s = (struct procfs_snapshot *)f->fs_private;
    if (!s)
        return vfs_read(f->node, offset, size, buffer);  /* legacy nodes */

    if (offset >= s->len)
        return 0;                       /* stable EOF */
    uint64_t n = s->len - offset;
    if (n > size)
        n = size;
    memcpy(buffer, s->data + offset, n);
    return (int64_t)n;
}

void procfs_release_file(struct file *f)
{
    if (!f)
        return;
    /* A failed open left nothing attached: this must be a safe no-op,
     * never a double free. */
#ifdef CONFIG_KERNEL_EVENT_TRACE
    if (procfs_is_trace_node(f->node)) {
        struct event_snapshot *snap = f->fs_private;
        f->fs_private = NULL;
        event_snapshot_destroy(snap);
        return;
    }
#endif
    if (f->fs_private) {
        kfree(f->fs_private);
        f->fs_private = NULL;
    }
}

// ── /proc root task-range readdir (spec §5.2) ─────────────────────
// One traversal under task_list_lock: a task deleted concurrently is
// unlinked under the same lock, so the scan can never step on freed
// task memory.  Across calls the scan is still dynamic — entries may
// appear/disappear between two readdir calls; user space dedups by PID
// and accepts next-cycle backfill.
int procfs_readdir_tasks(uint64_t index, struct vfs_dirent *entry,
                         uint64_t base)
{
    if (!entry || index < base)
        return -EINVAL;

    uint64_t kidx = index - base;
    int found = 0;

    uint64_t tl_flags = spin_lock_irqsave(&task_list_lock);
    list_t *pos = init_task_union.task.list.next;
    while (pos != &init_task_union.task.list) {
        task_t *t = container_of(pos, task_t, list);
        pos = pos->next;
        /* Zombies keep their task_struct until reaped and stay listed
         * (spec §5.2: default list shows the existing procfs range,
         * including zombies). */
        if (t->pid > 0 && !(t->flags & PF_KTHREAD)) {
            if (kidx == 0) {
                char name[32];
                int n = snprintf(name, sizeof(name), "%d", (int)t->pid);
                memcpy(entry->name, name, (size_t)n + 1);
                entry->type = VFS_DIR;
                entry->size = 0;
                entry->ino  = (uint32_t)(uintptr_t)PROCFS_ENCODE(
                    PROCFS_TYPE_PID_DIR, (uint32_t)t->pid);
                found = 1;
                break;
            }
            kidx--;
        }
    }
    spin_unlock_irqrestore(&task_list_lock, tl_flags);

    if (!found)
        entry->name[0] = '\0';
    return 0;
}
