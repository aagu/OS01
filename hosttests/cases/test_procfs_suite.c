/* @os01-test
 * id: test_procfs_suite
 * layer: host
 * subsystem: monitor
 * timing: strict
 * tier: pr
 * link: procfs-suite
 * framework: none
 * scenarios: [monitor.procfs.host, fs.procfs.stat.dynamic, userland.lsblk.basic]
 */
/*
 * test_monitor_procfs.c — task identity + procfs snapshot producers
 *
 * Monitor plan Task 4 / monitor design spec §5.1, §5.2, §6
 * (docs/superpowers/specs/2026-10-09-monitor-design.md):
 *   - identity: fork assigns a fresh birth_id + zero runtime_ticks and
 *     copies ONLY the parent's comm; exec success renames comm to the
 *     basename and touches nothing else; exec failure keeps the old
 *     comm (production kernel/sched/identity.c, driven directly);
 *   - Name encoding (spec §6): 63 non-printable bytes → exactly 252
 *     encoded bytes on one line; backslash doubles; printable ASCII
 *     (incl. ':') verbatim; \xHH for everything else; one byte short
 *     of the reserved capacity → -EOVERFLOW;
 *   - status format: Version + SampleNs plus the new BirthId/StartNs/
 *     RuntimeTicks keys, existing fields kept, Name always one line;
 *   - stat/meminfo/thermal formats: Version: 1 + SampleNs everywhere,
 *     meminfo keeps kB, stat reports valid=0 cores instead of
 *     fabricating busy/idle, thermal weak defaults are
 *     unsupported/backend_unavailable/none and the reason table covers
 *     every enum value;
 *   - snapshot lifecycle: a status snapshot opened before the task
 *     disappears stays byte-stable across segmented reads after the
 *     task is deleted + poisoned + freed (no UAF, stable EOF); a
 *     vanished PID reopens as -ENOENT;
 *   - rollback: allocation failure at open → -ENOMEM with nothing
 *     attached and no leaked buffer; formatting overflow → -EOVERFLOW;
 *   - readdir: the PID range takes task_list_lock (observed via the
 *     lock hook), a concurrently deleted task (delete wins the same
 *     lock, memory poisoned) is never listed nor dereferenced, and a
 *     TASK_ZOMBIE task stays listed.
 *
 * Build: the PRODUCTION kernel/fs/procfs_snap.c, kernel/fs/procfs_fmt.c,
 * kernel/sched/identity.c and kernel/driver/thermal.c are host-compiled
 * via mock/procfs_test_runtime.h (test-controlled task list, clock,
 * kmalloc fail injection, lock observation hook).  sched_accounting_read
 * and pmm_get_stats are fixture stubs here: the real accounting.c and
 * pmm.c units have their own Task-2/Task-3 harnesses.
 */

#include "test_framework.h"

#define HOSTTEST_SUITE_ID "hosttests"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <fs/procfs.h>
#include <fs/procfs_fmt.h>
#include <fs/file.h>
#include <fs/vfs.h>
#include <sched/accounting.h>
#include <arch/thermal.h>
#include <arch/cpufreq.h>
#include <memory/pmm.h>

/* Protocol-budget pin shared with user/monitor/collect.h; drift here would
 * silently change the /proc/cpufreq read cap. */
_Static_assert(PROCFS_CPUFREQ_HDR_CAP == 192u, "cpufreq header cap");
_Static_assert(PROCFS_CPUFREQ_LINE_CAP == 256u, "cpufreq line cap");
_Static_assert(PROCFS_CPUFREQ_CAP == 16576u, "cpufreq total cap");

/* Included explicitly because the test TU does not preinclude it; the
 * production TUs get it via -include on the Makefile rule. */
#include "../mock/procfs_test_runtime.h"
#include "../mock/test_cpu_capacity.h"

/* ── Controlled runtime surface (declared in procfs_test_runtime.h) ── */

procfs_test_task_union_t procfs_test_init_task_union;
spinlock_T task_list_lock = SPINLOCK_INIT;
task_t *procfs_test_current;
uint64_t procfs_test_now_ns_storage;

/* P3 §3.3.3: build_stat() sizes /proc/stat by the published CPU count.
 * Keep the fixture at the compile-time scale so the existing node-read
 * byte expectations are unchanged. */
uint32_t num_cpus = 8;

/* Controlled monotonic clock for the production objects (identity.c
 * start_ns, snapshot sample times). */
uint64_t arch_clocksource_read_ns(void)
{
    return procfs_test_now_ns_storage;
}

/* ── kmalloc/kfree: counting + fail injection ──────────────────────── */

static long kmalloc_balance;
static int kmalloc_fail_after;   /* <0 never fail; 0 fail now; n>0 after n */

void *kmalloc(size_t size)
{
    if (kmalloc_fail_after == 0) return NULL;
    if (kmalloc_fail_after > 0) kmalloc_fail_after--;
    void *p = malloc(size ? size : 1);
    if (p) kmalloc_balance++;
    return p;
}

/* thermal_subsys_init() allocates its per-CPU cache with kzalloc (P3).
 * It is a persistent boot-time allocation the production path never
 * frees, so it stays outside the transient snapshot balance counter
 * (the fixture must still see 0 outstanding snapshots at the end). */
void *kzalloc(size_t size)
{
    return calloc(1, size ? size : 1);
}

size_t kfree(void *ptr)
{
    if (ptr) { free(ptr); kmalloc_balance--; }
    return 0;
}

/* ── Stubbed data sources (real units covered by Tasks 2/3) ────────── */

static struct pmm_stats test_pmm_stats;

void pmm_get_stats(struct pmm_stats *out)
{
    *out = test_pmm_stats;
}

static struct cpu_usage_snapshot acct_snap[TEST_MAX_CPUS];

int sched_accounting_read(unsigned cpu, struct cpu_usage_snapshot *out)
{
    if (!out || cpu >= num_cpus)
        return -EINVAL;
    *out = acct_snap[cpu];
    return 0;
}

struct sched_cpu_capacity_info {
    uint32_t online;
    uint32_t capacity;
    uint32_t tier;
    uint32_t arch_id;
};

static struct sched_cpu_capacity_info test_cap_info[TEST_MAX_CPUS];
static bool test_cap_asymmetric = false;
static uint32_t test_cap_min = 1024u;
static uint32_t test_cap_max = 1024u;

bool sched_is_asymmetric(void) { return test_cap_asymmetric; }
uint32_t sched_capacity_max(void) { return test_cap_max; }
uint32_t sched_capacity_min(void) { return test_cap_min; }

int sched_capacity_read_cpu(uint32_t cpu, struct sched_cpu_capacity_info *out)
{
    if (!out || cpu >= num_cpus)
        return -EINVAL;
    *out = test_cap_info[cpu];
    return 0;
}

/* vfs_read fallback (legacy nodes): must NOT be reached by the four
 * statistics nodes — counted so the fixture can assert that. */
static int vfs_read_calls;

int vfs_read(vfs_node_t *node, uint64_t offset, uint64_t size, void *buffer)
{
    (void)node; (void)offset; (void)size; (void)buffer;
    vfs_read_calls++;
    return -EIO;
}

static const char *mock_maps_text;
static int mock_maps_rc;
static int mock_maps_calls;
static int mock_maps_last_pid;

int procfs_generate_maps(int pid, char *buf, int bufsz)
{
    mock_maps_calls++;
    mock_maps_last_pid = pid;
    if (mock_maps_rc < 0)
        return mock_maps_rc;
    if (!buf || bufsz <= 0)
        return -EINVAL;
    if (!mock_maps_text) {
        buf[0] = '\0';
        return 0;
    }
    size_t len = strlen(mock_maps_text);
    if (len >= (size_t)bufsz)
        len = (size_t)(bufsz - 1);
    memcpy(buf, mock_maps_text, len);
    buf[len] = '\0';
    return (int)len;
}

/* ── Lock observation + simulated concurrent delete ─────────────────
 * Fires on EVERY irqsave acquisition (weak hook from the spinlock
 * stub).  When lock_delete_target is set, the "other CPU" wins the
 * task_list_lock race: it unlinks the task, POISONS the memory and
 * frees it — the reader holding/awaiting the lock must never touch it. */

static unsigned long lock_acquires;
static task_t *lock_delete_target;

void poll_test_spinlock_acquire(spinlock_T *lock)
{
    lock_acquires++;
    if (lock == &task_list_lock && lock_delete_target) {
        task_t *t = lock_delete_target;
        lock_delete_target = NULL;
        list_del(&t->list);
        memset(t, 0xAB, sizeof(*t));   /* poison */
        free(t);
        kmalloc_balance--;             /* was kmalloc'd by the fixture */
    }
}

/* ── Fixture task list helpers ─────────────────────────────────────── */

/* the .bss list head is garbage until initialized once */
static void fixture_task_list_ensure_init(void)
{
    static int list_ready;
    if (!list_ready) {
        list_init(&procfs_test_init_task_union.task.list);
        list_ready = 1;
    }
}

static task_t *fixture_task_add(int64_t pid, const char *comm, int64_t state)
{
    fixture_task_list_ensure_init();
    task_t *t = calloc(1, sizeof(*t));
    assert_not_null(t);
    t->pid = pid;
    t->state = state;
    t->priority = 5;
    t->cpu = 0;
    snprintf(t->comm, TASK_COMM_LEN, "%s", comm);
    list_init(&t->list);
    uint64_t fl = spin_lock_irqsave(&task_list_lock);
    list_add_to_before(&init_task_union.task.list, &t->list);
    spin_unlock_irqrestore(&task_list_lock, fl);
    kmalloc_balance++;   /* freed via free() in the hook / reset */
    return t;
}

static void fixture_task_list_reset(void)
{
    fixture_task_list_ensure_init();
    list_t *pos = procfs_test_init_task_union.task.list.next;
    while (pos != &procfs_test_init_task_union.task.list) {
        task_t *t = container_of(pos, task_t, list);
        pos = pos->next;
        free(t);
        kmalloc_balance--;
    }
    list_init(&procfs_test_init_task_union.task.list);
    lock_delete_target = NULL;
}

