/* @os01-test
 * id: test_procfs_stat_dynamic
 * layer: host
 * subsystem: fs
 * timing: strict
 * tier: pr
 * link: procfs-stat-dynamic
 * scenarios: [fs.procfs.stat.dynamic]
 */
/*
 * test_procfs_stat_dynamic.c — /proc/stat scales with num_cpus
 * (remove-nr-cpus P3 Task 8, spec §3.3.3).
 *
 * The REAL kernel/fs/procfs_snap.c and kernel/fs/procfs_fmt.c are
 * host-compiled via mock/procfs_test_runtime.h and driven through the
 * public snapshot entry point (procfs_generate_node) and the pure
 * formatter:
 *
 *   1. With num_cpus == 65 and a 65-entry accounting ledger, the public
 *      /proc/stat snapshot renders EVERY cpu0: .. cpu64: record exactly
 *      once — the pre-P3 producer stopped at its fixed 8-slot array.
 *   2. procfs_fmt_stat() accepts ncpu == 65 with the spec buffer
 *      (header + per-CPU line capacity) and returns the complete text.
 *   3. A genuinely short buffer still fails closed with -EOVERFLOW; an
 *      exact-length buffer succeeds (the formatter needs room for the
 *      trailing NUL, so size == len is one byte short).
 *   4. ncpu == 0 renders the header only; NULL arguments stay -EINVAL.
 *
 * The ledger lives entirely in this fixture (no global mock_set_num_cpus):
 * every cpu has deterministic epoch/busy/idle values so the rendered
 * bytes are checked, not just the line count.
 */

#include "test_framework.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <fs/procfs.h>
#include <fs/procfs_fmt.h>
#include <fs/vfs.h>
#include <sched/accounting.h>
#include <arch/thermal.h>
#include <memory/pmm.h>

/* Same controlled runtime surface as test_monitor_procfs.c.  The
 * production objects get it via -include on the Makefile rule; the test
 * TU includes it explicitly (the guard makes the duplicate a no-op). */
#include "../mock/procfs_test_runtime.h"

/* ── Controlled runtime surface ───────────────────────────────────── */

procfs_test_task_union_t procfs_test_init_task_union;
spinlock_T task_list_lock = { 1 };
task_t *procfs_test_current;
uint64_t procfs_test_now_ns_storage;

#define LEDGER_CPUS 65u

static struct cpu_usage_snapshot ledger[LEDGER_CPUS];

/* The published CPU count the snapshot producers must follow. */
uint32_t num_cpus = LEDGER_CPUS;

uint64_t arch_clocksource_read_ns(void)
{
    return procfs_test_now_ns_storage;
}

/* Counting slab surface: every snapshot allocation must be released. */
static long kmalloc_balance;

void *kmalloc(size_t size)
{
    void *p = malloc(size ? size : 1);
    if (p)
        kmalloc_balance++;
    return p;
}

size_t kfree(void *ptr)
{
    if (ptr) {
        free(ptr);
        kmalloc_balance--;
    }
    return 0;
}

/* Data-source stubs: the accounting unit keeps its own harness. */
int sched_accounting_read(unsigned cpu, struct cpu_usage_snapshot *out)
{
    if (!out || cpu >= LEDGER_CPUS)
        return -EINVAL;
    *out = ledger[cpu];
    return 0;
}

void pmm_get_stats(struct pmm_stats *out)
{
    memset(out, 0, sizeof(*out));
}

void thermal_read(uint32_t cpu, struct thermal_sample *out)
{
    (void)cpu;
    memset(out, 0, sizeof(*out));
}

/* Only the snapshot producers are under test; the legacy node-read
 * fallback (procfs_read_file) must never be reached here. */
int vfs_read(vfs_node_t *node, uint64_t offset, uint64_t size, void *buffer)
{
    (void)node;
    (void)offset;
    (void)size;
    (void)buffer;
    return -EIO;
}