/* ── Snapshot-file plumbing: a bare vfs node + file_t carrying the
 * real procfs hooks, mirroring what SYS_open's FD_VFS branch builds. ── */

static const vfs_file_ops_t procfs_hook_fops = {
    .open_file    = procfs_open_file,
    .read_file    = procfs_read_file,
    .release_file = procfs_release_file,
};

static void test_node_init(struct vfs_node *n, uint32_t type, uint32_t pid)
{
    memset(n, 0, sizeof(*n));
    n->type = VFS_FILE;
    n->f_ops = &procfs_hook_fops;
    n->fs_data = PROCFS_ENCODE(type, pid);
    n->refcount = 1;
}

static void test_file_init(file_t *f, struct vfs_node *n)
{
    memset(f, 0, sizeof(*f));
    f->type = FD_VFS;
    f->node = n;
    f->flags = 0;   /* O_RDONLY */
}

/* Snapshot of a whole open file (single read). */
static int64_t snapshot_read_all(file_t *f, char *buf, size_t bufsz)
{
    return procfs_read_file(f, 0, bufsz, buf);
}

static int count_bytes(const char *s, size_t len, char c)
{
    int n = 0;
    for (size_t i = 0; i < len; i++)
        if (s[i] == c) n++;
    return n;
}

static long balance_at_test_start;

/* Fixture-local capacities mirroring procfs_snap.c (status >= 4096 per
 * brief Step 4; the others are their open-time caps). */
#define T_STATUS_CAP  4096
#define T_THERMAL_CAP 512
#define T_MEMINFO_CAP 512

extern void thermal_test_reset(void);

static void test_setup(void)
{
    num_cpus = 8;
    test_cap_asymmetric = false;
    test_cap_min = 1024u;
    test_cap_max = 1024u;
    for (uint32_t i = 0; i < TEST_MAX_CPUS; i++) {
        test_cap_info[i].online = 1u;
        test_cap_info[i].capacity = 1024u;
        test_cap_info[i].tier = 0u;
        test_cap_info[i].arch_id = 0u;
    }
    thermal_test_reset();
    fixture_task_list_reset();
    spin_init(&task_list_lock);
    procfs_test_current = NULL;
    procfs_test_now_ns_storage = 1000;
    /* kmalloc_balance deliberately accumulates across tests — the final
     * test_malloc_balance_zero case requires every test to release what
     * it opened. */
    kmalloc_fail_after = -1;
    vfs_read_calls = 0;
    lock_acquires = 0;
    memset(&test_pmm_stats, 0, sizeof(test_pmm_stats));
    memset(acct_snap, 0, sizeof(acct_snap));
    mock_maps_text = NULL;
    mock_maps_rc = 0;
    mock_maps_calls = 0;
    mock_maps_last_pid = 0;
    balance_at_test_start = 0;
}

/* ── 1. Identity: fork birth/runtime/comm + exec rename ────────────── */

static void case_test_identity_birth_runtime_comm(void)
{
    test_setup();

    task_t parent, child_a, child_b;
    memset(&parent, 0, sizeof(parent));
    memset(&child_a, 0, sizeof(child_a));
    memset(&child_b, 0, sizeof(child_b));

    task_comm_set(&parent, "ash");
    parent.runtime_ticks = 55;      /* parent has been running */
    parent.birth_id = task_next_birth_id();
    parent.start_ns = 5;

    procfs_test_now_ns_storage = 4321;

    /* The fork path: identity init pre-publication, then comm inherit
     * under task_list_lock. */
    task_identity_init(&child_a, NULL);
    task_identity_init(&child_b, NULL);

    assert_true(child_a.birth_id != parent.birth_id &&
                child_a.runtime_ticks == 0);
    assert_true(child_b.birth_id != child_a.birth_id);
    assert_true(child_a.birth_id > parent.birth_id);
    assert_true(child_b.birth_id > child_a.birth_id);
    assert_eq(child_a.start_ns, 4321);
    assert_eq(child_a.runtime_ticks, 0);
    assert_eq(child_b.runtime_ticks, 0);

    /* birth ids are globally sequential */
    uint64_t b1 = task_next_birth_id();
    uint64_t b2 = task_next_birth_id();
    assert_eq(b2, b1 + 1);

    /* fork copies comm — and ONLY comm */
    task_comm_inherit(&child_a, &parent);
    assert_str_eq(child_a.comm, "ash");
    assert_true(child_a.birth_id != parent.birth_id);
    assert_true(child_a.start_ns != parent.start_ns);
    assert_eq(child_a.runtime_ticks, 0);

    /* inherit always leaves a terminated comm, even at the cap */
    char longname[TASK_COMM_LEN + 16];
    memset(longname, 'x', sizeof(longname));
    task_t longparent;
    memset(&longparent, 0, sizeof(longparent));
    memcpy(longparent.comm, longname, sizeof(longparent.comm));
    longparent.comm[TASK_COMM_LEN - 1] = '\0';
    task_comm_inherit(&child_b, &longparent);
    assert_eq(strlen(child_b.comm), TASK_COMM_LEN - 1);
    assert_eq(child_b.comm[TASK_COMM_LEN - 1], '\0');
}

static void case_test_exec_comm_lifecycle(void)
{
    test_setup();

    task_t t;
    memset(&t, 0, sizeof(t));
    task_identity_init(&t, "old");
    uint64_t birth = t.birth_id;
    uint64_t start = t.start_ns;
    t.runtime_ticks = 9;

    /* failure paths keep the old name */
    assert_eq(task_comm_apply_exec(&t, NULL), -EINVAL);
    assert_str_eq(t.comm, "old");
    assert_eq(task_comm_apply_exec(&t, ""), -EINVAL);
    assert_str_eq(t.comm, "old");
    assert_eq(task_comm_apply_exec(&t, "/"), -EINVAL);
    assert_str_eq(t.comm, "old");

    /* success changes ONLY comm */
    assert_eq(task_comm_apply_exec(&t, "/bin/busybox"), 0);
    assert_str_eq(t.comm, "busybox");
    assert_eq(t.birth_id, birth);
    assert_eq(t.start_ns, start);
    assert_eq(t.runtime_ticks, 9);

    /* basename semantics */
    assert_eq(task_comm_apply_exec(&t, "/a/b/c"), 0);
    assert_str_eq(t.comm, "c");
    assert_eq(task_comm_apply_exec(&t, "plain"), 0);
    assert_str_eq(t.comm, "plain");

    /* >63-byte basename truncates to the comm cap, still terminated */
    char longpath[128];
    memset(longpath, 'y', sizeof(longpath));
    memcpy(longpath, "/bin/", 5);
    longpath[sizeof(longpath) - 1] = '\0';
    assert_eq(task_comm_apply_exec(&t, longpath), 0);
    assert_eq(strlen(t.comm), TASK_COMM_LEN - 1);
    assert_eq(t.comm[TASK_COMM_LEN - 1], '\0');
}

/* ── 2. Name encoding (spec §6) ────────────────────────────────────── */

static void case_test_name_encoding(void)
{
    test_setup();

    /* 63 non-printable bytes → 252 encoded bytes, single line */
    char comm[PROCFS_COMM_MAX];
    for (int i = 0; i < 63; i++)
        comm[i] = (char)(0x01 + (i % 31));   /* 0x01..0x1f: all control */
    comm[63] = '\0';

    char out[PROCFS_NAME_ENC_MAX];
    int encoded_name_len = procfs_encode_name(comm, out, sizeof(out));
    assert_eq(encoded_name_len, 252);
    assert_eq(out[252], '\0');
    for (int i = 0; i < encoded_name_len; i++)
        assert_true(out[i] != '\n' && out[i] != '\0');

    /* one byte short of the reserved capacity → -EOVERFLOW */
    char small[PROCFS_NAME_ENC_MAX - 1];
    assert_eq(procfs_encode_name(comm, small, sizeof(small)), -EOVERFLOW);

    /* backslash doubles; printable ASCII (incl. ':') verbatim */
    assert_eq(procfs_encode_name("a\\b", out, sizeof(out)), 4);
    assert_mem_eq(((char[]){'a', 0x5c, 0x5c, 'b'}), out, 4);

    assert_eq(procfs_encode_name("mon:itor x", out, sizeof(out)), 10);
    assert_str_eq(out, "mon:itor x");

    /* newline (and any other control byte) encodes as \xHH */
    assert_eq(procfs_encode_name("a\nb", out, sizeof(out)), 6);
    assert_mem_eq(((char[]){'a', 0x5c, 'x', '0', 'a', 'b'}), out, 6);
    assert_true(count_bytes(out, 6, '\n') == 0);

    /* 0x7f (DEL) is outside 0x20–0x7e → escaped */
    char del[2] = { (char)0x7f, '\0' };
    assert_eq(procfs_encode_name(del, out, sizeof(out)), 4);
    assert_mem_eq(((char[]){0x5c, 'x', '7', 'f'}), out, 4);

    /* space is printable → verbatim */
    assert_eq(procfs_encode_name("a b", out, sizeof(out)), 3);

    assert_eq(procfs_encode_name(NULL, out, sizeof(out)), -EINVAL);
    assert_eq(procfs_encode_name("x", NULL, sizeof(out)), -EINVAL);
}

/* ── 3. status format ──────────────────────────────────────────────── */

static void case_test_status_format(void)
{
    test_setup();

    struct procfs_task_snap s;
    memset(&s, 0, sizeof(s));
    s.pid = 42; s.ppid = 3;
    s.birth_id = 105;
    s.start_ns = 18000000000ULL;
    s.sample_ns = 23500000000ULL;
    s.runtime_ticks = 27;
    s.utime_ticks = 19;
    s.stime_ticks = 8;
    s.sig_pnd = 0x2ULL;
    s.sig_blk = 0x4000ULL;
    s.sig_ign = 0x10000ULL;
    s.sig_cgt = 0x1ULL;
    s.pgrp = 40;
    s.sid = 39;
    s.last_cpu = 1;
    s.priority = 5;
    s.state_c = 'R';
    strcpy(s.comm, "mon\nitor");       /* newline must stay inside line 2 */

    char buf[T_STATUS_CAP];
    int n = procfs_fmt_status(&s, buf, sizeof(buf));
    assert_true(n > 0);
    buf[n] = '\0';

    /* Version + SampleNs on every statistics file; identity block */
    assert_true(strstr(buf, "Version:\t1\n") == buf);
    assert_true(strstr(buf, "Name:\tmon\\x0aitor\n") != NULL);
    assert_true(strstr(buf, "Pid:\t42\n") != NULL);
    assert_true(strstr(buf, "PPid:\t3\n") != NULL);
    assert_true(strstr(buf, "State:\tR\n") != NULL);
    assert_true(strstr(buf, "CPU:\t1\n") != NULL);
    assert_true(strstr(buf, "Priority:\t5\n") != NULL);
    assert_true(strstr(buf, "BirthId:\t105\n") != NULL);
    assert_true(strstr(buf, "StartNs:\t18000000000\n") != NULL);
    assert_true(strstr(buf, "SampleNs:\t23500000000\n") != NULL);
    assert_true(strstr(buf, "RuntimeTicks:\t27\n") != NULL);
    assert_true(strstr(buf, "UTimeTicks:\t19\n") != NULL);
    assert_true(strstr(buf, "STimeTicks:\t8\n") != NULL);
    assert_true(strstr(buf, "SigPnd:\t0000000000000002\n") != NULL);
    assert_true(strstr(buf, "SigBlk:\t0000000000004000\n") != NULL);
    assert_true(strstr(buf, "SigIgn:\t0000000000010000\n") != NULL);
    assert_true(strstr(buf, "SigCgt:\t0000000000000001\n") != NULL);

    /* exactly one line per key: the newline in comm never leaks */
    assert_eq(count_bytes(buf, (size_t)n, '\n'), 17);

    /* overflow → -EOVERFLOW, never silent truncation */
    char tiny[16];
    assert_eq(procfs_fmt_status(&s, tiny, sizeof(tiny)), -EOVERFLOW);
    assert_eq(procfs_fmt_status(NULL, buf, sizeof(buf)), -EINVAL);

    /* /proc/<pid>/stat format */
    char sbuf[512];
    int sn = procfs_fmt_pid_stat(&s, sbuf, sizeof(sbuf));
    assert_true(sn > 0);
    sbuf[sn] = '\0';
    assert_true(strstr(sbuf, "42 (mon\\x0aitor) R 3 40 39 0 -1 0 0 0 0 0 19 8 0 0 5 0 1 0 1800 0 0\n") == sbuf);
    assert_eq(procfs_fmt_pid_stat(&s, tiny, sizeof(tiny)), -EOVERFLOW);
    assert_eq(procfs_fmt_pid_stat(NULL, sbuf, sizeof(sbuf)), -EINVAL);
}

/* ── 4. stat format + flexible-tail capacity ─────────────────────────
 * The snapshot tail is a flexible array now (§3.3.3); the fixture owns
 * 65 real trailing slots and checks capacity + buffer boundaries instead
 * of the old "ncpu > fixed capacity is rejected" rule. */
#define STAT_TEST_SLOTS 65u

static struct procfs_stat_snap *stat_snap_alloc(uint32_t slots)
{
    return calloc(1, sizeof(struct procfs_stat_snap) +
                     (size_t)slots * sizeof(struct procfs_stat_cpu));
}

static void case_test_stat_format(void)
{
    test_setup();

    struct procfs_stat_snap *s = stat_snap_alloc(STAT_TEST_SLOTS);
    assert_true(s != NULL);
    if (!s)
        return;

    s->sample_ns = 23500000000ULL;
    s->ncpu = 2;
    s->cpu[0].online = 1; s->cpu[0].valid = 1; s->cpu[0].tick_hz = 100;
    s->cpu[0].epoch = 1; s->cpu[0].busy_ticks = 1200; s->cpu[0].idle_ticks = 1150;
    s->cpu[1].online = 1; /* valid=0: timer never started — unavailable */

    char buf[1024];
    int n = procfs_fmt_stat(s, buf, sizeof(buf));
    assert_true(n > 0);
    buf[n] = '\0';
    assert_true(strstr(buf, "Version:\t1\n") == buf);
    assert_true(strstr(buf, "SampleNs:\t23500000000\n") != NULL);
    assert_true(strstr(buf, "TickHz:\t100\n") != NULL);
    assert_true(strstr(buf,
        "cpu0:\tonline=1 valid=1 epoch=1 busy=1200 idle=1150\n") != NULL);
    assert_true(strstr(buf,
        "cpu1:\tonline=1 valid=0 epoch=0 busy=0 idle=0\n") != NULL);

    /* Every slot up to the eight-core fixture scale renders. */
    s->ncpu = 8u;
    n = procfs_fmt_stat(s, buf, sizeof(buf));
    assert_true(n > 0);
    buf[n] = '\0';
    char key[32];
    snprintf(key, sizeof(key), "cpu%u:", 7u);
    assert_true(strstr(buf, key) != NULL);

    assert_eq(procfs_fmt_stat(s, buf, 8), -EOVERFLOW);

    /* 65-core capacity: the formatter has no compile-time upper bound;
     * the caller's buffer is the only limit. */
    s->ncpu = STAT_TEST_SLOTS;
    s->cpu[STAT_TEST_SLOTS - 1].online = 1;
    s->cpu[STAT_TEST_SLOTS - 1].valid = 1;
    s->cpu[STAT_TEST_SLOTS - 1].epoch = 65;
    size_t cap = PROCFS_STAT_HDR_CAP +
                 (size_t)STAT_TEST_SLOTS * PROCFS_STAT_LINE_CAP;
    char *big = malloc(cap);
    assert_true(big != NULL);
    if (big) {
        n = procfs_fmt_stat(s, big, cap);
        assert_true(n > 0);
        if (n > 0) {
            big[n] = '\0';
            snprintf(key, sizeof(key), "cpu%u:", STAT_TEST_SLOTS - 1);
            assert_true(strstr(big, key) != NULL);
            assert_true(strstr(big, "epoch=65") != NULL);
        }
        free(big);
    }

    /* A buffer sized exactly to the text is one byte short (no room for
     * the terminator): still -EOVERFLOW, never silent truncation. */
    s->ncpu = 1;
    n = procfs_fmt_stat(s, buf, sizeof(buf));
    assert_true(n > 0);
    if (n > 0)
        assert_eq(-EOVERFLOW, procfs_fmt_stat(s, buf, (size_t)n));

    free(s);
}

/* ── 5. thermal weak defaults + fixed reason table ─────────────────── */

static void case_test_thermal_weak_defaults_and_reason_table(void)
{
    test_setup();

    /* Pre-init read: weak default, never a fabricated temperature */
    struct thermal_sample s;
    thermal_read(0, &s);
    assert_eq(s.state, THERMAL_UNSUPPORTED);
    assert_eq(s.reason, THERMAL_REASON_BACKEND_UNAVAILABLE);
    assert_eq(s.source, THERMAL_SOURCE_NONE);
    assert_eq(s.cpu_id, 0);

    /* Init publishes the same weak-default group into the cache (the
     * cache's sampled_ns is taken at publish time) */
    procfs_test_now_ns_storage = 55555;
    assert_eq(thermal_subsys_init(), 0);
    thermal_read(0, &s);
    assert_eq(s.state, THERMAL_UNSUPPORTED);
    assert_eq(s.reason, THERMAL_REASON_BACKEND_UNAVAILABLE);
    assert_eq(s.source, THERMAL_SOURCE_NONE);
    assert_eq(s.sampled_ns, 55555);

    /* Out-of-range CPU: weak default, no cache access */
    thermal_read(num_cpus, &s);
    assert_eq(s.state, THERMAL_UNSUPPORTED);
    assert_eq(s.reason, THERMAL_REASON_BACKEND_UNAVAILABLE);

    /* Fixed reason table: every enum value maps to its exact string */
    static const char *expect[] = {
        "none", "backend_unavailable", "hypervisor", "vendor", "no_dts",
        "model", "not_ready", "worker_start", "msr", "target", "reading",
    };
    for (uint32_t r = 0; r <= THERMAL_REASON_READING; r++)
        assert_str_eq(expect[r], procfs_thermal_reason_str(r));
    assert_str_eq("unknown", procfs_thermal_reason_str(999));

    /* format: unsupported sample shows State/Reason/Source/SampleNs */
    struct procfs_thermal_snap ts;
    memset(&ts, 0, sizeof(ts));
    ts.state = THERMAL_UNSUPPORTED;
    ts.reason = THERMAL_REASON_BACKEND_UNAVAILABLE;
    ts.source = THERMAL_SOURCE_NONE;
    ts.sampled_ns = 42;
    char buf[T_THERMAL_CAP];
    int n = procfs_fmt_thermal(&ts, buf, sizeof(buf));
    assert_true(n > 0);
    buf[n] = '\0';
    assert_true(strstr(buf, "Version:\t1\n") == buf);
    assert_true(strstr(buf, "State:\tunsupported\n") != NULL);
    assert_true(strstr(buf, "Reason:\tbackend_unavailable\n") != NULL);
    assert_true(strstr(buf, "Source:\tnone\n") != NULL);
    assert_true(strstr(buf, "SampleNs:\t42\n") != NULL);
    assert_true(strstr(buf, "TempMilliC") == NULL);   /* not ok → no temp */

    /* state=ok adds the value + owning CPU */
    ts.state = THERMAL_OK;
    ts.reason = THERMAL_REASON_READING;
    ts.source = THERMAL_SOURCE_CORE_DTS;
    ts.temp_mc = -12500;
    ts.cpu_id = 0;
    n = procfs_fmt_thermal(&ts, buf, sizeof(buf));
    assert_true(n > 0);
    buf[n] = '\0';
    assert_true(strstr(buf, "State:\tok\n") != NULL);
    assert_true(strstr(buf, "Reason:\treading\n") != NULL);
    assert_true(strstr(buf, "Source:\tcore_dts\n") != NULL);
    assert_true(strstr(buf, "TempMilliC:\t-12500\n") != NULL);
    assert_true(strstr(buf, "CpuId:\t0\n") != NULL);

    assert_eq(procfs_fmt_thermal(&ts, buf, 8), -EOVERFLOW);
}