int procfs_generate_maps(int pid, char *buf, int bufsz)
{
    (void)pid;
    (void)buf;
    (void)bufsz;
    return 0;
}

static void ledger_seed(void)
{
    for (uint32_t c = 0; c < LEDGER_CPUS; c++) {
        ledger[c].busy_ticks = (uint64_t)c * 10u;
        ledger[c].idle_ticks = (uint64_t)c * 10u + 1u;
        ledger[c].epoch      = (uint64_t)c + 1u;
        ledger[c].tick_hz    = 100;
        ledger[c].online     = 1;
        ledger[c].valid      = 1;
    }
}

/* Allocate a snapshot with `ncpu` real trailing entries.  This works for
 * both the old fixed cpu[8] member (extra tail beyond it) and the
 * P3 flexible array member. */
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
        const struct cpu_usage_snapshot *u = &ledger[c % LEDGER_CPUS];
        s->cpu[c].online     = u->online;
        s->cpu[c].valid      = u->valid;
        s->cpu[c].tick_hz    = u->tick_hz;
        s->cpu[c].epoch      = u->epoch;
        s->cpu[c].busy_ticks = u->busy_ticks;
        s->cpu[c].idle_ticks = u->idle_ticks;
    }
    return s;
}

/* ── 1. public snapshot path: num_cpus drives every producer loop ── */

static TEST_FUNC(test_public_snapshot_renders_all_cpus)
{
    ledger_seed();
    num_cpus = LEDGER_CPUS;
    procfs_test_now_ns_storage = 4242;

    const size_t cap = 16384;
    char *buf = malloc(cap);
    assert_true(buf != NULL);
    if (!buf)
        return;

    /* The legacy node read regenerates through the SAME build_stat()
     * producer the per-open snapshot path uses. */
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

    /* procfs_generate_node() frees its own snapshot: no leak. */
    assert_eq(0L, kmalloc_balance);
    free(buf);
}

/* ── 2 + 3. formatter: ncpu == 65 and buffer boundaries ─────────── */

static TEST_FUNC(test_formatter_65_and_buffer_boundaries)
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
    assert_true(n > 0);     /* pre-P3: -EINVAL for ncpu > 8 */
    if (n > 0) {
        /* The spec §3.3.3 budget really covers the rendered text. */
        assert_true((size_t)n <= (size_t)PROCFS_STAT_HDR_CAP +
                    (size_t)LEDGER_CPUS * PROCFS_STAT_LINE_CAP);
        buf[n] = '\0';
        assert_true(strstr(buf, "cpu0:") != NULL);
        assert_true(strstr(buf, "cpu64:") != NULL);
        assert_true(strstr(buf,
            "cpu64:\tonline=1 valid=1 epoch=65 busy=640 idle=641\n") != NULL);

        /* Exact fit: need n bytes plus the trailing NUL. */
        char *exact = malloc((size_t)n + 1);
        assert_true(exact != NULL);
        if (exact) {
            assert_eq(n, procfs_fmt_stat(s, exact, (size_t)n + 1));
            assert_mem_eq(buf, exact, (size_t)n);
            /* One byte short of the full text is a genuine overflow. */
            assert_eq(-EOVERFLOW, procfs_fmt_stat(s, exact, (size_t)n));
            free(exact);
        }
    }

    char tiny[16];
    assert_eq(-EOVERFLOW, procfs_fmt_stat(s, tiny, sizeof(tiny)));
    assert_eq(-EINVAL, procfs_fmt_stat(NULL, buf, cap));

    /* ncpu == 0 is a legal header-only snapshot. */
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

int main(void)
{
    test_public_snapshot_renders_all_cpus();
    test_formatter_65_and_buffer_boundaries();

    printf("\n%s: %d total, %d passed, %d failed\n",
           "test_procfs_stat_dynamic", __test_stats.total,
           __test_stats.passed, __test_stats.failed);
    return __test_stats.failed ? 1 : 0;
}