static void case_test_thermal_soc_sensor_and_staleness(void)
{
    test_setup();
    assert_eq(thermal_subsys_init(), 0);

    /* procfs_fmt_thermal formats THERMAL_SOURCE_SOC_SENSOR as soc_sensor */
    struct procfs_thermal_snap ts;
    memset(&ts, 0, sizeof(ts));
    ts.state = THERMAL_OK;
    ts.reason = THERMAL_REASON_NONE;
    ts.source = THERMAL_SOURCE_SOC_SENSOR;
    ts.temp_mc = 48250;
    ts.cpu_id = 0;
    ts.sampled_ns = 1000000000ULL;
    char buf[T_THERMAL_CAP];
    int n = procfs_fmt_thermal(&ts, buf, sizeof(buf));
    assert_true(n > 0);
    buf[n] = '\0';
    assert_true(strstr(buf, "Source:\tsoc_sensor\n") != NULL);
    assert_true(strstr(buf, "TempMilliC:\t48250\n") != NULL);

    /* Publish THERMAL_OK via thermal_publish_sample and test 3s staleness boundary */
    struct thermal_sample pub;
    memset(&pub, 0, sizeof(pub));
    pub.temp_mc = 50150;
    pub.state = THERMAL_OK;
    pub.reason = THERMAL_REASON_NONE;
    pub.source = THERMAL_SOURCE_SOC_SENSOR;
    pub.sampled_ns = UINT64_C(1000000000);
    thermal_publish_sample(0, &pub);

    struct thermal_sample rd;
    procfs_test_now_ns_storage = pub.sampled_ns + THERMAL_STALE_NS;
    thermal_read(0, &rd);
    assert_eq(rd.state, THERMAL_OK);
    assert_eq(rd.source, THERMAL_SOURCE_SOC_SENSOR);
    assert_eq(rd.temp_mc, 50150);

    procfs_test_now_ns_storage = pub.sampled_ns + THERMAL_STALE_NS + 1ULL;
    thermal_read(0, &rd);
    assert_eq(rd.state, THERMAL_STALE);
    assert_eq(rd.source, THERMAL_SOURCE_SOC_SENSOR);

    /* Out-of-range CPU still returns THERMAL_UNSUPPORTED even when cache[0] is OK */
    thermal_read(num_cpus, &rd);
    assert_eq(rd.state, THERMAL_UNSUPPORTED);
    assert_eq(rd.reason, THERMAL_REASON_BACKEND_UNAVAILABLE);
    assert_eq(rd.source, THERMAL_SOURCE_NONE);
    assert_eq(rd.cpu_id, num_cpus);

    /* THERMAL_UNSUPPORTED never degrades to THERMAL_STALE after 10s */
    procfs_test_now_ns_storage = UINT64_C(2000000000);
    thermal_publish(0);
    procfs_test_now_ns_storage = UINT64_C(12000000000);
    thermal_read(0, &rd);
    assert_eq(rd.state, THERMAL_UNSUPPORTED);
    assert_eq(rd.reason, THERMAL_REASON_BACKEND_UNAVAILABLE);
}

/* ── 6. meminfo keeps kB ───────────────────────────────────────────── */

static void case_test_meminfo_format(void)
{
    test_setup();

    struct procfs_meminfo_snap s;
    memset(&s, 0, sizeof(s));
    s.sample_ns = 777;
    s.managed_bytes = 6291456;    /* 6 MiB */
    s.reserved_bytes = 2097152;   /* 2 MiB */
    s.free_bytes = 4194304;       /* 4 MiB */

    char buf[T_MEMINFO_CAP];
    int n = procfs_fmt_meminfo(&s, buf, sizeof(buf));
    assert_true(n > 0);
    buf[n] = '\0';
    assert_true(strstr(buf, "Version:\t1\n") == buf);
    assert_true(strstr(buf, "SampleNs:\t777\n") != NULL);
    assert_true(strstr(buf, "MemTotal:\t6144 kB\n") != NULL);
    assert_true(strstr(buf, "MemUsed:\t2048 kB\n") != NULL);
    assert_true(strstr(buf, "MemFree:\t4096 kB\n") != NULL);
    assert_true(strstr(buf, "PageSize:\t2048 kB\n") != NULL);

    assert_eq(procfs_fmt_meminfo(&s, buf, 10), -EOVERFLOW);
}

/* Legacy node reads accept an exact-fit byte buffer. */

static void case_test_legacy_node_capacity_boundary(void)
{
    test_setup();
    fixture_task_add(77, "legacy boundary", TASK_RUNNING);
    const uint32_t types[] = {
        PROCFS_TYPE_STATUS, PROCFS_TYPE_STAT,
        PROCFS_TYPE_THERMAL, PROCFS_TYPE_MEMINFO,
    };

    for (size_t i = 0; i < sizeof(types) / sizeof(types[0]); i++) {
        struct vfs_node node;
        test_node_init(&node, types[i], 77);
        file_t f;
        test_file_init(&f, &node);
        assert_eq(procfs_open_file(&f), 0);

        /* Use the public per-file path as the expected byte stream.
         * Fixture clocks and data sources remain fixed across reads. */
        char expected[T_STATUS_CAP];
        int64_t len = snapshot_read_all(&f, expected, sizeof(expected));
        assert_true(len > 1 && len < T_STATUS_CAP);
        if (len <= 1 || len >= T_STATUS_CAP) {
            procfs_release_file(&f);
            continue;
        }
        procfs_release_file(&f);
        long balance_before = kmalloc_balance;

        char storage[T_STATUS_CAP + 2];
        char untouched[sizeof(storage)];
        memset(storage, 0x5a, sizeof(storage));
        memcpy(untouched, storage, sizeof(storage));
        assert_eq(procfs_generate_node(types[i], 77, storage + 1,
                                       (size_t)len - 1), -EOVERFLOW);
        assert_mem_eq(storage, untouched, sizeof(storage));
        assert_eq(kmalloc_balance, balance_before);

        /* The destination is a byte buffer, not a C string: exact fit
         * succeeds and must leave both adjacent canaries untouched. */
        assert_eq(procfs_generate_node(types[i], 77, storage + 1,
                                       (size_t)len), len);
        assert_mem_eq(storage + 1, expected, (size_t)len);
        assert_eq(storage[0], 0x5a);
        assert_eq(storage[len + 1], 0x5a);
        assert_eq(kmalloc_balance, balance_before);

        memset(storage, 0x5a, sizeof(storage));
        assert_eq(procfs_generate_node(types[i], 77, storage + 1,
                                       (size_t)len + 1), len);
        assert_mem_eq(storage + 1, expected, (size_t)len);
        assert_eq(storage[0], 0x5a);
        assert_eq(storage[len + 1], 0x5a); /* spare byte is not a NUL */
        assert_eq(storage[len + 2], 0x5a);
        assert_eq(kmalloc_balance, balance_before);
    }
}

/* ── 7. snapshot stable across task disappearance ──────────────────── */

static void case_test_snapshot_stable_across_disappearance(void)
{
    test_setup();

    task_t *t = fixture_task_add(77, "monitor", TASK_RUNNING);
    t->birth_id = 5001;
    t->start_ns = 111;
    t->runtime_ticks = 33;
    task_t init_stub;
    memset(&init_stub, 0, sizeof(init_stub));
    init_stub.pid = 1;
    t->parent = &init_stub;

    struct vfs_node node;
    test_node_init(&node, PROCFS_TYPE_STATUS, 77);
    file_t f;
    test_file_init(&f, &node);

    /* open snapshots the task while it is alive */
    unsigned long locks_before = lock_acquires;
    assert_eq(procfs_open_file(&f), 0);
    assert_not_null(f.fs_private);
    assert_true(lock_acquires > locks_before);   /* task_list_lock taken */

    char full[T_STATUS_CAP];
    int64_t total = snapshot_read_all(&f, full, sizeof(full) - 1);
    assert_true(total > 0);
    full[total] = '\0';
    assert_true(strstr(full, "Pid:\t77\n") != NULL);
    assert_true(strstr(full, "Name:\tmonitor\n") != NULL);
    assert_true(strstr(full, "BirthId:\t5001\n") != NULL);
    assert_true(strstr(full, "RuntimeTicks:\t33\n") != NULL);
    assert_eq(vfs_read_calls, 0);                /* snapshot path, not legacy */

    /* The task disappears (unlink + poison + free) while the file stays
     * open — the delete wins the same task_list_lock the next readdir
     * takes. */
    lock_delete_target = t;
    struct vfs_dirent ent;
    char entname[VFS_NAME_MAX];
    ent.name = entname;
    assert_eq(procfs_readdir_tasks(4, &ent, 4), 0);
    assert_true(lock_delete_target == NULL);     /* hook consumed it */
    assert_true(entname[0] == '\0' || strcmp(entname, "77") != 0);

    /* Segmented reads of the STILL-OPEN file are byte-stable */
    char seg[T_STATUS_CAP];
    memset(seg, 0, sizeof(seg));
    uint64_t off = 0;
    for (;;) {
        int64_t n = procfs_read_file(&f, off, 7, seg + off);
        assert_true(n >= 0);
        if (n == 0) break;
        off += (uint64_t)n;
        assert_true(off <= (uint64_t)total);
    }
    assert_eq((int64_t)off, total);
    assert_mem_eq(full, seg, (size_t)total);

    /* EOF is the stable snapshot length */
    char probe[8];
    assert_eq(procfs_read_file(&f, (uint64_t)total, sizeof(probe), probe), 0);

    procfs_release_file(&f);
    assert_null(f.fs_private);

    /* reopening the vanished PID is -ENOENT, nothing attached */
    file_t f2;
    test_file_init(&f2, &node);
    assert_eq(procfs_open_file(&f2), -ENOENT);
    assert_null(f2.fs_private);
    procfs_release_file(&f2);   /* no-op after failed open */
}

/* ── 8. open rollback on allocation failure ────────────────────────── */

static void case_test_open_rollback_oom(void)
{
    test_setup();

    fixture_task_add(88, "rol", TASK_RUNNING);

    struct vfs_node node;
    test_node_init(&node, PROCFS_TYPE_STATUS, 88);
    file_t f;
    test_file_init(&f, &node);

    /* fail the FIRST allocation (the status snapshot buffer) */
    kmalloc_fail_after = 0;
    balance_at_test_start = kmalloc_balance;
    assert_eq(procfs_open_file(&f), -ENOMEM);
    assert_null(f.fs_private);
    assert_eq(kmalloc_balance, balance_at_test_start);  /* nothing leaked */

    /* release after a failed open must be a safe no-op */
    procfs_release_file(&f);
    assert_eq(kmalloc_balance, balance_at_test_start);

    /* recover: same node opens cleanly afterwards */
    kmalloc_fail_after = -1;
    assert_eq(procfs_open_file(&f), 0);
    assert_not_null(f.fs_private);
    procfs_release_file(&f);
    assert_eq(kmalloc_balance, balance_at_test_start);
    assert_null(f.fs_private);
}

/* ── 9. statistics nodes route through the snapshot, not vfs_read ──── */

static void case_test_stat_thermal_meminfo_open_paths(void)
{
    test_setup();

    /* stat */
    acct_snap[0].online = 1; acct_snap[0].valid = 1;
    acct_snap[0].tick_hz = 100; acct_snap[0].epoch = 3;
    acct_snap[0].busy_ticks = 10; acct_snap[0].idle_ticks = 90;

    struct vfs_node node;
    file_t f;
    char buf[T_STATUS_CAP];
    int64_t n;

    test_node_init(&node, PROCFS_TYPE_STAT, 0);
    test_file_init(&f, &node);
    procfs_test_now_ns_storage = 4242;
    assert_eq(procfs_open_file(&f), 0);
    n = snapshot_read_all(&f, buf, sizeof(buf) - 1);
    assert_true(n > 0);
    buf[n] = '\0';
    assert_true(strstr(buf, "Version:\t1\n") == buf);
    assert_true(strstr(buf, "SampleNs:\t4242\n") != NULL);
    assert_true(strstr(buf, "TickHz:\t100\n") != NULL);
    assert_true(strstr(buf, "epoch=3 busy=10 idle=90\n") != NULL);
    procfs_release_file(&f);

    /* thermal */
    assert_eq(thermal_subsys_init(), 0);
    test_node_init(&node, PROCFS_TYPE_THERMAL, 0);
    test_file_init(&f, &node);
    assert_eq(procfs_open_file(&f), 0);
    n = snapshot_read_all(&f, buf, sizeof(buf) - 1);
    assert_true(n > 0);
    buf[n] = '\0';
    assert_true(strstr(buf, "State:\tunsupported\n") != NULL);
    assert_true(strstr(buf, "Reason:\tbackend_unavailable\n") != NULL);
    procfs_release_file(&f);

    /* meminfo */
    test_pmm_stats.managed_bytes = 2097152;
    test_pmm_stats.reserved_bytes = 1048576;
    test_pmm_stats.free_bytes = 1048576;
    test_node_init(&node, PROCFS_TYPE_MEMINFO, 0);
    test_file_init(&f, &node);
    assert_eq(procfs_open_file(&f), 0);
    n = snapshot_read_all(&f, buf, sizeof(buf) - 1);
    assert_true(n > 0);
    buf[n] = '\0';
    assert_true(strstr(buf, "MemTotal:\t2048 kB\n") != NULL);
    assert_true(strstr(buf, "MemUsed:\t1024 kB\n") != NULL);
    assert_true(strstr(buf, "MemFree:\t1024 kB\n") != NULL);
    procfs_release_file(&f);

    /* none of the statistics nodes may fall into the legacy read path */
    assert_eq(vfs_read_calls, 0);
}

/* ── 10. readdir: zombie stays listed, deleted task never UAF ──────── */

static void case_test_readdir_zombie_and_concurrent_delete(void)
{
    test_setup();

    task_t *t1 = fixture_task_add(10, "a", TASK_RUNNING);
    task_t *t2 = fixture_task_add(11, "b", TASK_ZOMBIE);
    task_t *t3 = fixture_task_add(12, "c", TASK_INTERRUPTIBLE);
    (void)t1; (void)t3;

    struct vfs_dirent ent;
    char entname[VFS_NAME_MAX];
    ent.name = entname;

    unsigned long locks_before = lock_acquires;
    assert_eq(procfs_readdir_tasks(4, &ent, 4), 0);
    assert_str_eq(entname, "10");
    assert_eq(procfs_readdir_tasks(5, &ent, 4), 0);
    assert_str_eq(entname, "11");            /* zombie still listed */
    assert_eq(procfs_readdir_tasks(6, &ent, 4), 0);
    assert_str_eq(entname, "12");
    assert_eq(procfs_readdir_tasks(7, &ent, 4), 0);
    assert_eq(entname[0], '\0');             /* end of range */
    assert_true(lock_acquires > locks_before); /* each scan takes the lock */

    assert_eq(procfs_readdir_tasks(3, &ent, 4), -EINVAL);  /* below base */
    assert_eq(procfs_readdir_tasks(4, NULL, 4), -EINVAL);

    /* delete t2 conventionally; the scan shrinks without touching it */
    {
        uint64_t fl = spin_lock_irqsave(&task_list_lock);
        list_del(&t2->list);
        spin_unlock_irqrestore(&task_list_lock, fl);
        memset(t2, 0xAB, sizeof(*t2));
        free(t2);
        kmalloc_balance--;
    }
    assert_eq(procfs_readdir_tasks(4, &ent, 4), 0);
    assert_str_eq(entname, "10");
    assert_eq(procfs_readdir_tasks(5, &ent, 4), 0);
    assert_str_eq(entname, "12");
    assert_eq(procfs_readdir_tasks(6, &ent, 4), 0);
    assert_eq(entname[0], '\0');

    /* concurrent delete winning the lock race: poison+free fires inside
     * the acquisition hook; the scan must not list nor dereference it */
    lock_delete_target = t1;
    assert_eq(procfs_readdir_tasks(4, &ent, 4), 0);
    assert_str_eq(entname, "12");
    assert_true(lock_delete_target == NULL);
    assert_eq(procfs_readdir_tasks(5, &ent, 4), 0);
    assert_eq(entname[0], '\0');
}

static void case_test_maps_per_open_snapshot_and_eagain(void)
{
    test_setup();

    static const char old_text[] =
        "000000400000-000000401000 r-xp 00000000 00        0 /bin/old\n";
    static const char new_text[] =
        "000000500000-000000502000 rw-p 00000000 00        0 /bin/new\n";

    struct vfs_node node;
    file_t f1;
    test_node_init(&node, PROCFS_TYPE_MAPS, 42);
    test_file_init(&f1, &node);

    mock_maps_text = old_text;
    mock_maps_rc = 0;
    assert_eq(procfs_open_file(&f1), 0);
    assert_not_null(f1.fs_private);
    assert_eq(mock_maps_calls, 1);
    assert_eq(mock_maps_last_pid, 42);

    /* Switch underlying generator output before reading f1: f1 must keep
     * the open-time snapshot across two partial reads + EOF. */
    mock_maps_text = new_text;

    char combined[256];
    memset(combined, 0, sizeof(combined));
    int64_t n1 = procfs_read_file(&f1, 0, 19, combined);
    assert_eq(n1, 19);
    int64_t n2 = procfs_read_file(&f1, 19, sizeof(combined) - 19 - 1, combined + 19);
    assert_eq((size_t)(n1 + n2), strlen(old_text));
    assert_eq(procfs_read_file(&f1, (uint64_t)(n1 + n2), 16, combined), 0);
    combined[n1 + n2] = '\0';
    assert_str_eq(combined, old_text);
    assert_eq(mock_maps_calls, 1);

    procfs_release_file(&f1);
    assert_null(f1.fs_private);

    /* Second open samples the new text. */
    file_t f2;
    test_file_init(&f2, &node);
    assert_eq(procfs_open_file(&f2), 0);
    assert_not_null(f2.fs_private);
    assert_eq(mock_maps_calls, 2);
    char buf2[256];
    int64_t m2 = snapshot_read_all(&f2, buf2, sizeof(buf2) - 1);
    assert_eq((size_t)m2, strlen(new_text));
    buf2[m2] = '\0';
    assert_str_eq(buf2, new_text);
    procfs_release_file(&f2);

    /* -EAGAIN from producer fails open without attaching fs_private. */
    file_t f3;
    test_file_init(&f3, &node);
    mock_maps_rc = -EAGAIN;
    assert_eq(procfs_open_file(&f3), -EAGAIN);
    assert_null(f3.fs_private);
    procfs_release_file(&f3);
    assert_eq(kmalloc_balance, balance_at_test_start);
    assert_eq(vfs_read_calls, 0);
}


static void case_test_status_vm_rss_format_and_snapshot(void)
{
    test_setup();

    /* Formatter: has_vm_rss=1 appends VmRSS in kB under Version 1. */
    struct procfs_task_snap s;
    memset(&s, 0, sizeof(s));
    s.pid = 42;
    s.ppid = 1;
    s.state_c = 'R';
    s.last_cpu = 0;
    s.priority = 5;
    s.birth_id = 77;
    s.start_ns = 1000;
    s.sample_ns = 2000;
    s.runtime_ticks = 9;
    s.has_vm_rss = 1;
    s.vm_rss_kb = 256;
    strcpy(s.comm, "rss_app");

    char buf[512];
    int n = procfs_fmt_status(&s, buf, sizeof(buf));
    assert_true(n > 0);
    assert_true(strstr(buf, "Version:\t1\n") != NULL);
    assert_true(strstr(buf, "VmRSS:\t256 kB\n") != NULL);
    assert_eq(count_bytes(buf, (size_t)n, '\n'), 18);

    /* Explicit zero RSS formats as 0 kB (not omitted). */
    s.vm_rss_kb = 0;
    n = procfs_fmt_status(&s, buf, sizeof(buf));
    assert_true(n > 0);
    assert_true(strstr(buf, "VmRSS:\t0 kB\n") != NULL);

    /* Snapshot producer: live mm reports resident_bytes / 1024;
     * detached zombie (mm == NULL) reports 0 kB. */
    mm_t live_mm;
    memset(&live_mm, 0, sizeof(live_mm));
    live_mm.resident_bytes = 24ULL * 1024ULL;

    task_t *live = fixture_task_add(88, "live_rss", TASK_RUNNING);
    live->mm = &live_mm;
    task_t *zombie = fixture_task_add(89, "zombie_rss", TASK_ZOMBIE);
    zombie->mm = NULL;

    struct file f;
    struct vfs_node node;
    char out[T_STATUS_CAP];

    memset(&node, 0, sizeof(node));
    memset(&f, 0, sizeof(f));
    node.fs_data = PROCFS_ENCODE(PROCFS_TYPE_STATUS, 88);
    f.node = &node;
    assert_eq(procfs_open_file(&f), 0);
    int64_t got = snapshot_read_all(&f, out, sizeof(out) - 1);
    assert_true(got > 0);
    out[got] = '\0';
    assert_true(strstr(out, "VmRSS:\t24 kB\n") != NULL);
    procfs_release_file(&f);

    memset(&node, 0, sizeof(node));
    memset(&f, 0, sizeof(f));
    node.fs_data = PROCFS_ENCODE(PROCFS_TYPE_STATUS, 89);
    f.node = &node;
    assert_eq(procfs_open_file(&f), 0);
    got = snapshot_read_all(&f, out, sizeof(out) - 1);
    assert_true(got > 0);
    out[got] = '\0';
    assert_true(strstr(out, "State:\tZ\n") != NULL);
    assert_true(strstr(out, "VmRSS:\t0 kB\n") != NULL);
    procfs_release_file(&f);

    fixture_task_list_reset();
}

static int s_mock_dev_gen = 1;
size_t device_inspect_format(char *buf, size_t bufsz)
{
    if (!buf || bufsz == 0) return 0;
    size_t pos = 0;
    int n = snprintf(buf, bufsz, "Version: 1\nsummary gen=%d\n", s_mock_dev_gen);
    if (n > 0) pos = (size_t)n;
    for (int i = 0; i < 80 && pos + 80 < bufsz; i++) {
        n = snprintf(buf + pos, bufsz - pos,
                     "dev id=%d name=dev%02d bus=platform class=none state=bound err=0\n",
                     i + 1, i);
        if (n > 0) pos += (size_t)n;
    }
    return pos;
}

static void case_test_devices_snapshot_segmented_and_oom(void)
{
    test_setup();
    s_mock_dev_gen = 1;

    struct file f;
    struct vfs_node node;
    memset(&node, 0, sizeof(node));
    memset(&f, 0, sizeof(f));
    node.fs_data = PROCFS_ENCODE(PROCFS_TYPE_DEVICES, 0);
    f.node = &node;

    /* OOM on open must leave kmalloc_balance unchanged */
    kmalloc_fail_after = 0;
    long bal = kmalloc_balance;
    assert_eq(-ENOMEM, procfs_open_file(&f));
    assert_eq(bal, kmalloc_balance);
    assert_null(f.fs_private);
    kmalloc_fail_after = -1;

    /* Normal open + segmented reads (>4096 bytes) while generation mutates */
    assert_eq(0, procfs_open_file(&f));
    s_mock_dev_gen = 2; /* Concurrent mutation must not affect open fd */
    static char full[16384];
    int64_t total = 0;
    for (;;) {
        int64_t r = procfs_read_file(&f, (uint64_t)total, 64, full + total);
        assert_true(r >= 0);
        if (r <= 0) break;
        total += r;
        assert_true(total < (int64_t)sizeof(full));
    }
    full[total] = '\0';
    assert_true(total > 4096);
    assert_true(strstr(full, "Version: 1\nsummary gen=1\n") != NULL);
    assert_true(strstr(full, "name=dev79 ") != NULL);
    procfs_release_file(&f);

    /* New open sees new generation */
    assert_eq(0, procfs_open_file(&f));
    char hdr[64];
    int64_t hr = procfs_read_file(&f, 0, sizeof(hdr) - 1, hdr);
    assert_true(hr > 0);
    hdr[hr] = '\0';
    assert_true(strstr(hdr, "summary gen=2\n") != NULL);
    procfs_release_file(&f);
    assert_eq(bal, kmalloc_balance);
}

static void case_test_malloc_balance_zero(void)
{
    test_setup();

    /* drain any task fixtures earlier tests left behind, then require
     * every snapshot buffer to have been released (open/close balance) */
    fixture_task_list_reset();
    assert_eq(kmalloc_balance, 0);
}


/* ── Dynamic /proc/stat (65-CPU) section (from test_procfs_stat_dynamic.c) ── */
#define LEDGER_CPUS 65u

static void ledger_seed(void)
{
    for (uint32_t c = 0; c < LEDGER_CPUS; c++) {
        acct_snap[c].busy_ticks = (uint64_t)c * 10u;
        acct_snap[c].idle_ticks = (uint64_t)c * 10u + 1u;
        acct_snap[c].epoch      = (uint64_t)c + 1u;
        acct_snap[c].tick_hz    = 100;
        acct_snap[c].online     = 1;
        acct_snap[c].valid      = 1;
    }
}

static struct procfs_stat_snap *make_snap(uint32_t ncpu)
{
    size_t sz = sizeof(struct procfs_stat_snap) +
                (size_t)ncpu * sizeof(struct procfs_stat_cpu);
    struct procfs_stat_snap *s = calloc(1, sz);
    if (!s)
        return NULL;
    s->sample_ns = 777;
    s->ncpu = ncpu;
    for (uint32_t c = 0; c < ncpu; c++) {
        const struct cpu_usage_snapshot *u = &acct_snap[c % LEDGER_CPUS];
        s->cpu[c].online     = u->online;
        s->cpu[c].valid      = u->valid;
        s->cpu[c].tick_hz    = u->tick_hz;
        s->cpu[c].epoch      = u->epoch;
        s->cpu[c].busy_ticks = u->busy_ticks;
        s->cpu[c].idle_ticks = u->idle_ticks;
    }
    return s;
}

static void setup_stat_dynamic(void)
{
    test_setup();
    num_cpus = LEDGER_CPUS;
}

static void case_test_public_snapshot_renders_all_cpus(void)
{
    long bal_before = kmalloc_balance;
    ledger_seed();
    num_cpus = LEDGER_CPUS;
    procfs_test_now_ns_storage = 4242;

    const size_t cap = 16384;
    char *buf = malloc(cap);
    assert_true(buf != NULL);
    if (!buf)
        return;

    int n = procfs_generate_node(PROCFS_TYPE_STAT, 0, buf, cap - 1);
    assert_true(n > 0);
    if (n > 0) {
        buf[n] = '\0';
        assert_true(strstr(buf, "Version:\t1\n") == buf);
        assert_true(strstr(buf, "SampleNs:\t4242\n") != NULL);
        assert_true(strstr(buf, "TickHz:\t100\n") != NULL);
        assert_true(strstr(buf,
            "cpu0:\tonline=1 valid=1 epoch=1 busy=0 idle=1\n") != NULL);
        assert_true(strstr(buf,
            "cpu64:\tonline=1 valid=1 epoch=65 busy=640 idle=641\n") != NULL);

        unsigned lines = 0;
        for (const char *p = buf; (p = strstr(p, "\ncpu")) != NULL; p++)
            lines++;
        assert_eq(LEDGER_CPUS, lines);
    }

    assert_eq(bal_before, kmalloc_balance);
    free(buf);
}

static void case_test_formatter_65_and_buffer_boundaries(void)
{
    ledger_seed();

    struct procfs_stat_snap *s = make_snap(LEDGER_CPUS);
    assert_true(s != NULL);
    if (!s)
        return;

    const size_t cap = 16384;
    char *buf = malloc(cap);
    assert_true(buf != NULL);
    if (!buf) {
        free(s);
        return;
    }

    int n = procfs_fmt_stat(s, buf, cap);
    assert_true(n > 0);
    if (n > 0) {
        assert_true((size_t)n <= (size_t)PROCFS_STAT_HDR_CAP +
                    (size_t)LEDGER_CPUS * PROCFS_STAT_LINE_CAP);
        buf[n] = '\0';
        assert_true(strstr(buf, "cpu0:") != NULL);
        assert_true(strstr(buf, "cpu64:") != NULL);
        assert_true(strstr(buf,
            "cpu64:\tonline=1 valid=1 epoch=65 busy=640 idle=641\n") != NULL);

        char *exact = malloc((size_t)n + 1);
        assert_true(exact != NULL);
        if (exact) {
            assert_eq(n, procfs_fmt_stat(s, exact, (size_t)n + 1));
            assert_mem_eq(buf, exact, (size_t)n);
            assert_eq(-EOVERFLOW, procfs_fmt_stat(s, exact, (size_t)n));
            free(exact);
        }
    }

    char tiny[16];
    assert_eq(-EOVERFLOW, procfs_fmt_stat(s, tiny, sizeof(tiny)));
    assert_eq(-EINVAL, procfs_fmt_stat(NULL, buf, cap));

    s->ncpu = 0;
    int h = procfs_fmt_stat(s, buf, cap);
    assert_true(h > 0);
    if (h > 0) {
        buf[h] = '\0';
        assert_true(strstr(buf, "Version:\t1\n") == buf);
        assert_true(strstr(buf, "cpu0:") == NULL);
    }

    free(buf);
    free(s);
}

HOST_CASE(HOSTTEST_SUITE_ID, identity_birth_runtime_comm, NULL, case_test_identity_birth_runtime_comm, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, exec_comm_lifecycle, NULL, case_test_exec_comm_lifecycle, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, name_encoding, NULL, case_test_name_encoding, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, status_format, NULL, case_test_status_format, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, status_vm_rss_format_and_snapshot, NULL, case_test_status_vm_rss_format_and_snapshot, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, stat_format, NULL, case_test_stat_format, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, thermal_weak_defaults_and_reason_table, NULL, case_test_thermal_weak_defaults_and_reason_table, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, thermal_soc_sensor_and_staleness, NULL, case_test_thermal_soc_sensor_and_staleness, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, meminfo_format, NULL, case_test_meminfo_format, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, legacy_node_capacity_boundary, NULL, case_test_legacy_node_capacity_boundary, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, snapshot_stable_across_disappearance, NULL, case_test_snapshot_stable_across_disappearance, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, open_rollback_oom, NULL, case_test_open_rollback_oom, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, stat_thermal_meminfo_open_paths, NULL, case_test_stat_thermal_meminfo_open_paths, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, readdir_zombie_and_concurrent_delete, NULL, case_test_readdir_zombie_and_concurrent_delete, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, maps_per_open_snapshot_and_eagain, NULL, case_test_maps_per_open_snapshot_and_eagain, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, devices_snapshot_segmented_and_oom, NULL, case_test_devices_snapshot_segmented_and_oom, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, malloc_balance_zero, NULL, case_test_malloc_balance_zero, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, public_snapshot_renders_all_cpus, setup_stat_dynamic, case_test_public_snapshot_renders_all_cpus, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, formatter_65_and_buffer_boundaries, setup_stat_dynamic, case_test_formatter_65_and_buffer_boundaries, NULL);


/* =========================================================================
 * Folded from test_lsblk.c: /proc/block, /proc/mounts formatters & lsblk
 * ========================================================================= */
#ifndef OS01_HOST_TEST
#define OS01_HOST_TEST
#endif
#include "../../user/lsblk.c"

static void case_test_procfs_fmt_block_basic(void)
{
    struct procfs_block_entry devs[3] = {
        { .name = "hda",  .parent = "",    .sector_count = 409600, .sector_size = 512, .is_partition = 0, .ro = 0, .present = 1 },
        { .name = "hda1", .parent = "hda", .sector_count = 65536,  .sector_size = 512, .is_partition = 1, .ro = 0, .present = 1 },
        { .name = "hda2", .parent = "hda", .sector_count = 327680, .sector_size = 512, .is_partition = 1, .ro = 1, .present = 1 },
    };

    char buf[512];
    int n = procfs_fmt_block(devs, 3, buf, sizeof(buf));
    assert_true(n > 0);
    assert_true(strstr(buf, "# name kind parent sector_size sector_count ro present\n") != NULL);
    assert_true(strstr(buf, "hda disk - 512 409600 0 1\n") != NULL);
    assert_true(strstr(buf, "hda1 part hda 512 65536 0 1\n") != NULL);
    assert_true(strstr(buf, "hda2 part hda 512 327680 1 1\n") != NULL);

    /* Exact-fit vs 1-byte short overflow check */
    assert_eq(procfs_fmt_block(devs, 3, buf, (size_t)n + 1), n);
    assert_eq(procfs_fmt_block(devs, 3, buf, (size_t)n), -EOVERFLOW);
    assert_eq(procfs_fmt_block(NULL, 1, buf, sizeof(buf)), -EINVAL);
}

static void case_test_procfs_fmt_mounts_basic(void)
{
    struct procfs_mount_entry mnts[2] = {
        { .source = "/dev/hda2", .target = "/",     .fstype = "ext2",  .flags = 0 },
        { .source = "/dev/hda1", .target = "/boot", .fstype = "fat32", .flags = 1 },
    };

    char buf[512];
    int n = procfs_fmt_mounts(mnts, 2, buf, sizeof(buf));
    assert_true(n > 0);
    assert_true(strstr(buf, "/dev/hda2 / ext2 rw 0 0\n") != NULL);
    assert_true(strstr(buf, "/dev/hda1 /boot fat32 ro 0 0\n") != NULL);
    assert_eq(procfs_fmt_mounts(mnts, 2, buf, (size_t)n), -EOVERFLOW);
    assert_eq(procfs_fmt_mounts(NULL, 0, buf, sizeof(buf)), 0);
}

static void case_test_lsblk_size_formatting(void)
{
    char out[32];
    assert_true(lsblk_format_size(512, false, out, sizeof(out)) > 0);
    assert_true(strcmp(out, "512B") == 0);

    assert_true(lsblk_format_size(32ULL * 1024 * 1024, false, out, sizeof(out)) > 0);
    assert_true(strcmp(out, "32M") == 0);

    assert_true(lsblk_format_size(1536ULL * 1024 * 1024, false, out, sizeof(out)) > 0);
    assert_true(strcmp(out, "1.5G") == 0);

    assert_true(lsblk_format_size(32ULL * 1024 * 1024, true, out, sizeof(out)) > 0);
    assert_true(strcmp(out, "33554432") == 0);
}

static void case_test_lsblk_parse_and_render(void)
{
    struct procfs_block_entry b_entries[3] = {
        { .name = "sda",  .parent = "",    .sector_count = 409600, .sector_size = 512, .is_partition = 0, .ro = 0, .present = 1 },
        { .name = "sda1", .parent = "sda", .sector_count = 65536,  .sector_size = 512, .is_partition = 1, .ro = 0, .present = 1 },
        { .name = "sda2", .parent = "sda", .sector_count = 327680, .sector_size = 512, .is_partition = 1, .ro = 0, .present = 1 },
    };
    struct procfs_mount_entry m_entries[3] = {
        { .source = "procfs",    .target = "/proc", .fstype = "procfs", .flags = 0 },
        { .source = "/dev/sda2", .target = "/",     .fstype = "ext2",   .flags = 0 },
        { .source = "/dev/sda1", .target = "/boot", .fstype = "fat32",  .flags = 0 },
    };

    char blk_text[512], mnt_text[512];
    assert_true(procfs_fmt_block(b_entries, 3, blk_text, sizeof(blk_text)) > 0);
    assert_true(procfs_fmt_mounts(m_entries, 3, mnt_text, sizeof(mnt_text)) > 0);

    struct lsblk_dev devs[LSBLK_MAX_DEVS];
    int ndevs = lsblk_parse_block_text(blk_text, devs, LSBLK_MAX_DEVS);
    assert_eq(ndevs, 3);

    struct lsblk_mount mounts[LSBLK_MAX_MOUNTS];
    int nmounts = lsblk_parse_mounts_text(mnt_text, mounts, LSBLK_MAX_MOUNTS);
    assert_eq(nmounts, 2);

    attach_mounts(devs, (size_t)ndevs, mounts, (size_t)nmounts);
    assert_true(strcmp(devs[1].mountpoint, "/boot") == 0);
    assert_true(strcmp(devs[1].fstype, "fat32") == 0);
    assert_true(strcmp(devs[2].mountpoint, "/") == 0);
    assert_true(strcmp(devs[2].fstype, "ext2") == 0);

    struct lsblk_opts opts;
    memset(&opts, 0, sizeof(opts));
    opts.ascii = true;
    opts.cols[0] = COL_NAME;
    opts.cols[1] = COL_SIZE;
    opts.cols[2] = COL_RO;
    opts.cols[3] = COL_TYPE;
    opts.cols[4] = COL_MOUNTPOINT;
    opts.ncol = 5;

    char render_buf[1024];
    assert_eq(lsblk_render_buf(devs, (size_t)ndevs, &opts, render_buf, sizeof(render_buf)), 0);

    assert_true(strstr(render_buf, "NAME") != NULL);
    assert_true(strstr(render_buf, "sda ") != NULL);
    assert_true(strstr(render_buf, "|-sda1") != NULL);
    assert_true(strstr(render_buf, "`-sda2") != NULL);
    assert_true(strstr(render_buf, "/boot") != NULL);
}

HOST_CASE(HOSTTEST_SUITE_ID, procfs_fmt_block_basic, NULL, case_test_procfs_fmt_block_basic, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, procfs_fmt_mounts_basic, NULL, case_test_procfs_fmt_mounts_basic, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, lsblk_size_formatting, NULL, case_test_lsblk_size_formatting, NULL);
static void case_test_procfs_cpuinfo_fmt_and_snap(void)
{
    uint8_t raw[sizeof(struct procfs_cpuinfo_snap) + 2u * sizeof(struct procfs_cpuinfo_cpu)];
    memset(raw, 0, sizeof(raw));
    struct procfs_cpuinfo_snap *snap = (struct procfs_cpuinfo_snap *)raw;
    snap->asymmetric = 1u;
    snap->max_capacity = 1024u;
    snap->min_capacity = 386u;
    snap->ncpu = 2u;
    snap->cpu[0] = (struct procfs_cpuinfo_cpu){
        .online = 1u, .capacity = 1024u, .tier = 3u, .arch_id = 0x410fd810u
    };
    snap->cpu[1] = (struct procfs_cpuinfo_cpu){
        .online = 1u, .capacity = 386u,  .tier = 1u, .arch_id = 0x410fd800u
    };
    char out[512];
    int n = procfs_fmt_cpuinfo(snap, out, sizeof(out));
    assert_true(n > 0);
    assert_true(strstr(out, "Version:\t1\n") != NULL);
    assert_true(strstr(out, "Asymmetric:\t1\n") != NULL);
    assert_true(strstr(out, "MaxCapacity:\t1024\n") != NULL);
    assert_true(strstr(out, "MinCapacity:\t386\n") != NULL);
    assert_true(strstr(out, "cpu0:\tonline=1 capacity=1024 tier=big arch_id=0x410fd810\n") != NULL);
    assert_true(strstr(out, "cpu1:\tonline=1 capacity=386 tier=little arch_id=0x410fd800\n") != NULL);

    /* Snapshot producer path via PROCFS_TYPE_CPUINFO */
    test_setup();
    num_cpus = 2u;
    test_cap_asymmetric = true;
    test_cap_max = 1024u;
    test_cap_min = 386u;
    test_cap_info[0] = (struct sched_cpu_capacity_info){ 1u, 1024u, 3u, 0x410fd810u };
    test_cap_info[1] = (struct sched_cpu_capacity_info){ 1u, 386u,  1u, 0x410fd800u };

    char snap_buf[512];
    int gn = procfs_generate_node(PROCFS_TYPE_CPUINFO, 0u, snap_buf, sizeof(snap_buf));
    assert_true(gn > 0);
    assert_true(strstr(snap_buf, "Asymmetric:\t1\n") != NULL);
    assert_true(strstr(snap_buf, "cpu0:\tonline=1 capacity=1024 tier=big arch_id=0x410fd810\n") != NULL);
    assert_true(strstr(snap_buf, "cpu1:\tonline=1 capacity=386 tier=little arch_id=0x410fd800\n") != NULL);
}

HOST_CASE(HOSTTEST_SUITE_ID, lsblk_parse_and_render, NULL, case_test_lsblk_parse_and_render, NULL);

static void case_test_procfs_cpufreq_fmt_and_snap(void)
{
    /* 1. Formatting all states (ok, static_meta, unsupported, stale) */
    size_t snap4_sz = sizeof(struct procfs_cpufreq_snap) +
                      4u * sizeof(struct procfs_cpufreq_cpu);
    struct procfs_cpufreq_snap *snap = calloc(1, snap4_sz);
    assert_true(snap != NULL);
    snap->sample_ns = 1234567890ULL;
    snprintf(snap->backend, sizeof(snap->backend), "x86_aperf");
    snap->tsc_invariant = 1;
    snap->arat = 1;
    snap->ncpu = 4u;

    snap->cpu[0] = (struct procfs_cpufreq_cpu){
        .online = 1u,
        .state = CPUFREQ_OK, .reason = CPUFREQ_REASON_NONE,
        .source = CPUFREQ_SOURCE_X86_APERF_MPERF, .cpc_space = CPUFREQ_CPC_SPACE_NONE,
        .cur_khz = 3840000u, .base_khz = 3000000u, .min_khz = 1200000u, .max_khz = 5100000u,
        .sampled_ns = 1234500000ULL,
    };
    snap->cpu[1] = (struct procfs_cpufreq_cpu){
        .online = 1u,
        .state = CPUFREQ_STATIC_META, .reason = CPUFREQ_REASON_CPC_PCC_ONLY,
        .source = CPUFREQ_SOURCE_ACPI_CPPC_META, .cpc_space = CPUFREQ_CPC_SPACE_PCC,
        .cur_khz = 0u, .base_khz = 2200000u, .min_khz = 800000u, .max_khz = 2600000u,
        .sampled_ns = 100ULL,
    };
    snap->cpu[2] = (struct procfs_cpufreq_cpu){
        .online = 0u,
        .state = CPUFREQ_UNSUPPORTED, .reason = CPUFREQ_REASON_HYPERVISOR,
        .source = CPUFREQ_SOURCE_NONE, .cpc_space = CPUFREQ_CPC_SPACE_NONE,
        .sampled_ns = 1234500000ULL,
    };
    snap->cpu[3] = (struct procfs_cpufreq_cpu){
        .online = 1u,
        .state = CPUFREQ_STALE, .reason = CPUFREQ_REASON_NONE,
        .source = CPUFREQ_SOURCE_X86_APERF_MPERF, .cpc_space = CPUFREQ_CPC_SPACE_NONE,
        .cur_khz = 3000000u, .base_khz = 3000000u,
        .sampled_ns = 1000ULL,
    };

    char out[2048];
    int n = procfs_fmt_cpufreq(snap, out, sizeof(out));
    assert_true(n > 0);
    assert_true(strstr(out, "Version: 1\n") != NULL);
    assert_true(strstr(out, "SampleNs: 1234567890\n") != NULL);
    assert_true(strstr(out, "Backend: x86_aperf\n") != NULL);
    assert_true(strstr(out, "TscInvariant: 1\n") != NULL);
    assert_true(strstr(out, "Arat: 1\n") != NULL);
    assert_true(strstr(out, "CpuCount: 4\n") != NULL);
    assert_true(strstr(out, "cpu0:\tonline=1 state=ok reason=none source=x86_aperf cpc_space=none cur_khz=3840000 base_khz=3000000 min_khz=1200000 max_khz=5100000 sampled_ns=1234500000\n") != NULL);
    assert_true(strstr(out, "cpu1:\tonline=1 state=static_meta reason=cpc_pcc_only source=acpi_cppc_meta cpc_space=pcc cur_khz=0 base_khz=2200000 min_khz=800000 max_khz=2600000 sampled_ns=100\n") != NULL);
    assert_true(strstr(out, "cpu2:\tonline=0 state=unsupported reason=hypervisor source=none") != NULL);
    assert_true(strstr(out, "cpu3:\tonline=1 state=stale reason=none source=x86_aperf") != NULL);

    /* Exact-fit vs 1-byte-short -EOVERFLOW */
    assert_eq(procfs_fmt_cpufreq(snap, out, (size_t)n + 1u), n);
    assert_eq(procfs_fmt_cpufreq(snap, out, (size_t)n), -EOVERFLOW);
    free(snap);

    /* 2. Worst-case 64-CPU max-length payload must fit within PROCFS_CPUFREQ_CAP */
    size_t snap64_sz = sizeof(struct procfs_cpufreq_snap) +
                       (size_t)PROCFS_CPUFREQ_MAX_CPUS * sizeof(struct procfs_cpufreq_cpu);
    struct procfs_cpufreq_snap *snap64 = calloc(1, snap64_sz);
    assert_true(snap64 != NULL);
    snap64->sample_ns = UINT64_MAX;
    snprintf(snap64->backend, sizeof(snap64->backend), "acpi_cppc");
    snap64->tsc_invariant = -1;
    snap64->arat = -1;
    snap64->ncpu = PROCFS_CPUFREQ_MAX_CPUS;
    for (uint32_t i = 0; i < PROCFS_CPUFREQ_MAX_CPUS; i++) {
        snap64->cpu[i] = (struct procfs_cpufreq_cpu){
            .online = 1u,
            .state = CPUFREQ_UNSUPPORTED,
            .reason = CPUFREQ_REASON_BACKEND_UNAVAILABLE,
            .source = CPUFREQ_SOURCE_ACPI_CPPC_META,
            .cpc_space = CPUFREQ_CPC_SPACE_SYSMEM,
            .cur_khz = UINT32_MAX, .base_khz = UINT32_MAX,
            .min_khz = UINT32_MAX, .max_khz = UINT32_MAX,
            .sampled_ns = UINT64_MAX,
        };
    }
    char *big = malloc(PROCFS_CPUFREQ_CAP);
    assert_true(big != NULL);
    int big_n = procfs_fmt_cpufreq(snap64, big, PROCFS_CPUFREQ_CAP);
    assert_true(big_n > 0);
    assert_true((size_t)big_n < PROCFS_CPUFREQ_CAP);
    assert_eq(procfs_fmt_cpufreq(snap64, big, (size_t)big_n), -EOVERFLOW);
    free(big);
    free(snap64);

    /* 3. Snapshot producer path & staleness demotion (OK stales, STATIC_META exempt) */
    test_setup();
    cpufreq_test_reset();
    num_cpus = 2u;
    test_cap_info[0] = (struct sched_cpu_capacity_info){ 1u, 1024u, 0u, 0u };
    test_cap_info[1] = (struct sched_cpu_capacity_info){ 1u, 1024u, 0u, 0u };
    procfs_test_now_ns_storage = 1000000000ULL; /* 1s */
    assert_eq(cpufreq_subsys_init(), 0);

    struct cpufreq_sample s_ok = {
        .cur_khz = 3500000u, .base_khz = 3000000u,
        .state = CPUFREQ_OK, .reason = CPUFREQ_REASON_NONE,
        .source = CPUFREQ_SOURCE_X86_APERF_MPERF, .cpc_space = CPUFREQ_CPC_SPACE_NONE,
        .sampled_ns = 1000000000ULL,
    };
    struct cpufreq_sample s_meta = {
        .cur_khz = 0u, .base_khz = 2200000u, .min_khz = 800000u, .max_khz = 2600000u,
        .state = CPUFREQ_STATIC_META, .reason = CPUFREQ_REASON_CPC_PCC_ONLY,
        .source = CPUFREQ_SOURCE_ACPI_CPPC_META, .cpc_space = CPUFREQ_CPC_SPACE_PCC,
        .sampled_ns = 1000000000ULL,
    };
    cpufreq_publish(0u, &s_ok);
    cpufreq_publish(1u, &s_meta);

    /* Fresh read at t = 2s */
    procfs_test_now_ns_storage = 2000000000ULL;
    char snap_buf[2048];
    int gn = procfs_generate_node(PROCFS_TYPE_CPUFREQ, 0u, snap_buf, sizeof(snap_buf));
    assert_true(gn > 0);
    assert_true(strstr(snap_buf, "Backend: none\n") != NULL);
    assert_true(strstr(snap_buf, "TscInvariant: na\n") != NULL);
    assert_true(strstr(snap_buf, "cpu0:\tonline=1 state=ok ") != NULL);
    assert_true(strstr(snap_buf, "cpu1:\tonline=1 state=static_meta ") != NULL);

    /* After >3s (t = 5s): cpu0 demotes to stale, cpu1 stays static_meta */
    procfs_test_now_ns_storage = 5000000000ULL;
    gn = procfs_generate_node(PROCFS_TYPE_CPUFREQ, 0u, snap_buf, sizeof(snap_buf));
    assert_true(gn > 0);
    assert_true(strstr(snap_buf, "cpu0:\tonline=1 state=stale ") != NULL);
    assert_true(strstr(snap_buf, "cpu1:\tonline=1 state=static_meta ") != NULL);

    cpufreq_test_reset();
    num_cpus = 8u;
}

HOST_CASE(HOSTTEST_SUITE_ID, procfs_cpuinfo_fmt_and_snap, NULL, case_test_procfs_cpuinfo_fmt_and_snap, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, procfs_cpufreq_fmt_and_snap, NULL, case_test_procfs_cpufreq_fmt_and_snap, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
