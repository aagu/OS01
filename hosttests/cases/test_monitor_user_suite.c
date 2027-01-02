/* @os01-test
 * id: test_monitor_user_suite
 * layer: host
 * subsystem: monitor
 * timing: strict
 * tier: nightly
 * link: monitor-user-suite
 * scenarios: [monitor.monitor.collect, monitor.monitor.model, monitor.monitor.render]
 */
/*
 * test_monitor_user_suite.c — aggregated host test suite for user/monitor
 * (collect.c + model.c + render.c + monitor.c).
 *
 * Aggregates:
 *   - test_monitor_collect (15 cases)
 *   - test_monitor_model   (19 cases)
 *   - test_monitor_render  (21 cases)
 */

#include "test_framework.h"

#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/time.h>

#include <monitor/collect.h>
#include <monitor/model.h>
#include <monitor/render.h>

/* Must match kernel/include/fs/procfs_fmt.h (pinned by test_procfs_suite.c). */
_Static_assert(MONITOR_CPUFREQ_HDR_CAP == 192u, "cpufreq header cap");
_Static_assert(MONITOR_CPUFREQ_LINE_CAP == 256u, "cpufreq line cap");
_Static_assert(MONITOR_CPUFREQ_CAP == 16576u, "cpufreq total cap");

#define HOSTTEST_SUITE_ID "hosttests"

/* ==================== COLLECT ==================== */

/* OS01's errno.h is non-TLS; on the host we keep the shims' errno in a
 * fixture-local variable (the production code never reads errno, it
 * only switches on open()'s -1 return). */
static int fake_errno;
extern int mon_test_errno;
/* ── Production seam: the collect TU is compiled with the libc calls
 * renamed onto these shims (see MONITOR_COLLECT_CFLAGS in the
 * hosttests Makefile).  Signatures match OS01's libc declarations. ── */

int         mon_test_open(const char *path, int flags, ...);
int         mon_test_close(int fd);
int64_t     mon_test_read(int fd, void *buf, uint64_t size);
DIR        *mon_test_opendir(const char *name);
struct dirent *mon_test_readdir(DIR *dir);
int         mon_test_closedir(DIR *dir);
void       *mon_test_malloc(size_t size);
void        mon_test_free(void *ptr);

/* ── Fake file table ─────────────────────────────────────────────── */

#define FAKE_MAX_FILES 48
#define FAKE_MAX_FD    16
#define FAKE_MAX_STATUS_OPENS 64

struct fake_file {
    const char *path;
    const char *text;
    size_t len;
    size_t chunk;        /* 0 = serve the whole file in one read */
    int    missing;      /* open -> -ENOENT (process vanished) */
    int    open_err;     /* if > 0, open fails with this errno */
};

static struct fake_file fake_files[FAKE_MAX_FILES];
static int fake_file_count;

static int  fd_slots[FAKE_MAX_FD];   /* -1 free, -2 external, -4 dir */
static size_t fd_offset[FAKE_MAX_FD];
static int  open_fds;
static int  max_open_fds;
static int  baseline_open_fds;

/* every open of a /proc/<pid>/status records the fd-watermark at open
 * time — the close-before-next-open discipline check reads this */
static int status_opens;
static int open_fds_at_status_open[FAKE_MAX_STATUS_OPENS];

/* fake /proc directory: the name list the next opendir serves */
static const char *dir_names[FAKE_MAX_FILES];
static int dir_name_count;
static DIR *dir_open_dir;
static int  dir_open_idx;

/* ── malloc shim state: fail injection + balance (collect TU only) ── */

static long mon_malloc_balance;
static int  mon_malloc_fail_after;   /* <0 never fail; 0 fail now; n after n */

/* ── Fixture helpers ─────────────────────────────────────────────── */

static void collect_fixture_reset(int baseline)
{
    fake_file_count = 0;
    memset(fake_files, 0, sizeof(fake_files));
    memset(open_fds_at_status_open, 0, sizeof(open_fds_at_status_open));
    status_opens = 0;

    assert_true(baseline >= 0 && baseline < FAKE_MAX_FD);
    for (int i = 0; i < FAKE_MAX_FD; i++)
        fd_slots[i] = (i < baseline) ? -2 : -1;
    baseline_open_fds = baseline;
    open_fds = baseline;
    max_open_fds = baseline;

    dir_name_count = 0;
    dir_open_dir = NULL;
    dir_open_idx = 0;

    mon_malloc_balance = 0;
    mon_malloc_fail_after = -1;
}

static struct fake_file *fixture_add(const char *path, const char *text)
{
    assert_true(fake_file_count < FAKE_MAX_FILES);
    struct fake_file *f = &fake_files[fake_file_count++];
    memset(f, 0, sizeof(*f));
    f->path = path;
    f->text = text;
    f->len = strlen(text);
    return f;
}

static void fixture_dir(const char *const *names, int count)
{
    assert_true(count >= 0 && count <= FAKE_MAX_FILES);
    for (int i = 0; i < count; i++)
        dir_names[i] = names[i];
    dir_name_count = count;
}

/* ── Shim implementations ────────────────────────────────────────── */

static struct fake_file *fake_find(const char *path)
{
    for (int i = 0; i < fake_file_count; i++)
        if (strcmp(fake_files[i].path, path) == 0)
            return &fake_files[i];
    return NULL;
}

int mon_test_open(const char *path, int flags, ...)
{
    (void)flags;
    struct fake_file *f = fake_find(path);
    if (!f || f->missing) {
        fake_errno = ENOENT;
        mon_test_errno = ENOENT;
        return -1;
    }
    if (f->open_err > 0) {
        fake_errno = f->open_err;
        mon_test_errno = f->open_err;
        return -1;
    }
    int fd = -1;
    for (int i = 0; i < FAKE_MAX_FD; i++) {
        if (fd_slots[i] == -1) { fd = i; break; }
    }
    if (fd < 0) {
        fake_errno = EMFILE;
        mon_test_errno = EMFILE;
        return -1;
    }
    fd_slots[fd] = (int)(f - fake_files);
    fd_offset[fd] = 0;
    open_fds++;
    if (open_fds > max_open_fds)
        max_open_fds = open_fds;

    /* record the discipline evidence for status files */
    if (strncmp(path, "/proc/", 6) == 0 &&
        strcmp(path + strlen(path) - 7, "/status") == 0) {
        assert_true(status_opens < FAKE_MAX_STATUS_OPENS);
        open_fds_at_status_open[status_opens++] = open_fds;
    }
    return fd;
}

int mon_test_close(int fd)
{
    if (fd < 0 || fd >= FAKE_MAX_FD || fd_slots[fd] < 0) {
        fake_errno = EBADF;
        return -1;
    }
    fd_slots[fd] = -1;
    open_fds--;
    return 0;
}

int64_t mon_test_read(int fd, void *buf, uint64_t size)
{
    if (fd < 0 || fd >= FAKE_MAX_FD || fd_slots[fd] < 0)
        return -1;
    struct fake_file *f = &fake_files[fd_slots[fd]];
    size_t remaining = f->len - fd_offset[fd];
    size_t limit = f->chunk ? f->chunk : remaining;
    size_t n = remaining < size ? remaining : size;
    if (n > limit)
        n = limit;
    memcpy(buf, f->text + fd_offset[fd], n);
    fd_offset[fd] += n;
    return (int64_t)n;
}

DIR *mon_test_opendir(const char *name)
{
    if (strcmp(name, "/proc") != 0) {
        fake_errno = ENOENT;
        return NULL;
    }
    int fd = -1;
    for (int i = 0; i < FAKE_MAX_FD; i++) {
        if (fd_slots[i] == -1) { fd = i; break; }
    }
    if (fd < 0) {
        fake_errno = EMFILE;
        return NULL;
    }
    fd_slots[fd] = -4;               /* directory handle */
    open_fds++;
    if (open_fds > max_open_fds)
        max_open_fds = open_fds;

    DIR *d = malloc(sizeof(*d));     /* real malloc: not collect's seam */
    assert_not_null(d);
    memset(d, 0, sizeof(*d));
    d->fd = fd;
    dir_open_dir = d;
    dir_open_idx = 0;
    return d;
}

struct dirent *mon_test_readdir(DIR *dir)
{
    if (!dir || dir != dir_open_dir)
        return NULL;
    if (dir_open_idx >= dir_name_count)
        return NULL;
    const char *name = dir_names[dir_open_idx++];
    snprintf(dir->result.d_name, sizeof(dir->result.d_name), "%s", name);
    return &dir->result;
}

int mon_test_closedir(DIR *dir)
{
    if (!dir || dir != dir_open_dir) {
        fake_errno = EBADF;
        return -1;
    }
    fd_slots[dir->fd] = -1;
    open_fds--;
    dir_open_dir = NULL;
    free(dir);
    return 0;
}

void *mon_test_malloc(size_t size)
{
    if (mon_malloc_fail_after == 0)
        return NULL;
    if (mon_malloc_fail_after > 0)
        mon_malloc_fail_after--;
    void *p = malloc(size ? size : 1);
    if (p)
        mon_malloc_balance++;
    return p;
}

void mon_test_free(void *ptr)
{
    if (ptr) {
        free(ptr);
        mon_malloc_balance--;
    }
}

/* ── Shared text fixtures (byte-matched to kernel/fs/procfs_fmt.c) ── */

static const char stat_text[] =
    "Version:\t1\n"
    "SampleNs:  23500000000\n"
    "ExtraKey:  whatever\n"
    "TickHz:  100\n"
    "cpu1:  online=1  valid=1  epoch=7  busy=300  idle=2050\n"
    "cpu0: online=1 valid=1 epoch=7 busy=1200 idle=1150\n"
    "cpu2:  online=0 valid=0 epoch=0 busy=0 idle=0\n";

static const char meminfo_text[] =
    "Version:  1\n"
    "SampleNs: 777\n"
    "PageSize:  2048 kB\n"
    "MemTotal:  6144 kB\n"
    "MemFree:  4096 kB\n"
    "MemUsed:  2048 kB\n";

static const char thermal_text[] =
    "Version:  1\n"
    "State:  unsupported\n"
    "Reason:  backend_unavailable\n"
    "Source:  none\n"
    "SampleNs:  23500000000\n";

/* out-of-order fields + extra whitespace + unknown keys */
static const char status_text_42[] =
    "  RuntimeTicks:   27\n"
    "Version:  1\n"
    "   Name:\tmon\\x0aitor\n"
    "Priority:\t5\n"
    "PPid: 3\n"
    "Pid:\t42\n"
    "State:  R  \n"
    "StrayKey: a = b\n"
    "CPU:  1\n"
    "BirthId: 105\n"
    "StartNs: 18000000000\n"
    "SampleNs: 23500000000\n";

static const char status_text_7[] =
    "Version:\t1\n"
    "Name:\tshell\n"
    "Pid:\t7\n"
    "PPid:\t1\n"
    "State:\tS\n"
    "CPU:\t0\n"
    "Priority:\t2\n"
    "BirthId:\t5001\n"
    "StartNs:\t111\n"
    "SampleNs:\t222\n"
    "RuntimeTicks:\t5\n";

static const char status_text_9[] =
    "Version:\t1\n"
    "Name:\tworker\n"
    "Pid:\t9\n"
    "PPid:\t1\n"
    "State:\tZ\n"
    "CPU:\t3\n"
    "Priority:\t2\n"
    "BirthId:\t5002\n"
    "StartNs:\t333\n"
    "SampleNs:\t444\n"
    "RuntimeTicks:\t9\n";

/* ── 1. /proc/stat ───────────────────────────────────────────────── */

static TEST_FUNC(test_stat_parse)
{
    struct monitor_stat_sample s;
    const char *t;

    /* valid: order-independent, whitespace-tolerant, unknown keys and
     * valid=0 cores kept */
    assert_eq(monitor_parse_stat(stat_text, sizeof(stat_text) - 1, &s), 0);
    assert_eq(s.sampled_ns, 23500000000ULL);
    assert_eq(s.tick_hz, 100);
    assert_eq(s.ncpu, 3);
    assert_eq(s.cpu[0].cpu_id, 0);
    assert_eq(s.cpu[0].busy_ticks, 1200);
    assert_eq(s.cpu[0].idle_ticks, 1150);
    assert_eq(s.cpu[0].epoch, 7);
    assert_eq(s.cpu[0].online, 1);
    assert_eq(s.cpu[0].valid, 1);
    assert_eq(s.cpu[0].tick_hz, 100);
    assert_eq(s.cpu[1].busy_ticks, 300);
    assert_eq(s.cpu[1].idle_ticks, 2050);
    assert_eq(s.cpu[2].valid, 0);          /* unavailable, not fabricated */
    assert_eq(s.cpu[2].busy_ticks, 0);

    /* no trailing newline on the final line is still one line */
    t = "Version:\t1\nSampleNs:\t5\nTickHz:\t100\n"
        "cpu0: online=1 valid=1 epoch=1 busy=2 idle=3";
    assert_eq(monitor_parse_stat(t, strlen(t), &s), 0);
    assert_eq(s.ncpu, 1);
    assert_eq(s.cpu[0].busy_ticks, 2);

    /* ── rejections (spec §6: duplicate/missing/overflow/illegal) ── */
    t = "Version:\t1\nVersion:\t1\nSampleNs:\t5\nTickHz:\t100\n";
    assert_eq(monitor_parse_stat(t, strlen(t), &s), -EINVAL);   /* dup Version */
    t = "Version:\t1\nSampleNs:\t5\nSampleNs:\t6\nTickHz:\t100\n";
    assert_eq(monitor_parse_stat(t, strlen(t), &s), -EINVAL);   /* dup SampleNs */
    t = "Version:\t2\nSampleNs:\t5\nTickHz:\t100\n";
    assert_eq(monitor_parse_stat(t, strlen(t), &s), -EINVAL);   /* bad Version */
    t = "SampleNs:\t5\nTickHz:\t100\n";
    assert_eq(monitor_parse_stat(t, strlen(t), &s), -EINVAL);   /* no Version */
    t = "Version:\t1\nTickHz:\t100\n";
    assert_eq(monitor_parse_stat(t, strlen(t), &s), -EINVAL);   /* no SampleNs */
    t = "Version:\t1\nSampleNs:\t5\n";
    assert_eq(monitor_parse_stat(t, strlen(t), &s), -EINVAL);   /* no TickHz */
    t = "Version:\t1\nSampleNs:\t5\nTickHz:\t100\n"
        "cpu0: online=1 valid=1 epoch=1 busy=18446744073709551616 idle=0\n";
    assert_eq(monitor_parse_stat(t, strlen(t), &s), -EINVAL);   /* u64 overflow */
    t = "Version:\t1\nSampleNs:\t5\nTickHz:\t100\n"
        "cpu0: online=1 valid=1 epoch=1 busy=1 idle=0\n"
        "cpu0: online=1 valid=1 epoch=1 busy=2 idle=3\n";
    assert_eq(monitor_parse_stat(t, strlen(t), &s), -EINVAL);   /* dup cpu line */
    t = "Version:\t1\nSampleNs:\t5\nTickHz:\t100\n"
        "cpu64: online=1 valid=1 epoch=1 busy=1 idle=1\n";
    assert_eq(monitor_parse_stat(t, strlen(t), &s), -EINVAL);   /* beyond 64-core */
    t = "Version:\t1\nSampleNs:\t5\nTickHz:\t100\n"
        "cpu0: online=2 valid=1 epoch=1 busy=1 idle=1\n";
    assert_eq(monitor_parse_stat(t, strlen(t), &s), -EINVAL);   /* illegal online */
    t = "Version:\t1\nSampleNs:\t5\nTickHz:\t100\n"
        "cpu0: online=1 valid=1 epoch=1 busy=1\n";
    assert_eq(monitor_parse_stat(t, strlen(t), &s), -EINVAL);   /* missing idle */
    t = "Version:\t1\nSampleNs:\t5\nTickHz:\t100\n"
        "cpu0: online=1 valid=1 epoch=1 busy=1 idle=1 busy=2\n";
    assert_eq(monitor_parse_stat(t, strlen(t), &s), -EINVAL);   /* dup subfield */
    t = "Version:\t1\nSampleNs:\t5\nTickHz:\t100\n"
        "cpu0: online=1 valid=1 epoch str=2 busy=1 idle=1\n";
    assert_eq(monitor_parse_stat(t, strlen(t), &s), -EINVAL);   /* malformed */
    t = "Version:\t1\nSampleNs:\t5\nTickHz:\t100\n"
        "cpu: online=1 valid=1 epoch=1 busy=1 idle=1\n";
    assert_eq(monitor_parse_stat(t, strlen(t), &s), -EINVAL);   /* no index */
    t = "Version:\t1\nSampleNs:\t5\nTickHz:\t100\n"
        "cpu0: online=1 valid=1 epoch=1 busy=1 idle=1\njunk-no-colon\n";
    assert_eq(monitor_parse_stat(t, strlen(t), &s), -EINVAL);   /* junk line */
    assert_eq(monitor_parse_stat(NULL, 0, &s), -EINVAL);
}

/* ── 2. /proc/meminfo (§4.1: kB kept, T/U/F, T=0 invalid) ────────── */

static TEST_FUNC(test_meminfo_parse)
{
    struct monitor_mem_sample m;
    const char *t;

    assert_eq(monitor_parse_meminfo(meminfo_text,
                                    sizeof(meminfo_text) - 1, &m), 0);
    assert_eq(m.sampled_ns, 777);
    assert_eq(m.total_bytes, 6144ULL * 1024);      /* T */
    assert_eq(m.used_bytes, 2048ULL * 1024);       /* U */
    assert_eq(m.free_bytes, 4096ULL * 1024);       /* F */

    t = "Version:\t1\nSampleNs:\t1\nMemTotal:\t0 kB\nMemUsed:\t0 kB\n"
        "MemFree:\t0 kB\n";
    assert_eq(monitor_parse_meminfo(t, strlen(t), &m), -EINVAL); /* T=0 */
    t = "Version:\t1\nSampleNs:\t1\nMemTotal:\t18014398509481984 kB\n"
        "MemUsed:\t0 kB\nMemFree:\t0 kB\n";
    assert_eq(monitor_parse_meminfo(t, strlen(t), &m), -EINVAL); /* kB*2^10 ovf */
    t = "Version:\t1\nSampleNs:\t1\nMemTotal:\t1 kB\nMemFree:\t0 kB\n";
    assert_eq(monitor_parse_meminfo(t, strlen(t), &m), -EINVAL); /* no MemUsed */
    t = "Version:\t1\nSampleNs:\t1\nMemTotal:\t1 kB\nMemTotal:\t2 kB\n"
        "MemUsed:\t0 kB\nMemFree:\t0 kB\n";
    assert_eq(monitor_parse_meminfo(t, strlen(t), &m), -EINVAL); /* dup total */
    t = "Version:\t0\nSampleNs:\t1\nMemTotal:\t1 kB\nMemUsed:\t0 kB\n"
        "MemFree:\t0 kB\n";
    assert_eq(monitor_parse_meminfo(t, strlen(t), &m), -EINVAL);
    t = "Version:\t1\nSampleNs:\tx\nMemTotal:\t1 kB\nMemUsed:\t0 kB\n"
        "MemFree:\t0 kB\n";
    assert_eq(monitor_parse_meminfo(t, strlen(t), &m), -EINVAL); /* non-numeric */
}

/* ── 3. /proc/<pid>/status + Name decoding ───────────────────────── */

/* complete status tail (string literal, so it concatenates onto the
 * single-line Name fixtures below) */
#define STATUS_TAIL \
    "Pid:\t1\nPPid:\t0\nState:\tR\nCPU:\t0\nBirthId:\t1\nStartNs:\t1\n" \
    "SampleNs:\t1\nRuntimeTicks:\t0\n"

static TEST_FUNC(test_status_parse_and_name_decode)
{
    struct monitor_process_sample p;
    const char *t;

    assert_eq(monitor_parse_status(status_text_42,
                                   sizeof(status_text_42) - 1, &p), 0);
    assert_eq(p.pid, 42);
    assert_eq(p.ppid, 3);
    assert_eq(p.birth_id, 105);
    assert_eq(p.start_ns, 18000000000ULL);
    assert_eq(p.sampled_ns, 23500000000ULL);
    assert_eq(p.runtime_ticks, 27);
    assert_eq(p.last_cpu, 1);
    assert_eq(p.state, 'R');
    assert_str_eq(p.comm, "mon\nitor");       /* \x0a decoded */
    assert_eq(strlen(p.comm), 8);   /* m,o,n,\n,i,t,o,r */

    /* duplicate BirthId fixture */
    {
        const char dup[] =
            "Version:\t1\nName:\tdupe\nPid:\t5\nPPid:\t1\nState:\tR\n"
            "CPU:\t0\nBirthId:\t9\nBirthId:\t9\nStartNs:\t1\n"
            "SampleNs:\t2\nRuntimeTicks:\t3\n";
        int parse_result = monitor_parse_status(dup, sizeof(dup) - 1, &p);
        assert(parse_result == -EINVAL); /* duplicate BirthId fixture */
    }

    /* missing required field (no RuntimeTicks) */
    t = "Version:\t1\nName:\tx\nPid:\t5\nPPid:\t1\nState:\tR\nCPU:\t0\n"
        "BirthId:\t9\nStartNs:\t1\nSampleNs:\t2\n";
    assert_eq(monitor_parse_status(t, strlen(t), &p), -EINVAL);
    /* duplicate Pid */
    t = "Version:\t1\nName:\tx\nPid:\t5\nPid:\t6\nPPid:\t1\nState:\tR\n"
        "CPU:\t0\nBirthId:\t9\nStartNs:\t1\nSampleNs:\t2\n"
        "RuntimeTicks:\t3\n";
    assert_eq(monitor_parse_status(t, strlen(t), &p), -EINVAL);
    /* Version unsupported */
    t = "Version:\t2\nName:\tx\nPid:\t5\nPPid:\t1\nState:\tR\nCPU:\t0\n"
        "BirthId:\t9\nStartNs:\t1\nSampleNs:\t2\nRuntimeTicks:\t3\n";
    assert_eq(monitor_parse_status(t, strlen(t), &p), -EINVAL);
    /* numeric overflow */
    t = "Version:\t1\nName:\tx\nPid:\t18446744073709551616\nPPid:\t1\n"
        "State:\tR\nCPU:\t0\nBirthId:\t9\nStartNs:\t1\nSampleNs:\t2\n"
        "RuntimeTicks:\t3\n";
    assert_eq(monitor_parse_status(t, strlen(t), &p), -EINVAL);
    /* CPU beyond u32 */
    t = "Version:\t1\nName:\tx\nPid:\t5\nPPid:\t1\nState:\tR\n"
        "CPU:\t4294967296\nBirthId:\t9\nStartNs:\t1\nSampleNs:\t2\n"
        "RuntimeTicks:\t3\n";
    assert_eq(monitor_parse_status(t, strlen(t), &p), -EINVAL);
    /* illegal state letter */
    t = "Version:\t1\nName:\tx\nPid:\t5\nPPid:\t1\nState:\tX\nCPU:\t0\n"
        "BirthId:\t9\nStartNs:\t1\nSampleNs:\t2\nRuntimeTicks:\t3\n";
    assert_eq(monitor_parse_status(t, strlen(t), &p), -EINVAL);
    /* kernel unknown-state marker '?' (procfs_snap.c snap_state_char
     * fallback): well-formed file must parse and keep the process row
     * with the state preserved — not silently dropped */
    t = "Version:\t1\nName:\todd\nPid:\t5\nPPid:\t1\nState:\t?\nCPU:\t2\n"
        "BirthId:\t9\nStartNs:\t1\nSampleNs:\t2\nRuntimeTicks:\t3\n";
    assert_eq(monitor_parse_status(t, strlen(t), &p), 0);
    assert_eq(p.state, '?');
    assert_eq(p.pid, 5);
    assert_eq(p.last_cpu, 2);
    /* multi-char state */
    t = "Version:\t1\nName:\tx\nPid:\t5\nPPid:\t1\nState:\tRS\nCPU:\t0\n"
        "BirthId:\t9\nStartNs:\t1\nSampleNs:\t2\nRuntimeTicks:\t3\n";
    assert_eq(monitor_parse_status(t, strlen(t), &p), -EINVAL);
    /* non-numeric BirthId */
    t = "Version:\t1\nName:\tx\nPid:\t5\nPPid:\t1\nState:\tR\nCPU:\t0\n"
        "BirthId:\tnine\nStartNs:\t1\nSampleNs:\t2\nRuntimeTicks:\t3\n";
    assert_eq(monitor_parse_status(t, strlen(t), &p), -EINVAL);
    assert_eq(monitor_parse_status(NULL, 0, &p), -EINVAL);

    /* ── Name decoding rules (spec §6) ───────────────────────────── */

    /* round trip: newline, backslash, colon, high byte */
    {
        /* bytes: a \n \ : 0xe9 z -> encoded "a\x0a" "\\" ":" "\xe9" "z" */
        char scratch[512];
        const char enc_head[] = "Version:\t1\nName:\ta\\x0a\\\\:\\xe9z\n";
        memcpy(scratch, enc_head, sizeof(enc_head) - 1);
        memcpy(scratch + sizeof(enc_head) - 1, STATUS_TAIL,
               sizeof(STATUS_TAIL));
        size_t enc_len = sizeof(enc_head) - 1 + sizeof(STATUS_TAIL) - 1;
        assert_eq(monitor_parse_status(scratch, enc_len, &p), 0);
        const unsigned char expect[] = { 'a', '\n', '\\', ':', 0xe9, 'z', 0 };
        assert_eq(strlen(p.comm), 6);
        assert_mem_eq(expect, p.comm, 7);

        /* decoded name is a copy: wiping the temporary text must not
         * affect the output (no pointer into the text survives) */
        memset(scratch, 0xEE, sizeof(scratch));
        assert_mem_eq(expect, p.comm, 7);
    }

    /* ':' inside the name belongs to the value, not a new key */
    {
        char scratch[512];
        const char enc_head[] = "Version:\t1\nName:\tkey:like\\x3aname\n";
        memcpy(scratch, enc_head, sizeof(enc_head) - 1);
        memcpy(scratch + sizeof(enc_head) - 1, STATUS_TAIL,
               sizeof(STATUS_TAIL));
        assert_eq(monitor_parse_status(
            scratch, sizeof(enc_head) - 1 + sizeof(STATUS_TAIL) - 1, &p), 0);
        assert_str_eq(p.comm, "key:like:name");
    }

    /* 63-byte name ok, 64 -> rejected */
    {
        char enc[512];
        char name[80];
        int n;
        memset(name, 'a', 63); name[63] = '\0';
        n = snprintf(enc, sizeof(enc),
            "Version:\t1\nName:\t%s\n%s", name, STATUS_TAIL);
        assert_true(n > 0);
        assert_eq(monitor_parse_status(enc, (size_t)n, &p), 0);
        assert_eq(strlen(p.comm), 63);

        memset(name, 'b', 64); name[64] = '\0';
        n = snprintf(enc, sizeof(enc),
            "Version:\t1\nName:\t%s\n%s", name, STATUS_TAIL);
        assert_eq(monitor_parse_status(enc, (size_t)n, &p), -EINVAL);
    }

    /* unknown escape */
    t = "Version:\t1\nName:\tbad\\qesc\n" STATUS_TAIL;
    assert_eq(monitor_parse_status(t, strlen(t), &p), -EINVAL);
    /* incomplete escape at end of line (no hex digits) */
    t = "Version:\t1\nName:\tterm\\x\n" STATUS_TAIL;
    assert_eq(monitor_parse_status(t, strlen(t), &p), -EINVAL);
    /* truncated \xHH (one hex digit before newline) */
    t = "Version:\t1\nName:\tterm\\xD\n" STATUS_TAIL;
    assert_eq(monitor_parse_status(t, strlen(t), &p), -EINVAL);
    /* non-hex digits after \x */
    t = "Version:\t1\nName:\tzz\\xzz\n" STATUS_TAIL;
    assert_eq(monitor_parse_status(t, strlen(t), &p), -EINVAL);
    /* escape marker at the very end of the text */
    t = "Version:\t1\nName:\tends\\";
    assert_eq(monitor_parse_status(t, strlen(t), &p), -EINVAL);
    /* decoded NUL rejected */
    t = "Version:\t1\nName:\tnul\\x00byte\n" STATUS_TAIL;
    assert_eq(monitor_parse_status(t, strlen(t), &p), -EINVAL);
    /* unknown uppercase marker is not an accepted escape either */
    t = "Version:\t1\nName:\tnul\\X00byte\n" STATUS_TAIL;
    assert_eq(monitor_parse_status(t, strlen(t), &p), -EINVAL);
}

/* ── 4. /proc/thermal ────────────────────────────────────────────── */

static TEST_FUNC(test_thermal_parse)
{
    struct monitor_thermal_sample t;
    const char *t2;

    assert_eq(monitor_parse_thermal(thermal_text,
                                    sizeof(thermal_text) - 1, &t), 0);
    assert_eq(t.state, MONITOR_THERMAL_STATE_UNSUPPORTED);
    assert_eq(t.reason, MONITOR_THERMAL_REASON_BACKEND_UNAVAILABLE);
    assert_eq(t.source, MONITOR_THERMAL_SOURCE_NONE);
    assert_eq(t.sampled_ns, 23500000000ULL);

    /* fixed reason table per Task 4 */
    static const struct { const char *s; int v; } reasons[] = {
        { "none",               MONITOR_THERMAL_REASON_NONE },
        { "backend_unavailable", MONITOR_THERMAL_REASON_BACKEND_UNAVAILABLE },
        { "hypervisor",         MONITOR_THERMAL_REASON_HYPERVISOR },
        { "vendor",             MONITOR_THERMAL_REASON_VENDOR },
        { "no_dts",             MONITOR_THERMAL_REASON_NO_DTS },
        { "model",              MONITOR_THERMAL_REASON_MODEL },
        { "not_ready",          MONITOR_THERMAL_REASON_NOT_READY },
        { "worker_start",       MONITOR_THERMAL_REASON_WORKER_START },
        { "msr",                MONITOR_THERMAL_REASON_MSR },
        { "target",             MONITOR_THERMAL_REASON_TARGET },
        { "reading",            MONITOR_THERMAL_REASON_READING },
    };
    for (size_t i = 0; i < sizeof(reasons) / sizeof(reasons[0]); i++) {
        char buf[256];
        int n = snprintf(buf, sizeof(buf),
            "Version:\t1\nState:\tunsupported\nReason:\t%s\n"
            "Source:\tnone\nSampleNs:\t9\n", reasons[i].s);
        assert_true(n > 0);
        assert_eq(monitor_parse_thermal(buf, (size_t)n, &t), 0);
        assert_eq(t.reason, reasons[i].v);
    }

    /* unknown reason keeps an unknown marker, never a normal one; the
     * file is still well-formed — usability is decided by State */
    t2 = "Version:\t1\nState:\tunsupported\nReason:\twarp_core\n"
         "Source:\tnone\nSampleNs:\t9\n";
    assert_eq(monitor_parse_thermal(t2, strlen(t2), &t), 0);
    assert_eq(t.reason, MONITOR_THERMAL_REASON_UNKNOWN);
    assert_true(t.state != MONITOR_THERMAL_STATE_OK);

    /* unknown source keeps an unknown marker */
    t2 = "Version:\t1\nState:\tunsupported\nReason:\tnone\n"
         "Source:\ttea_leaves\nSampleNs:\t9\n";
    assert_eq(monitor_parse_thermal(t2, strlen(t2), &t), 0);
    assert_eq(t.source, MONITOR_THERMAL_SOURCE_UNKNOWN);

    /* state=ok carries the value + owning CPU */
    t2 = "Version:\t1\nState:\tok\nReason:\treading\nSource:\tcore_dts\n"
         "SampleNs:\t5\nTempMilliC:\t-12500\nCpuId:\t0\n";
    assert_eq(monitor_parse_thermal(t2, strlen(t2), &t), 0);
    assert_eq(t.state, MONITOR_THERMAL_STATE_OK);
    assert_eq(t.temp_mc, -12500);
    assert_eq(t.cpu_id, 0);
    assert_eq(t.source, MONITOR_THERMAL_SOURCE_CORE_DTS);

    /* soc_sensor source (e.g. Raspberry Pi 5 BCM2712 AVS RO) */
    t2 = "Version:\t1\nState:\tok\nReason:\treading\nSource:\tsoc_sensor\n"
         "SampleNs:\t5000000000\nTempMilliC:\t48250\nCpuId:\t0\n";
    assert_eq(monitor_parse_thermal(t2, strlen(t2), &t), 0);
    assert_eq(t.state, MONITOR_THERMAL_STATE_OK);
    assert_eq(t.reason, MONITOR_THERMAL_REASON_READING);
    assert_eq(t.source, MONITOR_THERMAL_SOURCE_SOC_SENSOR);
    assert_eq(t.temp_mc, 48250);
    assert_eq(t.cpu_id, 0);
    assert_eq(t.sampled_ns, 5000000000ULL);

    /* every kernel-table state string parses; usability is the state */
    {
        static const struct { const char *s; int v; } states[] = {
            { "ok",          MONITOR_THERMAL_STATE_OK },
            { "unsupported", MONITOR_THERMAL_STATE_UNSUPPORTED },
            { "invalid",     MONITOR_THERMAL_STATE_INVALID },
            { "read_error",  MONITOR_THERMAL_STATE_READ_ERROR },
            { "stale",       MONITOR_THERMAL_STATE_STALE },
            { "unknown",     MONITOR_THERMAL_STATE_UNKNOWN },
        };
        for (size_t i = 0; i < sizeof(states) / sizeof(states[0]); i++) {
            char buf[256];
            int n;
            /* state=ok must additionally carry the value fields */
            if (states[i].v == MONITOR_THERMAL_STATE_OK)
                n = snprintf(buf, sizeof(buf),
                    "Version:\t1\nState:\tok\nReason:\tnone\n"
                    "Source:\tnone\nSampleNs:\t9\nTempMilliC:\t1\n"
                    "CpuId:\t0\n");
            else
                n = snprintf(buf, sizeof(buf),
                    "Version:\t1\nState:\t%s\nReason:\tnone\n"
                    "Source:\tnone\nSampleNs:\t9\n", states[i].s);
            assert_true(n > 0);
            assert_eq(monitor_parse_thermal(buf, (size_t)n, &t), 0);
            assert_eq(t.state, states[i].v);
        }
    }

    /* rejections */
    t2 = "Version:\t1\nState:\tok\nReason:\treading\nSource:\tcore_dts\n"
         "SampleNs:\t5\nCpuId:\t0\n";
    assert_eq(monitor_parse_thermal(t2, strlen(t2), &t),
              -EINVAL);                          /* ok without TempMilliC */
    t2 = "Version:\t1\nState:\tok\nReason:\treading\nSource:\tcore_dts\n"
         "SampleNs:\t5\nTempMilliC:\t1\n";
    assert_eq(monitor_parse_thermal(t2, strlen(t2), &t),
              -EINVAL);                          /* ok without CpuId */
    t2 = "Version:\t1\nState:\tmeltdown\nReason:\tnone\nSource:\tnone\n"
         "SampleNs:\t5\n";
    assert_eq(monitor_parse_thermal(t2, strlen(t2), &t),
              -EINVAL);                          /* unknown state string */
    t2 = "Version:\t1\nState:\tok\nState:\tok\nReason:\tnone\n"
         "Source:\tnone\nSampleNs:\t5\nTempMilliC:\t1\nCpuId:\t0\n";
    assert_eq(monitor_parse_thermal(t2, strlen(t2), &t),
              -EINVAL);                          /* duplicate State */
    t2 = "Version:\t1\nState:\tok\nReason:\tnone\nSource:\tnone\n";
    assert_eq(monitor_parse_thermal(t2, strlen(t2), &t),
              -EINVAL);                          /* missing SampleNs */
    t2 = "Version:\t7\nState:\tok\nReason:\tnone\nSource:\tnone\n"
         "SampleNs:\t5\nTempMilliC:\t1\nCpuId:\t0\n";
    assert_eq(monitor_parse_thermal(t2, strlen(t2), &t), -EINVAL);
    t2 = "Version:\t1\nState:\tok\nReason:\tnone\nSource:\tnone\n"
         "SampleNs:\t5\nTempMilliC:\t2147483648\nCpuId:\t0\n";
    assert_eq(monitor_parse_thermal(t2, strlen(t2), &t),
              -EINVAL);                          /* int32 overflow */
    t2 = "Version:\t1\nState:\tok\nReason:\tnone\nSource:\tnone\n"
         "SampleNs:\t5\nTempMilliC:\tabs\nCpuId:\t0\n";
    assert_eq(monitor_parse_thermal(t2, strlen(t2), &t), -EINVAL);
    assert_eq(monitor_parse_thermal(NULL, 0, &t), -EINVAL);
}

/* ── 5. monitor_collect: scan, fd discipline, dedup, ENOENT ──────── */

/* Generated per-PID status texts in STATIC storage (fixture_add keeps
 * the pointers; the file's Pid matches its directory entry, as the
 * real kernel guarantees). */
static char gen_path[24][64];
static char gen_text[24][512];
static char gen_dname[24][16];

static const char *gen_status(int slot, int pid)
{
    snprintf(gen_path[slot], sizeof(gen_path[slot]), "/proc/%d/status", pid);
    snprintf(gen_dname[slot], sizeof(gen_dname[slot]), "%d", pid);
    snprintf(gen_text[slot], sizeof(gen_text[slot]),
        "Version:\t1\nName:\tapp%d\nPid:\t%d\nPPid:\t1\nState:\tR\n"
        "CPU:\t%u\nPriority:\t2\nBirthId:\t%d\nStartNs:\t10\n"
        "SampleNs:\t20\nRuntimeTicks:\t%d\n",
        pid, pid, (unsigned)(pid % 8), 500 + pid, pid);
    return gen_path[slot];
}

static TEST_FUNC(test_collect_scan_and_fd_discipline)
{
    struct monitor_sample s = { 0 };

    collect_fixture_reset(5);   /* pretend stdin/out/err + 2 more already open */

    fixture_add("/proc/stat", stat_text);
    fixture_add("/proc/thermal", thermal_text);
    fixture_add("/proc/meminfo", meminfo_text);
    /* gen_status fills the static slot first; the returned path and
     * the filled text are then handed to fixture_add (no argument
     * evaluation-order dependence) */
    const char *st0 = gen_status(0, 10);
    fixture_add(st0, gen_text[0]);
    const char *st1 = gen_status(1, 11);
    fixture_add(st1, gen_text[1]);
    const char *st2 = gen_status(2, 12);
    fixture_add(st2, gen_text[2]);

    {
        static const char *names[] = { "10", "11", "12", "sh", "cpuinfo" };
        fixture_dir(names, 5);   /* non-decimal names must be skipped */
    }

    assert_eq(monitor_collect(&s), 0);
    assert_true(s.stat_valid);
    assert_true(s.mem_valid);
    assert_true(s.thermal_valid);
    assert_eq(s.nprocesses, 3);
    assert_str_eq(s.processes[0].comm, "app10");
    assert_eq(s.processes[0].pid, 10);
    assert_eq(s.processes[0].birth_id, 510);
    assert_str_eq(s.processes[1].comm, "app11");
    assert_eq(s.processes[1].pid, 11);
    assert_eq(s.processes[2].pid, 12);
    assert_eq(s.processes[2].state, 'R');

    /* fd discipline: directory handle + one status file, and every
     * status file was closed before the next one was opened */
    assert(max_open_fds <= baseline_open_fds + 2);
    assert_eq(max_open_fds, baseline_open_fds + 2);
    assert_eq(status_opens, 3);
    for (int i = 0; i < status_opens; i++)
        assert_eq(open_fds_at_status_open[i], baseline_open_fds + 2);
    assert_eq(open_fds, baseline_open_fds);          /* all released */
    assert_eq(mon_malloc_balance, 1);    /* the round's live array */

    monitor_sample_destroy(&s);
    assert_eq(mon_malloc_balance, 0);

    /* destroy is idempotent / safe on an already-destroyed struct */
    monitor_sample_destroy(&s);
    assert_eq(mon_malloc_balance, 0);
    assert_null(s.processes);
}

/* coherent record: the status Pid matches its /proc directory entry */
static const char status_text_coherent_30[] =
    "Version:\t1\nName:\tcoherent\nPid:\t30\nPPid:\t1\n"
    "State:\tR\nCPU:\t0\nBirthId:\t30\nStartNs:\t1\n"
    "SampleNs:\t1\nRuntimeTicks:\t1\n";

/* incoherent: /proc/31/status claims Pid 99 -> record dropped, because
 * the directory entry is the task identity (spec §5.2) */
static const char status_text_incoherent[] =
    "Version:\t1\nName:\tsneaky\nPid:\t99\nPPid:\t1\n"
    "State:\tR\nCPU:\t0\nBirthId:\t31\nStartNs:\t1\n"
    "SampleNs:\t1\nRuntimeTicks:\t1\n";

static const char status_text_dup_pid[] =
    "Version:\t1\nName:\tdup\nPid:\t13\nPid:\t13\nPPid:\t1\n"
    "State:\tR\nCPU:\t0\nBirthId:\t1\nStartNs:\t1\n"
    "SampleNs:\t1\nRuntimeTicks:\t1\n";

static TEST_FUNC(test_collect_dedup_enoent_invalid_drop)
{
    struct monitor_sample s = { 0 };
    struct fake_file *st10, *st11;

    collect_fixture_reset(3);
    fixture_add("/proc/stat", stat_text);
    fixture_add("/proc/thermal", thermal_text);
    fixture_add("/proc/meminfo", meminfo_text);
    const char *dst0 = gen_status(0, 10);
    const char *dst2 = gen_status(2, 12);
    const char *dst1 = gen_status(1, 11);
    st10 = fixture_add(dst0, gen_text[0]);
    fixture_add(dst2, gen_text[2]);
    fixture_add("/proc/13/status", status_text_dup_pid);  /* invalid */
    st11 = fixture_add(dst1, gen_text[1]);
    (void)st10;
    fixture_add("/proc/30/status", status_text_coherent_30);
    fixture_add("/proc/31/status", status_text_incoherent);

    /* duplicate directory entries for the same PID must dedup, a
     * vanished PID (ENOENT) is skipped, an invalid status only drops
     * that one process, and an incoherent Pid drops the record */
    {
        static const char *names[] = {
            "10", "10", "11", "12", "13", "30", "31",
        };
        fixture_dir(names, 7);
    }
    assert_eq(monitor_collect(&s), 0);
    assert_eq(s.nprocesses, 4);      /* 10 deduped, 13 dropped, 31 dropped */
    assert_eq(s.processes[3].pid, 30);
    assert_str_eq(s.processes[3].comm, "coherent");
    assert_eq(s.processes[0].pid, 10);
    assert_eq(s.processes[1].pid, 11);
    assert_eq(s.processes[2].pid, 12);
    assert_eq(open_fds, baseline_open_fds);
    assert_eq(mon_malloc_balance, 1);    /* the round's live array */
    monitor_sample_destroy(&s);

    /* now let PIDs 10 and 11 vanish between readdir and open */
    st10->missing = 1;
    st11->missing = 1;
    {
        static const char *names[] = { "10", "11", "12" };
        fixture_dir(names, 3);
    }
    assert_eq(monitor_collect(&s), 0);
    assert_eq(s.nprocesses, 1);
    assert_eq(s.processes[0].pid, 12);
    assert_eq(open_fds, baseline_open_fds);
    assert_eq(mon_malloc_balance, 1);    /* the round's live array */
    monitor_sample_destroy(&s);
    assert_eq(mon_malloc_balance, 0);
}

static TEST_FUNC(test_collect_overlong_and_metric_isolation)
{
    struct monitor_sample s = { 0 };
    static char big_stat[MONITOR_STAT_CAP + 128];
    static char big_status[5000];

    collect_fixture_reset(2);

    /* /proc/stat beyond the 8-core protocol cap -> that metric invalid,
     * everything else unaffected */
    memset(big_stat, 'x', sizeof(big_stat) - 2);
    big_stat[sizeof(big_stat) - 2] = '\n';
    big_stat[sizeof(big_stat) - 1] = '\0';
    fixture_add("/proc/stat", big_stat);
    fixture_add("/proc/thermal", thermal_text);
    fixture_add("/proc/meminfo", meminfo_text);
    fixture_add(gen_status(0, 20), gen_text[0]);

    /* overlong status file -> that PID dropped */
    memset(big_status, 'y', sizeof(big_status) - 2);
    big_status[sizeof(big_status) - 2] = '\n';
    big_status[sizeof(big_status) - 1] = '\0';
    fixture_add("/proc/21/status", big_status);

    {
        static const char *names[] = { "20", "21" };
        fixture_dir(names, 2);
    }

    assert_eq(monitor_collect(&s), 0);
    assert_false(s.stat_valid);
    assert_true(s.mem_valid);
    assert_true(s.thermal_valid);
    assert_eq(s.nprocesses, 1);
    assert_eq(s.processes[0].pid, 20);
    assert_eq(open_fds, baseline_open_fds);
    monitor_sample_destroy(&s);

    /* a missing/unparseable metric file invalidates only that metric */
    collect_fixture_reset(2);
    fixture_add("/proc/stat", stat_text);
    fixture_add("/proc/thermal", thermal_text);
    fixture_add("/proc/meminfo", "invalid garbage, no keys\n");
    {
        const char *p20 = gen_status(1, 20);
        fixture_add(p20, gen_text[1]);
        static const char *names[] = { "20" };
        fixture_dir(names, 1);
    }
    assert_eq(monitor_collect(&s), 0);
    assert_true(s.stat_valid);
    assert_true(s.thermal_valid);
    assert_false(s.mem_valid);
    assert_eq(s.nprocesses, 1);
    monitor_sample_destroy(&s);
}

static TEST_FUNC(test_collect_oom_rolls_back_round)
{
    struct monitor_sample s = { 0 };

    collect_fixture_reset(3);
    fixture_add("/proc/stat", stat_text);
    fixture_add("/proc/thermal", thermal_text);
    fixture_add("/proc/meminfo", meminfo_text);
    fixture_add(gen_status(0, 10), gen_text[0]);
    fixture_add(gen_status(1, 11), gen_text[1]);
    {
        static const char *names[] = { "10", "11" };
        fixture_dir(names, 2);
    }

    /* fail the very first allocation (the round's process array) */
    mon_malloc_fail_after = 0;
    assert_eq(monitor_collect(&s), -ENOMEM);
    assert_null(s.processes);
    assert_eq(s.nprocesses, 0);
    assert_eq(open_fds, baseline_open_fds);      /* dir handle released */
    assert_eq(mon_malloc_balance, 0);            /* nothing leaked */
    monitor_sample_destroy(&s);
    assert_eq(mon_malloc_balance, 0);

    /* recover */
    mon_malloc_fail_after = -1;
    assert_eq(monitor_collect(&s), 0);
    assert_eq(s.nprocesses, 2);
    assert_eq(mon_malloc_balance, 1);            /* one live array */
    monitor_sample_destroy(&s);
    assert_eq(mon_malloc_balance, 0);

    /* growth path: the array must grow past its initial capacity, and
     * a failed growth frees the round's partial array */
    collect_fixture_reset(3);
    fixture_add("/proc/stat", stat_text);
    fixture_add("/proc/thermal", thermal_text);
    fixture_add("/proc/meminfo", meminfo_text);
    {
        static const char *names[20];
        for (int i = 0; i < 20; i++) {
            const char *path = gen_status(3 + i, 100 + i);  /* slots 3..22 */
            fixture_add(path, gen_text[3 + i]);
            names[i] = gen_dname[3 + i];    /* bare decimal PID name */
        }
        fixture_dir(names, 20);
    }

    mon_malloc_fail_after = 2;   /* stat_buf + initial array ok, growth fails */
    assert_eq(monitor_collect(&s), -ENOMEM);
    assert_null(s.processes);
    assert_eq(s.nprocesses, 0);
    assert_eq(open_fds, baseline_open_fds);
    assert_eq(mon_malloc_balance, 0);
    monitor_sample_destroy(&s);
    assert_eq(mon_malloc_balance, 0);

    mon_malloc_fail_after = -1;
    assert_eq(monitor_collect(&s), 0);
    assert_eq(s.nprocesses, 20);
    assert_eq(open_fds, baseline_open_fds);
    monitor_sample_destroy(&s);
    assert_eq(mon_malloc_balance, 0);
}

/* Fragment every field (including the escaped Name) across read calls. */
static TEST_FUNC(test_collect_short_reads)
{
    static const size_t chunks[] = { 1, 2, 7, 31 };
    static const char *names[] = { "42", "7" };
    for (size_t c = 0; c < sizeof(chunks) / sizeof(chunks[0]); c++) {
        struct monitor_sample s = { 0 };
        collect_fixture_reset(5);
        fixture_add("/proc/stat", stat_text)->chunk = chunks[c];
        fixture_add("/proc/meminfo", meminfo_text)->chunk = chunks[c];
        fixture_add("/proc/thermal", thermal_text)->chunk = chunks[c];
        fixture_add("/proc/42/status", status_text_42)->chunk = chunks[c];
        fixture_add("/proc/7/status", status_text_7)->chunk = chunks[c];
        fixture_dir(names, 2);
        /* Reuse the target to exercise replacement of the previous round. */
        for (int round = 0; round < 2; round++) {
            assert_eq(monitor_collect(&s), 0);
            assert_true(s.stat_valid);
            assert_eq(s.stat.sampled_ns, 23500000000ULL);
            assert_eq(s.stat.ncpu, 3);
            assert_eq(s.stat.cpu[0].busy_ticks, 1200);
            assert_eq(s.stat.cpu[1].idle_ticks, 2050);
            assert_true(s.mem_valid);
            assert_eq(s.mem.total_bytes, 6144ULL * 1024);
            assert_true(s.thermal_valid);
            assert_eq(s.thermal.sampled_ns, 23500000000ULL);
            assert_eq(s.nprocesses, 2);
            assert_eq(s.processes[0].pid, 42);
            assert_str_eq(s.processes[0].comm, "mon\nitor");
            assert_eq(s.processes[0].runtime_ticks, 27);
            assert_eq(s.processes[1].pid, 7);
            assert_eq(open_fds, baseline_open_fds);
            assert_true(max_open_fds <= baseline_open_fds + 2);
            assert_eq(mon_malloc_balance, 1);
        }
        monitor_sample_destroy(&s);
        assert_eq(mon_malloc_balance, 0);
    }
}

/* Use parseable padding: truncating an overlong file would otherwise
 * produce a valid document, so these cases specifically test the cap. */
static TEST_FUNC(test_collect_read_cap_boundaries)
{
    static const struct {
        const char *path;
        const char *text;
        size_t cap;
    } files[] = {
        { "/proc/stat", stat_text, MONITOR_STAT_CAP },
        { "/proc/meminfo", meminfo_text, MONITOR_MEMINFO_CAP },
        { "/proc/thermal", thermal_text, MONITOR_THERMAL_CAP },
        { "/proc/42/status", status_text_42, MONITOR_STATUS_CAP },
    };
    static const size_t chunks[] = { 0, 1, 7 };
    static const char *names[] = { "42", "7" };
    static char padded[MONITOR_STAT_CAP + 2];
    for (size_t f = 0; f < sizeof(files) / sizeof(files[0]); f++) {
        for (size_t c = 0; c < sizeof(chunks) / sizeof(chunks[0]); c++) {
            for (int delta = -1; delta <= 1; delta++) {
                size_t len = files[f].cap + delta;
                size_t prefix = strlen(files[f].text);
                memcpy(padded, files[f].text, prefix);
                memset(padded + prefix, '\n', len - prefix);
                padded[len] = '\0';
                struct monitor_sample s = { 0 };
                collect_fixture_reset(5);
                for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++)
                    fixture_add(files[i].path, i == f ? padded : files[i].text)
                        ->chunk = chunks[c];
                fixture_add("/proc/7/status", status_text_7)->chunk = chunks[c];
                fixture_dir(names, 2);
                assert_eq(monitor_collect(&s), 0);
                assert_eq(s.stat_valid, !(delta == 1 && f == 0));
                assert_eq(s.mem_valid, !(delta == 1 && f == 1));
                assert_eq(s.thermal_valid, !(delta == 1 && f == 2));
                assert_eq(s.nprocesses, delta == 1 && f == 3 ? 1 : 2);
                assert_eq(s.processes[s.nprocesses - 1].pid, 7);
                assert_eq(open_fds, baseline_open_fds);
                assert_true(max_open_fds <= baseline_open_fds + 2);
                monitor_sample_destroy(&s);
                assert_eq(mon_malloc_balance, 0);
            }
        }
    }
}

static TEST_FUNC(test_collect_zero_tick_hz)
{
    const char *zero = "Version: 1\nSampleNs: 5\nTickHz: 0\n"
        "cpu0: online=1 valid=1 epoch=1 busy=2 idle=3\n";
    struct monitor_stat_sample stat;
    assert_eq(monitor_parse_stat(zero, strlen(zero), &stat), -EINVAL);
    /* Positive rates are valid protocol values, not hardcoded to 100. */
    const char *one = "Version: 1\nSampleNs: 5\nTickHz: 1\n"
        "cpu0: online=1 valid=1 epoch=1 busy=2 idle=3\n";
    assert_eq(monitor_parse_stat(one, strlen(one), &stat), 0);
    assert_eq(stat.cpu[0].tick_hz, 1);

    struct monitor_sample s = { 0 };
    static const char *names[] = { "42" };
    collect_fixture_reset(5);
    struct fake_file *file = fixture_add("/proc/stat", zero);
    file->chunk = 1;
    fixture_add("/proc/meminfo", meminfo_text)->chunk = 1;
    fixture_add("/proc/thermal", thermal_text)->chunk = 1;
    fixture_add("/proc/42/status", status_text_42)->chunk = 1;
    fixture_dir(names, 1);
    assert_eq(monitor_collect(&s), 0);
    assert_false(s.stat_valid);
    assert_true(s.mem_valid);
    assert_true(s.thermal_valid);
    assert_eq(s.nprocesses, 1);
    assert_eq(s.processes[0].pid, 42);
    assert_eq(open_fds, baseline_open_fds);
    /* A later valid sample recovers normally on the same target. */
    file->text = stat_text;
    file->len = strlen(stat_text);
    assert_eq(monitor_collect(&s), 0);
    assert_true(s.stat_valid);
    assert_eq(s.stat.tick_hz, 100);
    assert_eq(s.nprocesses, 1);
    assert_eq(open_fds, baseline_open_fds);
    monitor_sample_destroy(&s);
    assert_eq(mon_malloc_balance, 0);
}

static TEST_FUNC(test_collect_null_and_pid_validation)
{
    struct monitor_sample s = { 0 };

    assert_eq(monitor_collect(NULL), -EINVAL);
    monitor_sample_destroy(NULL);            /* safe no-op */

    /* a zeroed struct is a valid target */
    memset(&s, 0, sizeof(s));
    collect_fixture_reset(3);
    fixture_add("/proc/stat", stat_text);
    fixture_add("/proc/thermal", thermal_text);
    fixture_add("/proc/meminfo", meminfo_text);
    {
        /* "007" is all-decimal (but its file is absent -> skipped);
         * "12x", "-5" and a >u64 digit run are not representable PIDs */
        static const char *names[] = {
            "007", "12x", "-5", "99999999999999999999999",
        };
        fixture_dir(names, 4);
    }
    assert_eq(monitor_collect(&s), 0);
    assert_eq(s.nprocesses, 0);
    assert_eq(open_fds, baseline_open_fds);
    assert_eq(status_opens, 0);   /* "007" died at the ENOENT open */
    monitor_sample_destroy(&s);
}

/* monitor parked ⑪: a failed opendir("/proc") is not a round failure
 * (rc 0), but it must be distinguishable from a scan that genuinely
 * found no tasks — procs_valid marks whether the scan ran. */
static TEST_FUNC(test_collect_opendir_failure_distinguishable)
{
    struct monitor_sample s = { 0 };

    /* Exhaust the fake fd table so opendir("/proc") fails with EMFILE:
     * mark every free slot as an external handle (-2) without touching
     * the open_fds accounting. */
    collect_fixture_reset(3);
    fixture_add("/proc/stat", stat_text);
    fixture_add("/proc/thermal", thermal_text);
    fixture_add("/proc/meminfo", meminfo_text);
    for (int i = 0; i < FAKE_MAX_FD; i++)
        if (fd_slots[i] == -1)
            fd_slots[i] = -2;

    assert_eq(monitor_collect(&s), 0);
    assert_eq(s.procs_valid, 0);      /* scan did NOT run */
    assert_eq(s.nprocesses, 0);
    assert_false(s.stat_valid);       /* the reads failed on the same table */

    for (int i = 0; i < FAKE_MAX_FD; i++)
        if (fd_slots[i] == -2)
            fd_slots[i] = -1;

    /* Same target with the table healthy: the scan runs and the flag
     * distinguishes it from the failure round above. */
    assert_eq(monitor_collect(&s), 0);
    assert_eq(s.procs_valid, 1);      /* scan ran; the dir has no PIDs */
    assert_eq(s.nprocesses, 0);
    assert_true(s.stat_valid);
    assert_eq(open_fds, baseline_open_fds);
    monitor_sample_destroy(&s);
    assert_eq(mon_malloc_balance, 0);
}

static TEST_FUNC(test_sample_init_on_garbage_memory)
{
    struct monitor_sample s;
    /* Poison all bytes to simulate uninitialized stack memory */
    memset(&s, 0x55, sizeof(s));

    mon_malloc_balance = 0;
    mon_malloc_fail_after = -1;

    /* Calling monitor_sample_init on garbage MUST NOT free garbage pointers */
    monitor_sample_init(&s);

    assert_eq(mon_malloc_balance, 0);
    assert_null(s.processes);
    assert_eq(s.nprocesses, 0);
    assert_eq(s.process_cap, 0);
    assert_eq(s.stat_valid, 0);
    assert_eq(s.mem_valid, 0);
    assert_eq(s.thermal_valid, 0);
}


static TEST_FUNC(test_status_vmrss_parse)
{
    struct monitor_process_sample pr;
    const char *base =
        "Version:\t1\n"
        "Name:\tworker\n"
        "Pid:\t42\n"
        "PPid:\t1\n"
        "State:\tS\n"
        "CPU:\t0\n"
        "Priority:\t2\n"
        "BirthId:\t9\n"
        "StartNs:\t100\n"
        "SampleNs:\t500\n"
        "RuntimeTicks:\t10\n";
    char buf[512];

    /* Optional field absent (older kernel) -> valid=0, bytes=0 */
    assert_eq(monitor_parse_status(base, strlen(base), &pr), 0);
    assert_eq(pr.rss_valid, 0);
    assert_eq(pr.rss_bytes, 0);

    /* True zero -> valid=1, bytes=0 */
    snprintf(buf, sizeof(buf), "%sVmRSS:\t0 kB\n", base);
    assert_eq(monitor_parse_status(buf, strlen(buf), &pr), 0);
    assert_eq(pr.rss_valid, 1);
    assert_eq(pr.rss_bytes, 0);

    /* Normal non-zero value */
    snprintf(buf, sizeof(buf), "%sVmRSS:\t256 kB\n", base);
    assert_eq(monitor_parse_status(buf, strlen(buf), &pr), 0);
    assert_eq(pr.rss_valid, 1);
    assert_eq(pr.rss_bytes, 256ULL * 1024);

    /* Boundary: UINT64_MAX / 1024 kB is representable */
    snprintf(buf, sizeof(buf), "%sVmRSS:\t18014398509481983 kB\n", base);
    assert_eq(monitor_parse_status(buf, strlen(buf), &pr), 0);
    assert_eq(pr.rss_valid, 1);
    assert_eq(pr.rss_bytes, 18014398509481983ULL * 1024);

    /* Overflow: (UINT64_MAX / 1024) + 1 kB -> -EINVAL */
    snprintf(buf, sizeof(buf), "%sVmRSS:\t18014398509481984 kB\n", base);
    assert_eq(monitor_parse_status(buf, strlen(buf), &pr), -EINVAL);

    /* Duplicate VmRSS -> -EINVAL */
    snprintf(buf, sizeof(buf), "%sVmRSS:\t4 kB\nVmRSS:\t8 kB\n", base);
    assert_eq(monitor_parse_status(buf, strlen(buf), &pr), -EINVAL);

    /* Bad unit suffix -> -EINVAL */
    snprintf(buf, sizeof(buf), "%sVmRSS:\t4 MB\n", base);
    assert_eq(monitor_parse_status(buf, strlen(buf), &pr), -EINVAL);
}

static TEST_FUNC(test_parse_stat_16_and_64_cpus)
{
    static char text[MONITOR_STAT_CAP + 256];
    struct monitor_stat_sample s;
    int off = snprintf(text, sizeof(text), "Version: 1\nSampleNs: 9000\nTickHz: 100\n");
    for (int i = 0; i < 16; i++) {
        off += snprintf(text + off, sizeof(text) - (size_t)off,
                        "cpu%d: online=1 valid=1 epoch=1 busy=%d idle=%d\n",
                        i, 10 + i, 90 - i);
    }
    assert_eq(monitor_parse_stat(text, (size_t)off, &s), 0);
    assert_eq(s.ncpu, 16u);
    assert_eq(s.cpu[15].cpu_id, 15u);
    assert_eq(s.cpu[15].busy_ticks, 25ULL);

    /* Full 64-CPU snapshot (cpu0..cpu63) fits within MONITOR_STAT_CAP (8320) */
    off = snprintf(text, sizeof(text), "Version: 1\nSampleNs: 9001\nTickHz: 100\n");
    for (int i = 0; i < 64; i++) {
        off += snprintf(text + off, sizeof(text) - (size_t)off,
                        "cpu%d: online=1 valid=1 epoch=1 busy=%d idle=%d\n",
                        i, i + 1, 100 + i);
    }
    assert_true((size_t)off <= MONITOR_STAT_CAP);
    assert_eq(monitor_parse_stat(text, (size_t)off, &s), 0);
    assert_eq(s.ncpu, 64u);
    assert_eq(s.cpu[63].cpu_id, 63u);
    assert_eq(s.cpu[63].busy_ticks, 64ULL);

    /* 65th CPU (cpu64:) must be rejected cleanly without UB */
    off += snprintf(text + off, sizeof(text) - (size_t)off,
                    "cpu64: online=1 valid=1 epoch=1 busy=1 idle=1\n");
    assert_eq(monitor_parse_stat(text, (size_t)off, &s), -EINVAL);
}


/* ==================== MODEL ==================== */

/* ── Production seam: the model TU is compiled with malloc/free
 * renamed onto these shims. ── */
void *mon_model_malloc(size_t size);
void  mon_model_free(void *ptr);

static long model_malloc_balance;
static int  model_malloc_fail_after;    /* <0 never fail; 0 fail now; n after n */

void *mon_model_malloc(size_t size)
{
    if (model_malloc_fail_after == 0)
        return NULL;
    if (model_malloc_fail_after > 0)
        model_malloc_fail_after--;
    void *p = malloc(size ? size : 1);
    if (p)
        model_malloc_balance++;
    return p;
}

void mon_model_free(void *ptr)
{
    if (ptr) {
        free(ptr);
        model_malloc_balance--;
    }
}

/* ── Sample builders ─────────────────────────────────────────────── */

static struct monitor_sample mk_sample(void)
{
    struct monitor_sample s;
    memset(&s, 0, sizeof(s));
    s.stat_valid = 1;
    s.stat.tick_hz = 100;
    /* hand-built samples model a round whose /proc scan completed */
    s.procs_valid = 1;
    return s;
}

static void set_cpu(struct monitor_sample *s, uint32_t id, uint64_t epoch,
                    uint64_t busy, uint64_t idle)
{
    struct monitor_cpu_sample *c = &s->stat.cpu[s->stat.ncpu++];
    memset(c, 0, sizeof(*c));
    c->cpu_id = id;
    c->online = 1;
    c->valid = 1;
    c->epoch = epoch;
    c->busy_ticks = busy;
    c->idle_ticks = idle;
    c->tick_hz = s->stat.tick_hz;
}

static void set_cpu_offline(struct monitor_sample *s, uint32_t id, uint64_t epoch)
{
    struct monitor_cpu_sample *c = &s->stat.cpu[s->stat.ncpu++];
    memset(c, 0, sizeof(*c));
    c->cpu_id = id;
    c->online = 0;
    c->valid = 0;
    c->epoch = epoch;
    c->tick_hz = s->stat.tick_hz;
}

static void set_proc(struct monitor_sample *s, uint64_t pid, uint64_t birth,
                     uint64_t ns, uint64_t rt, const char *comm)
{
    struct monitor_process_sample *p;
    struct monitor_process_sample *arr = realloc(
        s->processes, (s->nprocesses + 1) * sizeof(*arr));
    assert_not_null(arr);
    s->processes = arr;
    p = &s->processes[s->nprocesses++];
    memset(p, 0, sizeof(*p));
    p->pid = pid;
    p->ppid = 1;
    p->birth_id = birth;
    p->sampled_ns = ns;
    p->runtime_ticks = rt;
    p->last_cpu = 0;
    p->state = 'R';
    snprintf(p->comm, sizeof(p->comm), "%s", comm);
}

static void free_sample(struct monitor_sample *s)
{
    free(s->processes);
    s->processes = NULL;
    s->nprocesses = 0;
}

/* find a process row by pid (NULL when absent) */
static const struct monitor_process_row *find_proc(
    const struct monitor_model *m, uint64_t pid)
{
    for (uint32_t i = 0; i < m->nproc_rows; i++)
        if (m->proc_rows[i].pid == pid)
            return &m->proc_rows[i];
    return NULL;
}

static const struct monitor_cpu_row *find_cpu(const struct monitor_model *m,
                                              uint32_t cpu_id)
{
    for (uint32_t i = 0; i < m->ncpu_rows; i++)
        if (m->cpu_rows[i].cpu_id == cpu_id)
            return &m->cpu_rows[i];
    return NULL;
}

/* ── 1. dual-core 5000 total / 10000 process; all-busy 10000 ─────── */

static TEST_FUNC(test_dual_core_deltas)
{
    struct monitor_model m = { 0 };
    struct monitor_sample a = mk_sample();
    struct monitor_sample b = mk_sample();
    struct monitor_sample c = mk_sample();
    struct monitor_sample mem = mk_sample();

    model_malloc_balance = 0;
    model_malloc_fail_after = -1;
    monitor_model_init(&m);
    assert_eq(model_malloc_balance, 0);

    /* round A: baseline round (first -> everything invalid) */
    set_cpu(&a, 0, 7, 1000, 1000);
    set_cpu(&a, 1, 7, 500, 1500);
    set_proc(&a, 100, 7, 10000000000ULL, 1000, "spinner");
    assert_eq(monitor_model_update(&m, &a), 0);
    assert_false(m.total_cpu.valid);
    assert_false(find_proc(&m, 100)->cpu.valid);
    assert_false(find_cpu(&m, 0)->pct.valid);

    /* round B: cpu0 +100 busy / +0 idle, cpu1 +0 busy / +100 idle;
     * process +100 runtime ticks over exactly 1s at 100Hz */
    set_cpu(&b, 0, 7, 1100, 1000);
    set_cpu(&b, 1, 7, 500, 1600);
    set_proc(&b, 100, 7, 11000000000ULL, 1100, "spinner");
    assert_eq(monitor_model_update(&m, &b), 0);
    assert_true(m.total_cpu.valid);
    assert_eq(m.total_cpu.percent_10000, 5000);     /* 50.00% */
    assert_eq(find_cpu(&m, 0)->pct.percent_10000, 10000);
    assert_eq(find_cpu(&m, 1)->pct.percent_10000, 0);
    assert_true(find_proc(&m, 100)->cpu.valid);
    assert_eq(find_proc(&m, 100)->cpu.percent_10000, 10000);

    /* all-busy round: total 10000 */
    set_cpu(&c, 0, 7, 1200, 1000);
    set_cpu(&c, 1, 7, 600, 1600);
    assert_eq(monitor_model_update(&m, &c), 0);
    assert_true(m.total_cpu.valid);
    assert_eq(m.total_cpu.percent_10000, 10000);
    assert_eq(find_cpu(&m, 0)->pct.percent_10000, 10000);
    assert_eq(find_cpu(&m, 1)->pct.percent_10000, 10000);

    /* memory percentage is an instantaneous ratio of the round */
    mem.mem_valid = 1;
    mem.mem.total_bytes = 4 * 1024 * 1024;
    mem.mem.used_bytes = 1024 * 1024;
    mem.mem.free_bytes = 3 * 1024 * 1024;
    assert_eq(monitor_model_update(&m, &mem), 0);
    assert_true(m.mem_valid);
    assert_eq(m.mem_pct.percent_10000, 2500);       /* 25.00% */

    monitor_model_destroy(&m);
    assert_eq(model_malloc_balance, 0);
    free_sample(&a);
    free_sample(&b);
    free_sample(&c);
    free_sample(&mem);
}

/* ── 2. rounding to one decimal (10000ths of percent) ────────────── */

static TEST_FUNC(test_rounding)
{
    struct monitor_model m = { 0 };
    struct monitor_sample a = mk_sample();
    struct monitor_sample b = mk_sample();

    model_malloc_fail_after = -1;
    monitor_model_init(&m);

    set_cpu(&a, 0, 1, 0, 0);
    set_cpu(&a, 1, 1, 0, 0);
    assert_eq(monitor_model_update(&m, &a), 0);

    /* 1/3 busy -> 3333.33.. -> 3333; 2/3 busy -> 6666.67 -> 6667;
     * total 3 busy of 6 ticks -> exactly 5000 */
    set_cpu(&b, 0, 1, 1, 2);
    set_cpu(&b, 1, 1, 2, 1);
    assert_eq(monitor_model_update(&m, &b), 0);
    assert_eq(find_cpu(&m, 0)->pct.percent_10000, 3333);
    assert_eq(find_cpu(&m, 1)->pct.percent_10000, 6667);
    assert_eq(m.total_cpu.percent_10000, 5000);

    monitor_model_destroy(&m);
    free_sample(&a);
    free_sample(&b);
}

/* ── 3. invalid cases: zero denominator / regression / epoch ─────── */

static TEST_FUNC(test_invalid_cases_rebuild_baseline)
{
    struct monitor_model m = { 0 };
    struct monitor_sample a = mk_sample();
    struct monitor_sample b = mk_sample();
    struct monitor_sample c = mk_sample();
    struct monitor_sample d = mk_sample();

    model_malloc_fail_after = -1;
    monitor_model_init(&m);

    set_cpu(&a, 0, 3, 100, 100);
    set_proc(&a, 5, 9, 20000000000ULL, 50, "idleish");
    assert_eq(monitor_model_update(&m, &a), 0);

    /* zero denominator: identical counters, time advanced -> the core
     * is invalid and the new counters become the baseline.  (The
     * process also advances with zero runtime: ΔR = 0 over a positive
     * Δt is a VALID 0% — only Δt ≤ 0 / regression invalidate.) */
    set_cpu(&b, 0, 3, 100, 100);
    set_proc(&b, 5, 9, 21000000000ULL, 50, "idleish");
    assert_eq(monitor_model_update(&m, &b), 0);
    assert_false(m.total_cpu.valid);
    assert_false(find_cpu(&m, 0)->pct.valid);
    assert_true(find_proc(&m, 5)->cpu.valid);
    assert_eq(find_proc(&m, 5)->cpu.percent_10000, 0);

    /* regression: busy decreases -> invalid, new baseline kept (the
     * next round deltas from the REGRESSED counters, not the old) */
    set_cpu(&c, 0, 3, 90, 100);
    assert_eq(monitor_model_update(&m, &c), 0);
    assert_false(find_cpu(&m, 0)->pct.valid);
    set_cpu(&d, 0, 3, 100, 100);        /* +10 busy vs regressed 90 */
    assert_eq(monitor_model_update(&m, &d), 0);
    assert_true(find_cpu(&m, 0)->pct.valid);
    assert_eq(find_cpu(&m, 0)->pct.percent_10000, 10000);

    monitor_model_destroy(&m);
    free_sample(&a);
    free_sample(&b);
    free_sample(&c);
    free_sample(&d);
}

static TEST_FUNC(test_epoch_change_and_tick_hz)
{
    struct monitor_model m = { 0 };
    struct monitor_sample a = mk_sample();
    struct monitor_sample b = mk_sample();
    struct monitor_sample c = mk_sample();
    struct monitor_sample d = mk_sample();

    model_malloc_fail_after = -1;

    /* epoch change: same counters but a new epoch is a new lifecycle —
     * invalid and its accumulated history must not enter the delta */
    monitor_model_init(&m);
    set_cpu(&a, 0, 3, 100, 100);
    set_cpu(&a, 1, 3, 100, 100);
    assert_eq(monitor_model_update(&m, &a), 0);
    set_cpu(&b, 0, 4, 110, 100);        /* epoch 3 -> 4 */
    set_cpu(&b, 1, 3, 110, 100);
    assert_eq(monitor_model_update(&m, &b), 0);
    assert_false(find_cpu(&m, 0)->pct.valid);
    assert_true(find_cpu(&m, 1)->pct.valid);      /* unaffected core */
    /* total comes from continuously-valid cores only (core 1); the
     * re-armed core's full counters never enter the delta */
    assert_true(m.total_cpu.valid);
    assert_eq(m.total_cpu.percent_10000, 10000);
    monitor_model_destroy(&m);

    /* differing tick_hz on a core: rejected (v1 is uniform 100Hz) */
    monitor_model_init(&m);
    set_cpu(&c, 0, 3, 100, 100);
    assert_eq(monitor_model_update(&m, &c), 0);
    set_cpu(&d, 0, 3, 110, 100);
    d.stat.cpu[0].tick_hz = 250;
    assert_eq(monitor_model_update(&m, &d), 0);
    assert_false(find_cpu(&m, 0)->pct.valid);
    monitor_model_destroy(&m);

    free_sample(&a);
    free_sample(&b);
    free_sample(&c);
    free_sample(&d);
}

/* ── 4. process history: migration / exec / new birth / cleanup ──── */

static TEST_FUNC(test_process_history)
{
    struct monitor_model m = { 0 };
    struct monitor_sample a = mk_sample();
    struct monitor_sample b = mk_sample();
    struct monitor_sample c = mk_sample();
    struct monitor_sample d = mk_sample();
    struct monitor_sample e = mk_sample();
    struct monitor_sample f = mk_sample();

    model_malloc_fail_after = -1;
    monitor_model_init(&m);

    /* migration keeps runtime: last_cpu changes but the delta must be
     * computed (spec §5.3: 迁移不会清零 runtime) */
    set_proc(&a, 30, 77, 1000000000ULL, 200, "mig");
    assert_eq(monitor_model_update(&m, &a), 0);
    set_proc(&b, 30, 77, 2000000000ULL, 300, "mig");
    b.processes[0].last_cpu = 1;                    /* migrated */
    assert_eq(monitor_model_update(&m, &b), 0);
    assert_true(find_proc(&m, 30)->cpu.valid);
    assert_eq(find_proc(&m, 30)->cpu.percent_10000, 10000);
    assert_eq(find_proc(&m, 30)->last_cpu, 1);

    /* exec with the SAME birth_id continues the delta under a new comm */
    set_proc(&c, 30, 77, 3000000000ULL, 400, "execed");
    assert_eq(monitor_model_update(&m, &c), 0);
    assert_true(find_proc(&m, 30)->cpu.valid);
    assert_str_eq(find_proc(&m, 30)->comm, "execed");

    /* PID-same-value new birth: first round of a different task -> the
     * row is kept but its CPU% is invalid */
    set_proc(&d, 30, 78, 4000000000ULL, 99999, "recycled");
    assert_eq(monitor_model_update(&m, &d), 0);
    const struct monitor_process_row *new_birth_row = find_proc(&m, 30);
    assert_not_null(new_birth_row);
    assert(new_birth_row->cpu.valid == false);      /* key assertion */
    assert_eq(new_birth_row->birth_id, 78);

    /* vanished PIDs are removed: no stale row survives the round */
    assert_eq(monitor_model_update(&m, &e), 0);     /* no processes at all */
    assert_eq(m.nproc_rows, 0);
    /* ...and its history is gone: the PID returning is first-seen */
    set_proc(&f, 30, 78, 6000000000ULL, 100000, "back");
    assert_eq(monitor_model_update(&m, &f), 0);
    assert_false(find_proc(&m, 30)->cpu.valid);

    monitor_model_destroy(&m);
    free_sample(&a);
    free_sample(&b);
    free_sample(&c);
    free_sample(&d);
    free_sample(&e);
    free_sample(&f);
}

/* monitor parked ⑪: a round whose /proc scan did not run
 * (procs_valid == 0) keeps the previous rows and baselines instead of
 * rendering as "zero processes"; a real empty scan still vanishes. */
static TEST_FUNC(test_procs_scan_not_run_keeps_rows)
{
    struct monitor_model m = { 0 };
    struct monitor_sample a = mk_sample();
    struct monitor_sample down = mk_sample();
    struct monitor_sample empty_scan = mk_sample();

    model_malloc_fail_after = -1;
    monitor_model_init(&m);

    set_proc(&a, 40, 90, 1000000000ULL, 100, "live");
    assert_eq(monitor_model_update(&m, &a), 0);
    assert_eq(m.nproc_rows, 1);
    assert_eq(m.nproc_base, 1);

    /* scan did not run: rows and baselines must survive the round */
    down.procs_valid = 0;
    assert_eq(monitor_model_update(&m, &down), 0);
    assert_eq(m.nproc_rows, 1);
    assert_eq(m.nproc_base, 1);
    assert_not_null(find_proc(&m, 40));

    /* a real scan that found zero tasks still removes them */
    assert_eq(monitor_model_update(&m, &empty_scan), 0);
    assert_eq(m.nproc_rows, 0);
    assert_eq(m.nproc_base, 0);

    monitor_model_destroy(&m);
    free_sample(&a);
    free_sample(&down);
    free_sample(&empty_scan);
}

/* ── 5. process clamp at 10000, diagnostic raw kept unclamped ────── */

static TEST_FUNC(test_process_clamp_and_raw)
{
    struct monitor_model m = { 0 };
    struct monitor_sample a = mk_sample();
    struct monitor_sample b = mk_sample();

    model_malloc_fail_after = -1;
    monitor_model_init(&m);
    set_proc(&a, 9, 1, 0, 0, "hog");
    assert_eq(monitor_model_update(&m, &a), 0);

    /* 200 ticks over 1s at 100Hz = 200%: display clamps to 10000, the
     * diagnostic 128-bit raw keeps 20000 */
    set_proc(&b, 9, 1, 1000000000ULL, 200, "hog");
    assert_eq(monitor_model_update(&m, &b), 0);
    assert_true(find_proc(&m, 9)->cpu.valid);
    assert_eq(find_proc(&m, 9)->cpu.percent_10000, 10000);
    assert_true(find_proc(&m, 9)->cpu.raw_10000 == 20000);

    monitor_model_destroy(&m);
    free_sample(&a);
    free_sample(&b);
}

/* ── 6. process sorting: pct desc, PID ascending tie-break, invalid
 *       rows last; CPU rows pct desc ─────────────────────────────── */

static TEST_FUNC(test_sorting)
{
    struct monitor_model m = { 0 };
    struct monitor_sample a = mk_sample();
    struct monitor_sample b = mk_sample();

    model_malloc_fail_after = -1;
    monitor_model_init(&m);

    set_cpu(&a, 0, 1, 0, 1000);
    set_cpu(&a, 1, 1, 0, 1000);
    set_proc(&a, 40, 1, 0, 0, "p40");
    set_proc(&a, 20, 1, 0, 0, "p20");
    set_proc(&a, 60, 1, 0, 0, "p60");
    set_proc(&a, 10, 1, 0, 0, "p10");   /* stays invalid next round */
    assert_eq(monitor_model_update(&m, &a), 0);

    /* p40 + p60 each burn one core half of the round (50% each), p20
     * a quarter of one (25%); p10 keeps sleeping (valid 0%); new p50
     * is first-seen -> its row is kept but invalid */
    set_cpu(&b, 0, 1, 100, 1100);
    set_cpu(&b, 1, 1, 100, 1100);
    set_proc(&b, 40, 1, 1000000000ULL, 50, "p40");
    set_proc(&b, 20, 1, 1000000000ULL, 25, "p20");
    set_proc(&b, 60, 1, 1000000000ULL, 50, "p60");
    set_proc(&b, 10, 1, 1000000000ULL, 0, "p10");
    set_proc(&b, 50, 1, 1000000000ULL, 0, "p50");
    assert_eq(monitor_model_update(&m, &b), 0);

    assert_eq(m.nproc_rows, 5);
    assert_eq(m.proc_rows[0].pid, 40);  /* 50% */
    assert_eq(m.proc_rows[1].pid, 60);  /* 50%, higher PID second */
    assert_eq(m.proc_rows[2].pid, 20);  /* 25% */
    assert_eq(m.proc_rows[3].pid, 10);  /* 0%, still a valid row */
    assert_true(m.proc_rows[3].cpu.valid);
    assert_eq(m.proc_rows[3].cpu.percent_10000, 0);
    assert_false(m.proc_rows[4].cpu.valid);         /* invalid rows last */
    assert_eq(m.proc_rows[4].pid, 50);

    /* CPUs: equal 50% values ordered by cpu_id ascending */
    assert_eq(m.ncpu_rows, 2);
    assert_eq(m.cpu_rows[0].cpu_id, 0);
    assert_eq(m.cpu_rows[1].cpu_id, 1);
    assert_eq(m.cpu_rows[0].pct.percent_10000, 5000);

    monitor_model_destroy(&m);
    free_sample(&a);
    free_sample(&b);
}

/* ── 7. counters near UINT64_MAX must not overflow ───────────────── */

static TEST_FUNC(test_near_uint64_max)
{
    struct monitor_model m = { 0 };
    struct monitor_sample a = mk_sample();
    struct monitor_sample b = mk_sample();

    model_malloc_fail_after = -1;
    monitor_model_init(&m);

    set_cpu(&a, 0, 1, UINT64_MAX - 20, UINT64_MAX - 20);
    assert_eq(monitor_model_update(&m, &a), 0);

    /* +10 busy / +10 idle past the very top of the counter */
    set_cpu(&b, 0, 1, UINT64_MAX - 10, UINT64_MAX - 10);
    assert_eq(monitor_model_update(&m, &b), 0);
    assert_true(m.total_cpu.valid);
    assert_eq(m.total_cpu.percent_10000, 5000);
    assert_eq(find_cpu(&m, 0)->pct.percent_10000, 5000);
    monitor_model_destroy(&m);

    /* a fully busy core at the top of the counter range stays exact */
    monitor_model_init(&m);
    a.stat.ncpu = 0;                    /* fresh round, counters reused */
    b.stat.ncpu = 0;
    set_cpu(&a, 0, 1, UINT64_MAX - 2, 0);
    assert_eq(monitor_model_update(&m, &a), 0);
    set_cpu(&b, 0, 1, UINT64_MAX, 0);
    assert_eq(monitor_model_update(&m, &b), 0);
    assert_eq(find_cpu(&m, 0)->pct.percent_10000, 10000);
    monitor_model_destroy(&m);

    /* process runtime near the top: +100 ticks over 1s at 100Hz */
    monitor_model_init(&m);
    set_proc(&a, 7, 7, 0, UINT64_MAX - 100, "old");
    assert_eq(monitor_model_update(&m, &a), 0);
    set_proc(&b, 7, 7, 1000000000ULL, UINT64_MAX, "old");
    assert_eq(monitor_model_update(&m, &b), 0);
    assert_true(find_proc(&m, 7)->cpu.valid);
    assert_eq(find_proc(&m, 7)->cpu.percent_10000, 10000);
    monitor_model_destroy(&m);

    free_sample(&a);
    free_sample(&b);
}

/* ── 7b. scenarios that FORCE 128-bit intermediates ────────────────
 * These must fail on a 64-bit-only implementation: the scaled product
 * 10000 × ΔB, the ΔB + ΔI denominator sum and the process ΔR × 1e13
 * product all exceed 64 bits, so a wrapping implementation produces a
 * wrong (not merely rounded) result. */

static TEST_FUNC(test_forces_128_bit_intermediates)
{
    struct monitor_model m = { 0 };
    struct monitor_sample a = mk_sample();
    struct monitor_sample b = mk_sample();

    model_malloc_fail_after = -1;

    /* ΔB = UINT64_MAX, ΔI = 0: the denominator still fits 64 bits but
     * 10000 × ΔB does not; the exact quotient is 10000, remainder 0 */
    monitor_model_init(&m);
    set_cpu(&a, 0, 1, 0, 1);
    assert_eq(monitor_model_update(&m, &a), 0);
    set_cpu(&b, 0, 1, UINT64_MAX, 1);
    assert_eq(monitor_model_update(&m, &b), 0);
    assert_eq(find_cpu(&m, 0)->pct.percent_10000, 10000);
    assert_true(find_cpu(&m, 0)->pct.raw_10000 == 10000);
    monitor_model_destroy(&m);

    /* ΔB = UINT64_MAX and ΔI = UINT64_MAX - 1: the denominator itself
     * exceeds 64 bits (2^65 - 3); the exact quotient is 5000 with a
     * remainder too small to round up */
    monitor_model_init(&m);
    a.stat.ncpu = 0;                    /* fresh rounds, counters reused */
    b.stat.ncpu = 0;
    set_cpu(&a, 0, 1, 0, 1);
    assert_eq(monitor_model_update(&m, &a), 0);
    set_cpu(&b, 0, 1, UINT64_MAX, UINT64_MAX);
    assert_eq(monitor_model_update(&m, &b), 0);
    assert_eq(m.total_cpu.percent_10000, 5000);
    assert_eq(find_cpu(&m, 0)->pct.percent_10000, 5000);
    monitor_model_destroy(&m);

    /* process: ΔR = 2^38 over Δt = 1e9 ns at 100Hz — ΔR × 1e13 is
     * ~2.8e24, far past 64 bits; the ratio is exactly ΔR × 100 (an
     * integer, zero remainder), so the diagnostic raw must be EXACT
     * and the display clamps at 10000 */
    monitor_model_init(&m);
    {
        const uint64_t dr = 1ULL << 38;

        set_proc(&a, 8, 8, 0, 0, "hog");
        assert_eq(monitor_model_update(&m, &a), 0);
        set_proc(&b, 8, 8, 1000000000ULL, dr, "hog");
        assert_eq(monitor_model_update(&m, &b), 0);
        assert_true(find_proc(&m, 8)->cpu.valid);
        assert_eq(find_proc(&m, 8)->cpu.percent_10000, 10000);
        assert_true(find_proc(&m, 8)->cpu.raw_10000 ==
                    (__uint128_t)dr * 100);
    }
    monitor_model_destroy(&m);

    free_sample(&a);
    free_sample(&b);
}

/* ── 8. 60-slot ring: coverage, wraparound, invalid empty points ─── */

static TEST_FUNC(test_history_ring)
{
    struct monitor_model m = { 0 };
    struct monitor_sample a = mk_sample();
    struct monitor_sample bad = mk_sample();
    uint64_t busy, idle;
    int i;

    model_malloc_fail_after = -1;
    monitor_model_init(&m);

    /* alternating 100% / 0% total rounds (counters stay monotonic)
     * after one invalid baseline: 62 pushes in total, so the earliest
     * points must have been dropped by the 60-slot ring */
    set_cpu(&a, 0, 1, 0, 0);
    assert_eq(monitor_model_update(&m, &a), 0);     /* point 1: invalid */
    busy = idle = 0;
    for (i = 0; i < 61; i++) {
        struct monitor_sample s = mk_sample();
        if (i % 2 == 0)
            busy += 100;                    /* +100 busy -> 100% */
        else
            idle += 100;                    /* +100 idle -> 0% */
        set_cpu(&s, 0, 1, busy, idle);
        set_cpu(&s, 1, 1, 0, 200);          /* static core: never contributes */
        assert_eq(monitor_model_update(&m, &s), 0);
        free_sample(&s);
    }
    assert_eq(m.total_history.count, MONITOR_MODEL_HISTORY);

    /* newest = 100% (even i=60), alternating back through the ring;
     * the ring holds exactly 60 points, older ones dropped */
    assert_true(monitor_history_get(&m.total_history, 0)->valid);
    assert_eq(monitor_history_get(&m.total_history, 0)->percent_10000, 10000);
    assert_eq(monitor_history_get(&m.total_history, 1)->percent_10000, 0);
    assert_eq(monitor_history_get(&m.total_history, 2)->percent_10000, 10000);

    /* an invalid round pushes an EMPTY point: never a stale value */
    bad.stat_valid = 0;
    assert_eq(monitor_model_update(&m, &bad), 0);
    assert_eq(m.total_history.count, MONITOR_MODEL_HISTORY);
    assert_false(monitor_history_get(&m.total_history, 0)->valid);
    assert_eq(monitor_history_get(&m.total_history, 1)->percent_10000,
              10000);                   /* the last good point survives */
    assert_false(m.total_cpu.valid);        /* no old value copied as current */
    assert_eq(m.ncpu_rows, 0);              /* no stale CPU rows either */

    /* memory history mirrors the same contract */
    assert_eq(m.mem_history.count, MONITOR_MODEL_HISTORY);

    monitor_model_destroy(&m);
    free_sample(&a);
    free_sample(&bad);
}

/* ── 9. OOM must not corrupt the display rows nor the baseline ───── */

static TEST_FUNC(test_oom_preserves_baseline)
{
    struct monitor_model m = { 0 };
    struct monitor_sample a = mk_sample();
    struct monitor_sample b = mk_sample();
    struct monitor_sample c = mk_sample();

    model_malloc_fail_after = -1;
    monitor_model_init(&m);

    set_cpu(&a, 0, 1, 0, 1000);
    set_proc(&a, 5, 5, 0, 0, "p5");
    assert_eq(monitor_model_update(&m, &a), 0);

    /* fail the round's allocation: -ENOMEM, previous display rows and
     * baseline both survive untouched (no half-committed round) */
    model_malloc_fail_after = 0;
    set_cpu(&b, 0, 1, 100, 1000);
    set_proc(&b, 5, 5, 1000000000ULL, 100, "p5");
    assert_eq(monitor_model_update(&m, &b), -ENOMEM);
    assert_false(m.total_cpu.valid);
    assert_false(find_proc(&m, 5)->cpu.valid);
    model_malloc_fail_after = -1;

    /* The next good round deltas from the PRE-OOM baseline: the failed
     * round never committed its counters (Δt = 2s, ΔR = 100). */
    set_cpu(&c, 0, 1, 100, 1000);
    set_proc(&c, 5, 5, 2000000000ULL, 100, "p5");
    assert_eq(monitor_model_update(&m, &c), 0);
    /* ΔR=100 over Δt=2s from the round-A baseline -> exactly 50%; a
     * committed round B would have given ΔR=0/Δt=1s instead */
    assert_true(find_proc(&m, 5)->cpu.valid);
    assert_eq(find_proc(&m, 5)->cpu.percent_10000, 5000);
    monitor_model_destroy(&m);

    /* again, but now the surviving baseline is proven by a valid delta:
     * fail round B's alloc, then round C deltas from round A */
    monitor_model_init(&m);
    a.stat.ncpu = 0;                    /* fresh rounds, counters reused */
    a.nprocesses = 0;
    b.stat.ncpu = 0;
    b.nprocesses = 0;
    c.stat.ncpu = 0;
    c.nprocesses = 0;
    set_cpu(&a, 0, 1, 0, 1000);
    assert_eq(monitor_model_update(&m, &a), 0);
    model_malloc_fail_after = 0;
    set_cpu(&b, 0, 1, 50, 1000);
    set_proc(&b, 6, 6, 0, 0, "p6");     /* a process forces the alloc */
    assert_eq(monitor_model_update(&m, &b), -ENOMEM);
    model_malloc_fail_after = -1;
    set_cpu(&c, 0, 1, 50, 1000);
    assert_eq(monitor_model_update(&m, &c), 0);
    /* Δ vs the ROUND-A baseline = +50 busy -> 100%; a committed round
     * B would have given Δ = 0 -> zero denominator -> invalid */
    assert_true(find_cpu(&m, 0)->pct.valid);
    assert_eq(find_cpu(&m, 0)->pct.percent_10000, 10000);
    c.stat.ncpu = 0;
    set_cpu(&c, 0, 1, 50, 1100);                /* +100 idle vs round C */
    assert_eq(monitor_model_update(&m, &c), 0);
    assert_eq(find_cpu(&m, 0)->pct.percent_10000, 0);
    monitor_model_destroy(&m);
    assert_eq(model_malloc_balance, 0);

    free_sample(&a);
    free_sample(&b);
    free_sample(&c);
}

/* Allocation failure must preserve the committed snapshot, but still take
 * one time slot. Exercise both allocations and wrap a whole history ring. */
static void check_oom_history(int fail_after)
{
    struct monitor_model m = { 0 }, before, expected;
    struct monitor_sample a = mk_sample(), b = mk_sample();
    struct monitor_sample failed = mk_sample(), recovered = mk_sample();
    struct monitor_process_row old_row;
    struct monitor_proc_base old_base;

    model_malloc_fail_after = -1;
    monitor_model_init(&m);
    set_cpu(&a, 0, 1, 0, 0);
    set_proc(&a, 5, 5, 0, 0, "p5");
    a.mem_valid = 1;
    a.mem.total_bytes = 400;
    a.mem.used_bytes = 100;
    a.mem.free_bytes = 300;
    assert_eq(monitor_model_update(&m, &a), 0);
    set_cpu(&b, 0, 1, 50, 50);
    set_proc(&b, 5, 5, 1000000000ULL, 50, "p5");
    b.mem_valid = 1;
    b.mem = a.mem;
    assert_eq(monitor_model_update(&m, &b), 0);
    assert_eq(m.total_cpu.percent_10000, 5000);
    assert_eq(find_proc(&m, 5)->cpu.percent_10000, 5000);
    assert_eq(m.mem_pct.percent_10000, 2500);
    memcpy(&before, &m, sizeof(before));
    memcpy(&old_row, m.proc_rows, sizeof(old_row));
    memcpy(&old_base, m.proc_base, sizeof(old_base));
    assert_eq(model_malloc_balance, 2);

    // A failed round must not publish these different keys/rows/values.
    failed.stat.tick_hz = 200;
    set_cpu(&failed, 0, 9, 900, 100);
    set_proc(&failed, 99, 999, 2000000000ULL, 9000, "not committed");
    failed.mem_valid = 1;
    failed.mem.total_bytes = 400;
    failed.mem.used_bytes = 400;
    for (unsigned round = 0; round < 62; ++round) {
        failed.processes[0].sampled_ns = (round + 2ULL) * 1000000000ULL;
        model_malloc_fail_after = fail_after;
        assert_eq(monitor_model_update(&m, &failed), -ENOMEM);
        // In particular, allocation #2 must free the temporary row array.
        assert_eq(model_malloc_balance, 2);
        memcpy(&expected, &before, sizeof(expected));
        memcpy(&expected.total_history, &m.total_history, sizeof(m.total_history));
        memcpy(&expected.mem_history, &m.mem_history, sizeof(m.mem_history));
        assert_eq(memcmp(&m, &expected, sizeof(m)), 0);
        assert_eq(memcmp(m.proc_rows, &old_row, sizeof(old_row)), 0);
        assert_eq(memcmp(m.proc_base, &old_base, sizeof(old_base)), 0);
        if (round == 0) {
            assert_eq(m.total_history.count, 3);
            assert_eq(m.mem_history.count, 3);
            assert_false(monitor_history_get(&m.total_history, 0)->valid);
            assert_false(monitor_history_get(&m.mem_history, 0)->valid);
            assert_true(monitor_history_get(&m.total_history, 1)->valid);
            assert_true(monitor_history_get(&m.mem_history, 1)->valid);
            assert_eq(monitor_history_get(&m.total_history, 1)->percent_10000, 5000);
            assert_eq(monitor_history_get(&m.mem_history, 1)->percent_10000, 2500);
        }
    }
    assert_eq(m.total_history.count, 60);
    assert_eq(m.mem_history.count, 60);
    for (unsigned age = 0; age < 60; ++age) {
        assert_false(monitor_history_get(&m.total_history, age)->valid);
        assert_false(monitor_history_get(&m.mem_history, age)->valid);
    }

    model_malloc_fail_after = -1;
    set_cpu(&recovered, 0, 1, 3200, 3200);
    set_proc(&recovered, 5, 5, 64000000000ULL, 3200, "p5");
    recovered.mem_valid = 1;
    recovered.mem.total_bytes = 400;
    recovered.mem.used_bytes = 160;
    recovered.mem.free_bytes = 240;
    assert_eq(monitor_model_update(&m, &recovered), 0);
    // 3150 ticks over 63 seconds since the last committed baseline = 50%.
    assert_eq(find_proc(&m, 5)->cpu.percent_10000, 5000);
    assert_true(find_proc(&m, 5)->cpu.valid);
    assert_true(monitor_history_get(&m.total_history, 0)->valid);
    assert_eq(monitor_history_get(&m.total_history, 0)->percent_10000, 5000);
    assert_true(monitor_history_get(&m.mem_history, 0)->valid);
    assert_eq(monitor_history_get(&m.mem_history, 0)->percent_10000, 4000);
    assert_false(monitor_history_get(&m.total_history, 1)->valid);
    assert_false(monitor_history_get(&m.mem_history, 1)->valid);
    monitor_model_destroy(&m);
    assert_eq(model_malloc_balance, 0);
    free_sample(&a);
    free_sample(&b);
    free_sample(&failed);
    free_sample(&recovered);
}

static TEST_FUNC(test_first_alloc_oom_history) { check_oom_history(0); }
static TEST_FUNC(test_second_alloc_oom_history) { check_oom_history(1); }

/* ── 10. API contract: NULL safety, invalid stat round, destroy ──── */

static TEST_FUNC(test_api_contract)
{
    struct monitor_model m = { 0 };
    struct monitor_sample s = mk_sample();

    model_malloc_fail_after = -1;
    model_malloc_balance = 0;

    monitor_model_init(&m);
    assert_eq(m.nproc_rows, 0);
    assert_eq(m.total_history.count, 0);
    assert_null(m.proc_rows);

    assert_eq(monitor_model_update(NULL, &s), -EINVAL);
    assert_eq(monitor_model_update(&m, NULL), -EINVAL);

    /* a fully-invalid round updates nothing but pushes empty points */
    s.stat_valid = 0;
    s.mem_valid = 0;
    assert_eq(monitor_model_update(&m, &s), 0);
    assert_false(m.total_cpu.valid);
    assert_false(m.mem_valid);
    assert_eq(m.ncpu_rows, 0);
    assert_eq(m.nproc_rows, 0);
    assert_eq(m.total_history.count, 1);
    assert_false(m.total_history.slot[0].valid);
    assert_eq(m.mem_history.count, 1);

    /* reset on a live model must not leak the owned arrays */
    set_proc(&s, 3, 3, 0, 0, "x");
    assert_eq(monitor_model_update(&m, &s), 0);
    assert_eq(m.nproc_rows, 1);
    assert_not_null(m.proc_rows);
    monitor_model_reset(&m);
    assert_eq(model_malloc_balance, 0);
    assert_null(m.proc_rows);

    monitor_model_destroy(&m);
    assert_eq(model_malloc_balance, 0);
    /* destroy is idempotent */
    monitor_model_destroy(&m);
    assert_eq(model_malloc_balance, 0);

    free_sample(&s);
}

static TEST_FUNC(test_offline_cpu_skipped)
{
    struct monitor_model m = { 0 };
    struct monitor_sample a = mk_sample();
    struct monitor_sample b = mk_sample();

    model_malloc_fail_after = -1;
    monitor_model_init(&m);

    set_cpu(&a, 0, 1, 1000, 1000);
    set_cpu_offline(&a, 1, 1);
    set_cpu(&a, 2, 1, 1000, 1000);
    assert_eq(monitor_model_update(&m, &a), 0);
    assert_eq(m.ncpu_rows, 2);
    assert_eq(m.cpu_rows[0].cpu_id, 0);
    assert_eq(m.cpu_rows[1].cpu_id, 2);

    set_cpu(&b, 0, 1, 1100, 1000);
    set_cpu_offline(&b, 1, 1);
    set_cpu(&b, 2, 1, 1200, 1000);
    assert_eq(monitor_model_update(&m, &b), 0);
    assert_eq(m.ncpu_rows, 2);
    assert_true(find_cpu(&m, 0) != NULL);
    assert_true(find_cpu(&m, 1) == NULL);
    assert_true(find_cpu(&m, 2) != NULL);

    monitor_model_destroy(&m);
    free_sample(&a);
    free_sample(&b);
}

/* ── 12. Garbage memory and reset safety ──────────────────────────── */

static TEST_FUNC(test_model_init_on_garbage_memory)
{
    struct monitor_model m;
    /* Poison all bytes to simulate uninitialized stack memory */
    memset(&m, 0xAA, sizeof(m));

    model_malloc_balance = 0;
    model_malloc_fail_after = -1;

    /* Calling monitor_model_init on garbage MUST NOT free garbage pointers */
    monitor_model_init(&m);

    assert_eq(model_malloc_balance, 0);
    assert_null(m.proc_rows);
    assert_null(m.proc_base);
    assert_eq(m.nproc_rows, 0);
    assert_eq(m.nproc_base, 0);
    assert_eq(m.total_history.count, 0);
}

static TEST_FUNC(test_model_reset)
{
    struct monitor_model m;
    struct monitor_sample s = mk_sample();

    monitor_model_init(&m);
    model_malloc_balance = 0;
    model_malloc_fail_after = -1;

    set_proc(&s, 42, 42, 0, 0, "worker");
    assert_eq(monitor_model_update(&m, &s), 0);
    assert_eq(m.nproc_rows, 1);
    assert_not_null(m.proc_rows);
    assert_true(model_malloc_balance > 0);

    /* monitor_model_reset frees the owned arrays and zeroes m */
    monitor_model_reset(&m);
    assert_eq(model_malloc_balance, 0);
    assert_null(m.proc_rows);
    assert_null(m.proc_base);
    assert_eq(m.nproc_rows, 0);
    assert_eq(m.total_history.count, 0);

    free_sample(&s);
}


static TEST_FUNC(test_process_rss_propagation)
{
    struct monitor_model m;
    struct monitor_sample a = mk_sample();
    struct monitor_sample b = mk_sample();

    monitor_model_init(&m);
    a.stat.sampled_ns = 1000000000ULL;
    set_cpu(&a, 0, 1, 100, 100);
    set_proc(&a, 10, 100, 1000000000ULL, 10, "missing_rss");
    a.processes[0].rss_valid = 0;
    a.processes[0].rss_bytes = 0;
    set_proc(&a, 11, 101, 1000000000ULL, 20, "zero_rss");
    a.processes[1].rss_valid = 1;
    a.processes[1].rss_bytes = 0;
    set_proc(&a, 12, 102, 1000000000ULL, 30, "nonzero_rss");
    a.processes[2].rss_valid = 1;
    a.processes[2].rss_bytes = 512ULL * 1024;

    assert_eq(monitor_model_update(&m, &a), 0);
    assert_eq(m.nproc_rows, 3);
    /* First round has invalid CPU% so rows sort by PID ascending */
    assert_eq(m.proc_rows[0].pid, 10);
    assert_false(m.proc_rows[0].rss_valid);
    assert_eq(m.proc_rows[0].rss_bytes, 0);
    assert_eq(m.proc_rows[1].pid, 11);
    assert_true(m.proc_rows[1].rss_valid);
    assert_eq(m.proc_rows[1].rss_bytes, 0);
    assert_eq(m.proc_rows[2].pid, 12);
    assert_true(m.proc_rows[2].rss_valid);
    assert_eq(m.proc_rows[2].rss_bytes, 512ULL * 1024);

    /* Second round: RSS updates instantaneously while CPU% sorts desc */
    b.stat.sampled_ns = 2000000000ULL;
    set_cpu(&b, 0, 1, 200, 100);
    set_proc(&b, 10, 100, 2000000000ULL, 60, "missing_rss");
    b.processes[0].rss_valid = 0;
    b.processes[0].rss_bytes = 9999; /* ignored when !rss_valid */
    set_proc(&b, 11, 101, 2000000000ULL, 30, "zero_rss");
    b.processes[1].rss_valid = 1;
    b.processes[1].rss_bytes = 0;
    set_proc(&b, 12, 102, 2000000000ULL, 50, "nonzero_rss");
    b.processes[2].rss_valid = 1;
    b.processes[2].rss_bytes = 1024ULL * 1024;

    assert_eq(monitor_model_update(&m, &b), 0);
    assert_eq(m.nproc_rows, 3);
    /* PID 10 (50%) > PID 12 (20%) > PID 11 (10%) */
    assert_eq(m.proc_rows[0].pid, 10);
    assert_false(m.proc_rows[0].rss_valid);
    assert_eq(m.proc_rows[0].rss_bytes, 0);
    assert_eq(m.proc_rows[1].pid, 12);
    assert_true(m.proc_rows[1].rss_valid);
    assert_eq(m.proc_rows[1].rss_bytes, 1024ULL * 1024);
    assert_eq(m.proc_rows[2].pid, 11);
    assert_true(m.proc_rows[2].rss_valid);
    assert_eq(m.proc_rows[2].rss_bytes, 0);

    monitor_model_destroy(&m);
    free_sample(&a);
    free_sample(&b);
}

static TEST_FUNC(test_model_64_cpu_delta)
{
    struct monitor_model *m = calloc(1, sizeof(*m));
    struct monitor_sample *s1 = calloc(1, sizeof(*s1));
    struct monitor_sample *s2 = calloc(1, sizeof(*s2));
    assert_true(m != NULL && s1 != NULL && s2 != NULL);
    monitor_model_init(m);

    s1->stat_valid = 1;
    s1->stat.sampled_ns = 1000000000ULL;
    s1->stat.tick_hz = 100u;
    s1->stat.ncpu = 64u;
    s2->stat_valid = 1;
    s2->stat.sampled_ns = 2000000000ULL;
    s2->stat.tick_hz = 100u;
    s2->stat.ncpu = 64u;

    for (uint32_t i = 0; i < 64u; i++) {
        s1->stat.cpu[i].cpu_id = i;
        s1->stat.cpu[i].online = 1u;
        s1->stat.cpu[i].valid = 1u;
        s1->stat.cpu[i].epoch = 1u;
        s1->stat.cpu[i].tick_hz = 100u;
        s1->stat.cpu[i].busy_ticks = 10u;
        s1->stat.cpu[i].idle_ticks = 10u;

        s2->stat.cpu[i].cpu_id = i;
        s2->stat.cpu[i].online = 1u;
        s2->stat.cpu[i].valid = 1u;
        s2->stat.cpu[i].epoch = 1u;
        s2->stat.cpu[i].tick_hz = 100u;
        s2->stat.cpu[i].busy_ticks = 10u + (i < 32u ? 100u : 0u);
        s2->stat.cpu[i].idle_ticks = 10u + (i < 32u ? 0u : 100u);
    }

    assert_eq(monitor_model_update(m, s1), 0);
    assert_eq(m->ncpu_rows, 64u);
    assert_false(m->total_cpu.valid);

    assert_eq(monitor_model_update(m, s2), 0);
    assert_eq(m->ncpu_rows, 64u);
    assert_true(m->total_cpu.valid);
    assert_eq(m->total_cpu.percent_10000, 5000u);

    monitor_model_destroy(m);
    free(s2);
    free(s1);
    free(m);
}


/* ==================== RENDER ==================== */

/* Production monitor.c is compiled with -Dmain=monitor_main so the
 * fixture can drive it and still define its own main(). */
int monitor_main(int argc, char **argv);

/* ══ Output capture seam (render.c + monitor.c -> mon_test_fprintf) ══ */

static char   cap_buf[1 << 16];
static size_t cap_len;
static int    g_cursor_hidden;
static int    g_cursor_shown;
static int    g_alt_screen_entered;
static int    g_alt_screen_left;

/* Write-boundary accounting: how many output calls the renderer made,
 * and how many of them did NOT carry exactly one complete line.
 *
 * The console is a shared serial line.  A line emitted as several
 * separate writes can be torn in half by a concurrent writer (the
 * terminal's "[term-present]" / "[term-probe]" diagnostics go to the
 * same UART), which is how the monitor's "OS01 monitor" header used to
 * arrive as "OS01 mo" + "nitor" and cost the runner one frame.  A
 * renderer that emits each line with ONE write makes that impossible
 * for every writer that holds the serial lock across its buffer. */
static unsigned cap_calls;        /* total output calls */
static unsigned cap_split_calls;  /* calls that are not exactly one line */

int mon_test_fprintf(void *f, const char *fmt, ...)
{
    (void)f;
    va_list ap;
    va_start(ap, fmt);
    char tmp[4096];
    int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n > 0) {
        size_t add = (size_t)n;
        if (add > sizeof tmp - 1)
            add = sizeof tmp - 1;
        if (cap_len + add < sizeof cap_buf) {
            memcpy(cap_buf + cap_len, tmp, add);
            cap_len += add;
            cap_buf[cap_len] = '\0';
        }
        /* One call == one complete line: exactly one '\n', at the end.
         * The trailing end-of-frame erase-below sequence ("\x1b[J") is
         * intentionally emitted without a newline to avoid scrolling. */
        if (strcmp(tmp, "\x1b[J") != 0) {
            cap_calls++;
            size_t nl = 0;
            for (size_t i = 0; i < add; i++)
                if (tmp[i] == '\n')
                    nl++;
            if (nl != 1 || tmp[add - 1] != '\n')
                cap_split_calls++;
        }
    }
    if (strstr(tmp, "\x1b[?25l"))
        g_cursor_hidden = 1;
    if (strstr(tmp, "\x1b[?25h"))
        g_cursor_shown = 1;
    if (strstr(tmp, "\x1b[?1049h"))
        g_alt_screen_entered = 1;
    if (strstr(tmp, "\x1b[?1049l"))
        g_alt_screen_left = 1;
    return n;
}

int mon_test_fflush(void *f)
{
    (void)f;
    return 0;
}

/* ══ errno (non-TLS) seam ══ */
int mon_test_errno;

/* ══ Terminal / syscall shims ══ */

static struct termios g_canned_orig;
static int  g_tcgetattr_fail;
static int  tcsetattr_raw_seen;
static int  tcsetattr_restored;

static int g_isatty_stdin  = 1;
static int g_isatty_stdout = 1;

static int g_ioctl_fail;
static unsigned g_win_rows = 24, g_win_cols = 80;

int mon_test_isatty(int fd)
{
    return fd == STDIN_FILENO ? g_isatty_stdin : g_isatty_stdout;
}

int mon_test_tcgetattr(int fd, struct termios *t)
{
    (void)fd;
    if (g_tcgetattr_fail)
        return -1;
    *t = g_canned_orig;
    return 0;
}

int mon_test_tcsetattr(int fd, int action, const struct termios *t)
{
    (void)fd;
    (void)action;
    if (t->c_lflag == g_canned_orig.c_lflag &&
        t->c_iflag == g_canned_orig.c_iflag &&
        t->c_oflag == g_canned_orig.c_oflag &&
        t->c_cflag == g_canned_orig.c_cflag)
        tcsetattr_restored = 1;
    else
        tcsetattr_raw_seen = 1;
    return 0;
}

int mon_test_ioctl(int fd, unsigned long request, ...)
{
    (void)fd;
    va_list ap;
    va_start(ap, request);
    if (request == TIOCGWINSZ) {
        struct winsize *ws = va_arg(ap, struct winsize *);
        if (g_ioctl_fail) {
            va_end(ap);
            return -1;
        }
        ws->ws_row = (unsigned short)g_win_rows;
        ws->ws_col = (unsigned short)g_win_cols;
        ws->ws_xpixel = 0;
        ws->ws_ypixel = 0;
        va_end(ap);
        return 0;
    }
    va_end(ap);
    return -1;
}

/* ── Scripted clock ── */
static uint64_t g_now_ns;
static int      g_clock_fail_after = -1;   /* <0 never; 0 now; n after n */

int mon_test_clock_gettime(int clk_id, struct timespec *tp)
{
    (void)clk_id;
    if (g_clock_fail_after == 0)
        return -1;
    if (g_clock_fail_after > 0)
        g_clock_fail_after--;
    tp->tv_sec = g_now_ns / 1000000000ULL;
    tp->tv_nsec = g_now_ns % 1000000000ULL;
    return 0;
}

/* ── Scripted poll ── */
enum poll_kind { PK_TIMEOUT, PK_INPUT, PK_EOF, PK_SIGNAL, PK_ERROR };
struct poll_act { int kind; uint64_t advance_ns; char byte; int signo; };

static struct poll_act g_acts[64];
static int g_act_count, g_act_idx;

static sighandler_t g_sigint_handler;
static sighandler_t g_sigterm_handler;

sighandler_t mon_test_signal(int sig, sighandler_t handler)
{
    if (sig == SIGINT)
        g_sigint_handler = handler;
    else if (sig == SIGTERM)
        g_sigterm_handler = handler;
    return handler;
}

static int  g_have_key;
static char g_pending_key;
static int  g_have_eof;

int mon_test_poll(struct pollfd *fds, nfds_t nfds, int timeout)
{
    if (nfds == 0) {
        /* plain sleep used by --samples: advance the virtual clock so
         * the deadline is reached. */
        if (timeout > 0)
            g_now_ns += (uint64_t)timeout * 1000000ULL;
        return 0;
    }
    g_have_key = 0;
    g_have_eof = 0;
    if (g_act_idx >= g_act_count) {
        /* default: signal EOF so a runaway loop cannot hang the test */
        g_have_eof = 1;
        fds[0].revents = POLLIN | POLLHUP;
        return 1;
    }
    struct poll_act a = g_acts[g_act_idx++];
    g_now_ns += a.advance_ns;
    switch (a.kind) {
    case PK_TIMEOUT:
        return 0;
    case PK_INPUT:
        g_have_key = 1;
        g_pending_key = a.byte;
        fds[0].revents = POLLIN;
        return 1;
    case PK_EOF:
        g_have_eof = 1;
        fds[0].revents = POLLIN | POLLHUP;
        return 1;
    case PK_SIGNAL:
        if (a.signo == SIGINT && g_sigint_handler)
            g_sigint_handler(SIGINT);
        else if (a.signo == SIGTERM && g_sigterm_handler)
            g_sigterm_handler(SIGTERM);
        mon_test_errno = EINTR;
        return -1;
    case PK_ERROR:
    default:
        mon_test_errno = EIO;
        return -1;
    }
}

int64_t mon_main_read(int fd, void *buf, uint64_t size)
{
    (void)fd;
    (void)size;
    if (g_have_eof) {
        g_have_eof = 0;
        return 0;
    }
    if (g_have_key) {
        *(char *)buf = g_pending_key;
        g_have_key = 0;
        return 1;
    }
    return 0;   /* EOF by default */
}

/* ── Canned collection rounds ── */
static struct monitor_sample g_rounds[8];
static int g_round_count, g_round_idx;
static int g_collect_calls;

int mon_test_collect(struct monitor_sample *out)
{
    memset(out, 0, sizeof *out);
    g_collect_calls++;
    if (g_round_idx < g_round_count) {
        const struct monitor_sample *src = &g_rounds[g_round_idx++];
        out->stat_valid = src->stat_valid;
        out->stat = src->stat;
        out->mem_valid = src->mem_valid;
        out->mem = src->mem;
        out->thermal_valid = src->thermal_valid;
        out->thermal = src->thermal;
    }
    return 0;
}

void mon_test_sample_destroy(struct monitor_sample *out)
{
    if (out)
        memset(out, 0, sizeof *out);
}

/* ══ Fixture helpers ══ */

static void cap_reset(void)
{
    cap_len = 0;
    cap_buf[0] = '\0';
    cap_calls = 0;
    cap_split_calls = 0;
    g_cursor_hidden = 0;
    g_cursor_shown = 0;
    g_alt_screen_entered = 0;
    g_alt_screen_left = 0;
}

static const char *cap(void) { return cap_buf; }

static void render_fixture_reset(void)
{
    cap_reset();
    mon_test_errno = 0;

    memset(&g_canned_orig, 0, sizeof g_canned_orig);
    g_canned_orig.c_lflag = ISIG | ICANON | ECHO;
    g_canned_orig.c_iflag = ICRNL;
    g_canned_orig.c_oflag = OPOST;
    g_canned_orig.c_cflag = CS8 | CREAD;
    g_tcgetattr_fail = 0;
    tcsetattr_raw_seen = 0;
    tcsetattr_restored = 0;

    g_isatty_stdin = 1;
    g_isatty_stdout = 1;
    g_ioctl_fail = 0;
    g_win_rows = 24;
    g_win_cols = 80;

    g_now_ns = 0;
    g_clock_fail_after = -1;

    g_act_count = g_act_idx = 0;
    g_have_key = 0;
    g_have_eof = 0;
    g_sigint_handler = NULL;
    g_sigterm_handler = NULL;

    memset(g_rounds, 0, sizeof g_rounds);
    g_round_count = g_round_idx = 0;
    g_collect_calls = 0;
}

static void add_round_cpu(struct monitor_sample *s, uint32_t id, uint64_t epoch,
                          uint64_t busy, uint64_t idle)
{
    struct monitor_cpu_sample *c = &s->stat.cpu[s->stat.ncpu++];
    memset(c, 0, sizeof *c);
    c->cpu_id = id;
    c->online = 1;
    c->valid = 1;
    c->epoch = epoch;
    c->busy_ticks = busy;
    c->idle_ticks = idle;
    c->tick_hz = s->stat.tick_hz;
}

/* Round that yields a 50% total delta against the base round. */
static void script_two_rounds_50pct(void)
{
    struct monitor_sample *r0 = &g_rounds[g_round_count++];
    memset(r0, 0, sizeof *r0);
    r0->stat_valid = 1;
    r0->stat.tick_hz = 100;
    add_round_cpu(r0, 0, 1, 0, 0);
    add_round_cpu(r0, 1, 1, 0, 0);

    struct monitor_sample *r1 = &g_rounds[g_round_count++];
    memset(r1, 0, sizeof *r1);
    r1->stat_valid = 1;
    r1->stat.tick_hz = 100;
    add_round_cpu(r1, 0, 1, 100, 0);   /* core0 fully busy */
    add_round_cpu(r1, 1, 1, 0, 100);   /* core1 fully idle */
}

static void act_timeout(uint64_t ns)
{
    g_acts[g_act_count].kind = PK_TIMEOUT;
    g_acts[g_act_count].advance_ns = ns;
    g_act_count++;
}

static void act_input(char c)
{
    g_acts[g_act_count].kind = PK_INPUT;
    g_acts[g_act_count].byte = c;
    g_act_count++;
}

static void act_eof(void)
{
    g_acts[g_act_count].kind = PK_EOF;
    g_act_count++;
}

static void act_signal(int signo)
{
    g_acts[g_act_count].kind = PK_SIGNAL;
    g_acts[g_act_count].signo = signo;
    g_act_count++;
}

/* ── ANSI integrity scanner ── */
static int ansi_wellformed(const char *s, int *count)
{
    size_t n = strlen(s);
    int ok = 1, c = 0;
    for (size_t i = 0; i < n; i++) {
        if ((unsigned char)s[i] == 0x1b) {
            c++;
            if (i + 1 >= n || s[i + 1] != '[') { ok = 0; break; }
            size_t j = i + 2;
            while (j < n && !((unsigned char)s[j] >= 0x40 && (unsigned char)s[j] <= 0x7e))
                j++;
            if (j >= n) { ok = 0; break; }   /* ran off the end: split seq */
            i = j;
        }
    }
    if (count)
        *count = c;
    return ok;
}

static int max_run(const char *s, char ch)
{
    int best = 0, cur = 0;
    for (const char *p = s; *p; p++) {
        if (*p == ch) { cur++; if (cur > best) best = cur; }
        else cur = 0;
    }
    return best;
}

/* ══ Renderer tests (direct model -> monitor_render) ══ */

static struct monitor_process_row g_rows[16];

static void base_model(struct monitor_model *m)
{
    memset(m, 0, sizeof *m);
    m->proc_rows = g_rows;
    m->nproc_rows = 0;
}

static void test_percent_and_invalid(void)
{
    struct monitor_model m;
    base_model(&m);
    m.total_cpu.valid = true;
    m.total_cpu.percent_10000 = 5000;
    m.ncpu_rows = 1;
    m.cpu_rows[0].cpu_id = 0;
    m.cpu_rows[0].online = true;
    m.cpu_rows[0].pct.valid = true;
    m.cpu_rows[0].pct.percent_10000 = 5000;

    cap_reset();
    assert_eq(monitor_render(stdout, &m, 24, 0), 0);
    assert_not_null(strstr(cap(), "50.0%"));
    assert_true(memchr(cap(), 0x1b, cap_len) == NULL);   /* plain: no ANSI */

    /* invalid -> "--" */
    m.total_cpu.valid = false;
    m.cpu_rows[0].pct.valid = false;
    cap_reset();
    assert_eq(monitor_render(stdout, &m, 24, 0), 0);
    assert_not_null(strstr(cap(), "--"));
    assert_true(strstr(cap(), "50.0%") == NULL);

    /* one-decimal rounding of the 10000 scale */
    m.total_cpu.valid = true;
    m.total_cpu.percent_10000 = 3333;
    cap_reset();
    assert_eq(monitor_render(stdout, &m, 24, 0), 0);
    assert_not_null(strstr(cap(), "33.3%"));
}

static void test_pmm_label(void)
{
    struct monitor_model m;
    base_model(&m);
    m.mem_valid = true;
    m.mem_total_bytes = 98ULL << 20;    /* 98.0 MiB */
    m.mem_used_bytes  = 12ULL << 20;    /* 12.0 MiB */
    m.mem_free_bytes  = 86ULL << 20;
    m.mem_pct.valid = true;
    m.mem_pct.percent_10000 = 1224;     /* ~12.24% -> 12.2% */

    cap_reset();
    assert_eq(monitor_render(stdout, &m, 24, 0), 0);
    assert_not_null(strstr(cap(), "PMM 占用"));
    assert_not_null(strstr(cap(), "MiB"));
    assert_not_null(strstr(cap(), "12.0 MiB"));
    assert_not_null(strstr(cap(), "98.0 MiB"));

    m.mem_valid = false;
    cap_reset();
    assert_eq(monitor_render(stdout, &m, 24, 0), 0);
    assert_not_null(strstr(cap(), "PMM 占用: --"));
}

static void test_thermal_source_labels(void)
{
    struct monitor_model m;
    base_model(&m);
    m.thermal_valid = true;
    m.thermal.state = MONITOR_THERMAL_STATE_OK;
    m.thermal.cpu_id = 0;
    m.thermal.temp_mc = 45000;

    m.thermal.source = MONITOR_THERMAL_SOURCE_CORE_DTS;
    cap_reset();
    assert_eq(monitor_render(stdout, &m, 24, 0), 0);
    assert_not_null(strstr(cap(), "Core Temp"));
    assert_not_null(strstr(cap(), "45.0"));

    m.thermal.source = MONITOR_THERMAL_SOURCE_PACKAGE_DTS;
    cap_reset();
    assert_eq(monitor_render(stdout, &m, 24, 0), 0);
    assert_not_null(strstr(cap(), "Package Temp"));
    assert_true(strstr(cap(), "Core Temp") == NULL);

    m.thermal.source = MONITOR_THERMAL_SOURCE_SOC_SENSOR;
    m.thermal.temp_mc = 48250;
    cap_reset();
    assert_eq(monitor_render(stdout, &m, 24, 0), 0);
    assert_not_null(strstr(cap(), "Temp: SoC 48.2'C"));
    assert_true(strstr(cap(), "CPU0") == NULL);
    assert_true(strstr(cap(), "Core Temp") == NULL);
    assert_true(strstr(cap(), "Package Temp") == NULL);

    /* negative temperature and INT32_MIN boundary (no signed negation UB) */
    m.thermal.temp_mc = -5300;
    cap_reset();
    assert_eq(monitor_render(stdout, &m, 24, 0), 0);
    assert_not_null(strstr(cap(), "Temp: SoC -5.3'C"));

    m.thermal.temp_mc = INT32_MIN;
    cap_reset();
    assert_eq(monitor_render(stdout, &m, 24, 0), 0);
    assert_not_null(strstr(cap(), "Temp: SoC -2147483.6'C"));

    m.thermal.temp_mc = 45000;
    m.thermal.source = MONITOR_THERMAL_SOURCE_NONE;
    cap_reset();
    assert_eq(monitor_render(stdout, &m, 24, 0), 0);
    assert_true(strstr(cap(), "Core Temp") == NULL);
    assert_true(strstr(cap(), "Package Temp") == NULL);
    assert_true(strstr(cap(), "SoC") == NULL);
}

static void test_thermal_stale_and_unsupported(void)
{
    struct monitor_model m;
    base_model(&m);
    m.thermal_valid = true;
    m.thermal.state = MONITOR_THERMAL_STATE_STALE;
    cap_reset();
    assert_eq(monitor_render(stdout, &m, 24, 0), 0);
    assert_not_null(strstr(cap(), "expired"));

    m.thermal.state = MONITOR_THERMAL_STATE_UNSUPPORTED;
    cap_reset();
    assert_eq(monitor_render(stdout, &m, 24, 0), 0);
    assert_not_null(strstr(cap(), "unsupported"));
    assert_true(strstr(cap(), "expired") == NULL);
}

static void test_proc_name_escaped_plain(void)
{
    struct monitor_model m;
    base_model(&m);
    m.nproc_rows = 1;
    memset(&g_rows[0], 0, sizeof g_rows[0]);
    g_rows[0].pid = 7;
    g_rows[0].state = 'R';
    g_rows[0].comm[0] = (char)0x1b;   /* ESC control byte */
    g_rows[0].comm[1] = '\\';         /* backslash */
    g_rows[0].comm[2] = 'x';
    g_rows[0].comm[3] = '\0';

    cap_reset();
    assert_eq(monitor_render(stdout, &m, 24, 0), 0);    /* plain layout */
    /* No raw control byte is ever sent to the terminal... */
    assert_true(memchr(cap(), 0x1b, cap_len) == NULL);
    /* ...the ESC and the backslash are shown as literal text instead. */
    assert_not_null(strstr(cap(), "\\x1b"));
    assert_not_null(strstr(cap(), "\\\\x"));
}

static void test_narrow_truncation_keeps_ansi(void)
{
    struct monitor_model m;
    base_model(&m);
    m.nproc_rows = 1;
    memset(&g_rows[0], 0, sizeof g_rows[0]);
    g_rows[0].pid = 1;
    g_rows[0].state = 'R';
    for (int i = 0; i < 40; i++)
        g_rows[0].comm[i] = 'A';
    g_rows[0].comm[40] = '\0';

    cap_reset();
    assert_eq(monitor_render(stdout, &m, 24, 34), 0);   /* ANSI, narrow */
    int seqs = 0;
    assert_true(ansi_wellformed(cap(), &seqs));         /* no split sequences */
    assert_true(seqs > 0);                              /* ANSI mode active */
    assert_not_null(strstr(cap(), "\x1b[0m"));          /* attribute closed */
    assert_true(max_run(cap(), 'A') < 40);              /* name truncated */
    assert_true(max_run(cap(), 'A') >= 4);              /* ...but visible */

    /* ultra-narrow: even the fixed prefix (PID/CPU%/RSS/S) must clamp cleanly */
    cap_reset();
    assert_eq(monitor_render(stdout, &m, 24, 20), 0);
    seqs = 0;
    assert_true(ansi_wellformed(cap(), &seqs));
    assert_true(seqs > 0);
    assert_not_null(strstr(cap(), "\x1b[0m"));
    assert_eq(max_run(cap(), 'A'), 0);

    /* plain layout does NOT truncate and emits no ANSI at all */
    cap_reset();
    assert_eq(monitor_render(stdout, &m, 24, 0), 0);
    assert_true(memchr(cap(), 0x1b, cap_len) == NULL);
    assert_true(max_run(cap(), 'A') == 40);
}

/* The renderer must emit each output line with exactly ONE write.
 *
 * The console is a shared serial line: the terminal's "[term-present]"
 * / "[term-probe]" diagnostics go to the same UART and hold the serial
 * lock across their whole buffer, while a per-byte writer (fb.c's
 * fb_write, the panic path) can land anywhere.  A line split across
 * several writes can therefore be torn in half -- the monitor header
 * used to arrive as "OS01 mo" + "nitor", which cost the QEMU runner
 * one frame and made the 2-core monitor case time out.  One write per
 * line makes the tear impossible for every lock-holding writer. */
static void test_output_writes_whole_lines(void)
{
    struct monitor_model m;
    base_model(&m);
    m.total_cpu.valid = true;
    m.total_cpu.percent_10000 = 5000;
    m.ncpu_rows = 1;
    m.cpu_rows[0].cpu_id = 0;
    m.cpu_rows[0].online = true;
    m.cpu_rows[0].pct.valid = true;
    m.cpu_rows[0].pct.percent_10000 = 5000;
    m.nproc_rows = 1;
    memset(&g_rows[0], 0, sizeof g_rows[0]);
    g_rows[0].pid = 42;
    g_rows[0].state = 'R';
    snprintf(g_rows[0].comm, sizeof g_rows[0].comm, "init");

    /* plain layout */
    cap_reset();
    assert_eq(monitor_render(stdout, &m, 24, 0), 0);
    assert_true(cap_calls > 0);
    assert_eq(cap_split_calls, 0);

    /* ANSI layout: the leading cursor-home escape belongs to the first
     * line, it must not become a write of its own */
    cap_reset();
    assert_eq(monitor_render(stdout, &m, 24, 80), 0);
    assert_true(cap_calls > 0);
    assert_eq(cap_split_calls, 0);

    /* one call per line, so the call count equals the newline count */
    size_t nlines = 0;
    for (size_t i = 0; i < cap_len; i++)
        if (cap_buf[i] == '\n')
            nlines++;
    assert_eq(cap_calls, nlines);
}

/* The line buffer must be large enough for the longest line this
 * renderer can produce.
 *
 * A comm is re-escaped at up to 4 bytes per byte (spec §6), so the
 * worst case is TASK_COMM_LEN-1 control bytes -> 4 bytes each, plus
 * the row prefix, the "(expired)" marker and the ANSI attributes.  If
 * the buffer were too small, tw_put_raw() would flush mid-line and
 * reintroduce exactly the split this change removes -- so pin the
 * bound here instead of trusting the arithmetic. */
static void test_longest_line_stays_one_write(void)
{
    struct monitor_model m;
    base_model(&m);
    m.nproc_rows = 1;
    memset(&g_rows[0], 0, sizeof g_rows[0]);
    g_rows[0].pid = 1;
    g_rows[0].state = 'R';
    g_rows[0].stale = true;
    for (int i = 0; i < 63; i++)
        g_rows[0].comm[i] = 0x01;      /* worst case: 4 escaped bytes each */
    g_rows[0].comm[63] = '\0';

    /* plain layout */
    cap_reset();
    assert_eq(monitor_render(stdout, &m, 24, 0), 0);
    assert_eq(cap_split_calls, 0);

    /* ANSI layout: the same row plus the attribute markers */
    cap_reset();
    assert_eq(monitor_render(stdout, &m, 24, 200), 0);
    assert_eq(cap_split_calls, 0);
    assert_true(cap_calls > 0);
}

static void test_first_round_all_dashes(void)
{
    struct monitor_model m;
    base_model(&m);
    memset(&m, 0, sizeof m);        /* zeroed model, nothing valid */
    m.ncpu_rows = 2;
    m.cpu_rows[0].cpu_id = 0;
    m.cpu_rows[0].online = true;
    m.cpu_rows[1].cpu_id = 1;
    m.cpu_rows[1].online = true;
    cap_reset();
    assert_eq(monitor_render(stdout, &m, 24, 0), 0);
    assert_not_null(strstr(cap(), "CPU0: --"));
    assert_not_null(strstr(cap(), "CPU1: --"));
    assert_not_null(strstr(cap(), "CPU total: --"));
}

/* ══ Lifecycle tests (drive main through the shims) ══ */

static void test_unknown_argument(void)
{
    render_fixture_reset();
    char *av[] = { (char *)"monitor", (char *)"--bogus", NULL };
    int rc = monitor_main(2, av);
    assert_true(rc != 0);
    assert_true(strstr(cap(), "unknown argument") != NULL);

    render_fixture_reset();
    av[1] = (char *)"--windowed";
    assert_eq(monitor_main(2, av), 2);
    assert_true(strstr(cap(), "unknown argument") != NULL);
}

static void test_samples_mode_plain_finite(void)
{
    render_fixture_reset();
    g_isatty_stdin = 0;
    g_isatty_stdout = 0;
    script_two_rounds_50pct();
    char *av[] = { (char *)"monitor", (char *)"--samples", (char *)"2", NULL };
    int rc = monitor_main(3, av);
    assert_eq(rc, 0);
    assert_eq(g_collect_calls, 2);                       /* finite */
    assert_true(memchr(cap(), 0x1b, cap_len) == NULL);   /* no ANSI */
    assert_not_null(strstr(cap(), "50.0%"));
    /* a --samples run must not touch the terminal */
    assert_false(tcsetattr_raw_seen);
    assert_false(g_cursor_hidden);
}

static void test_stdin_eof_exits(void)
{
    render_fixture_reset();
    g_isatty_stdin = 0;              /* input pipe, output not a TTY */
    g_isatty_stdout = 0;
    script_two_rounds_50pct();
    act_timeout(1000000000ULL);
    act_timeout(1000000000ULL);
    act_eof();                       /* read() -> 0 */
    char *av[] = { (char *)"monitor", NULL };
    int rc = monitor_main(1, av);
    assert_eq(rc, 0);
    assert_true(g_collect_calls >= 1);
    /* non-TTY: plain, no escape bytes, no termios touched */
    assert_true(memchr(cap(), 0x1b, cap_len) == NULL);
    assert_false(tcsetattr_raw_seen);
}

static void test_offline_cpu_not_rendered(void)
{
    struct monitor_model m;
    base_model(&m);
    m.ncpu_rows = 2;
    m.cpu_rows[0].cpu_id = 0;
    m.cpu_rows[0].online = true;
    m.cpu_rows[0].pct.valid = true;
    m.cpu_rows[0].pct.percent_10000 = 5000;
    m.cpu_rows[1].cpu_id = 1;
    m.cpu_rows[1].online = false;
    m.cpu_rows[1].pct.valid = false;
    cap_reset();
    assert_eq(monitor_render(stdout, &m, 24, 0), 0);
    assert_not_null(strstr(cap(), "CPU0: 50.0%"));
    assert_true(strstr(cap(), "CPU1") == NULL);
    assert_true(strstr(cap(), "offline") == NULL);
}

static void test_q_restores_terminal(void)
{
    render_fixture_reset();
    script_two_rounds_50pct();
    act_timeout(1000000000ULL);      /* -> round 1 (-- ) */
    act_timeout(1000000000ULL);      /* -> round 2 (50.0%) */
    act_input('q');
    char *av[] = { (char *)"monitor", NULL };
    int rc = monitor_main(1, av);

    bool termios_restored = tcsetattr_restored;
    bool cursor_restored = g_cursor_shown;
    assert_eq(rc, 0);
    assert_true(tcsetattr_raw_seen);                 /* entered raw mode */
    assert_true(termios_restored && cursor_restored);/* KEY assertion */
    assert_true(g_alt_screen_entered);               /* entered alt screen */
    assert_true(g_alt_screen_left);                  /* restored main screen */
    assert_true(strstr(cap(), "50.0%") != NULL);     /* KEY assertion */
    assert_true(g_cursor_hidden);                    /* cursor was hidden */
    /* the first round rendered an invalid (dim) percentage: "--" */
    assert_not_null(strstr(cap(), "\x1b[2m--"));
}

static void test_sigint_restores_terminal(void)
{
    render_fixture_reset();
    act_timeout(1000000000ULL);
    act_signal(SIGINT);
    char *av[] = { (char *)"monitor", NULL };
    int rc = monitor_main(1, av);
    bool termios_restored = tcsetattr_restored;
    bool cursor_restored = g_cursor_shown;
    assert_eq(rc, 0);
    assert_true(termios_restored && cursor_restored);
    assert_true(g_alt_screen_left);
}

static void test_sigterm_restores_terminal(void)
{
    render_fixture_reset();
    act_timeout(1000000000ULL);
    act_signal(SIGTERM);
    char *av[] = { (char *)"monitor", NULL };
    int rc = monitor_main(1, av);
    bool termios_restored = tcsetattr_restored;
    bool cursor_restored = g_cursor_shown;
    assert_eq(rc, 0);
    assert_true(termios_restored && cursor_restored);
    assert_true(g_alt_screen_left);
}

static void test_init_failure_after_terminal_setup(void)
{
    render_fixture_reset();
    g_clock_fail_after = 0;          /* deadline clock call fails */
    char *av[] = { (char *)"monitor", NULL };
    int rc = monitor_main(1, av);
    bool termios_restored = tcsetattr_restored;
    bool cursor_restored = g_cursor_shown;
    assert_true(rc != 0);
    assert_true(termios_restored && cursor_restored);
}

static void test_tcgetattr_failure_no_restore(void)
{
    render_fixture_reset();
    g_tcgetattr_fail = 1;
    char *av[] = { (char *)"monitor", NULL };
    int rc = monitor_main(1, av);
    assert_true(rc != 0);
    /* never write back an uninitialized termios copy */
    assert_false(tcsetattr_restored);
    assert_false(tcsetattr_raw_seen);
    /* never entered the screen, so the cursor was never hidden */
    assert_false(g_cursor_hidden);
}

static void test_three_second_delay_one_catchup(void)
{
    render_fixture_reset();
    script_two_rounds_50pct();
    act_timeout(3000000000ULL);      /* poll wakes 3s late */
    act_input('q');
    char *av[] = { (char *)"monitor", NULL };
    int rc = monitor_main(1, av);
    assert_eq(rc, 0);
    /* exactly ONE catch-up sample despite three elapsed seconds */
    assert_eq(g_collect_calls, 1);
    bool termios_restored = tcsetattr_restored;
    bool cursor_restored = g_cursor_shown;
    assert_true(termios_restored && cursor_restored);
}


static void test_process_rss_column_and_overflow(void)
{
    struct monitor_model m;
    base_model(&m);
    m.nproc_rows = 6;
    memset(g_rows, 0, sizeof(g_rows[0]) * 6);

    g_rows[0].pid = 1;  g_rows[0].state = 'S'; strcpy(g_rows[0].comm, "absent");
    g_rows[0].rss_valid = false; g_rows[0].rss_bytes = 0;

    g_rows[1].pid = 2;  g_rows[1].state = 'Z'; strcpy(g_rows[1].comm, "zero");
    g_rows[1].rss_valid = true;  g_rows[1].rss_bytes = 0;

    g_rows[2].pid = 3;  g_rows[2].state = 'R'; strcpy(g_rows[2].comm, "kib");
    g_rows[2].rss_valid = true;  g_rows[2].rss_bytes = 4096;

    g_rows[3].pid = 4;  g_rows[3].state = 'S'; strcpy(g_rows[3].comm, "mib");
    g_rows[3].rss_valid = true;  g_rows[3].rss_bytes = 1536ULL * 1024;

    g_rows[4].pid = 5;  g_rows[4].state = 'S'; strcpy(g_rows[4].comm, "gib");
    g_rows[4].rss_valid = true;  g_rows[4].rss_bytes = 2ULL * 1024 * 1024 * 1024;

    g_rows[5].pid = 6;  g_rows[5].state = 'S'; strcpy(g_rows[5].comm, "huge");
    g_rows[5].rss_valid = true;  g_rows[5].rss_bytes = UINT64_MAX;

    cap_reset();
    assert_eq(monitor_render(stdout, &m, 24, 0), 0);
    assert_not_null(strstr(cap(), "  PID    CPU%     RSS  S  NAME\n"));
    assert_not_null(strstr(cap(), "     1      --      --  S  absent\n"));
    assert_not_null(strstr(cap(), "     2      --       0  Z  zero\n"));
    assert_not_null(strstr(cap(), "     3      --      4K  R  kib\n"));
    assert_not_null(strstr(cap(), "     4      --    1.5M  S  mib\n"));
    assert_not_null(strstr(cap(), "     5      --    2.0G  S  gib\n"));
    /* UINT64_MAX must not overflow or corrupt the row */
    assert_not_null(strstr(cap(), "G  S  huge\n"));
}

static void test_shorter_proc_list_erases_below(void)
{
    struct monitor_model m;
    base_model(&m);
    m.nproc_rows = 1;
    memset(&g_rows[0], 0, sizeof g_rows[0]);
    g_rows[0].pid = 1;
    g_rows[0].state = 'R';
    strcpy(g_rows[0].comm, "init");

    /* ANSI mode with room below the last row: must emit CSI J at the end */
    cap_reset();
    assert_eq(monitor_render(stdout, &m, 24, 80), 0);
    int seqs = 0;
    assert_true(ansi_wellformed(cap(), &seqs));
    assert_true(cap_len >= 3);
    assert_eq(strcmp(cap() + cap_len - 3, "\x1b[J"), 0);

    /* ANSI mode when output fills the row budget: must NOT emit CSI J */
    cap_reset();
    assert_eq(monitor_render(stdout, &m, 6, 80), 0);
    assert_true(strstr(cap(), "\x1b[J") == NULL);

    /* Plain mode: never emits ANSI sequences */
    cap_reset();
    assert_eq(monitor_render(stdout, &m, 24, 0), 0);
    assert_true(memchr(cap(), 0x1b, cap_len) == NULL);
}


/* ── CPUFREQ-S0 M3 tests: parser, collect, model, fmt_khz, render ─── */

static void test_cpufreq_parse_and_collect(void)
{
    struct monitor_cpufreq_sample cf;

    /* Valid x86_aperf payload with unknown header + unknown line key +
     * sampled_ns > SampleNs (allowed cross-CPU skew) + space/tab separator */
    const char *valid_x86 =
        "Version: 1\n"
        "SampleNs: 184000000000\n"
        "Backend: x86_aperf\n"
        "TscInvariant: 1\n"
        "Arat: 1\n"
        "CpuCount: 2\n"
        "FutureHdr: ignored_value\n"
        "cpu0:\tonline=1 state=ok reason=none source=x86_aperf cpc_space=none cur_khz=3842000 base_khz=3000000 min_khz=0 max_khz=0 sampled_ns=184000000500 extra_key=abc\n"
        "cpu1:  online=1 state=stale reason=none source=x86_aperf cpc_space=none cur_khz=3100000 base_khz=3000000 min_khz=0 max_khz=0 sampled_ns=180000000000\n";
    assert_eq(monitor_parse_cpufreq(valid_x86, strlen(valid_x86), &cf), 0);
    assert_eq(strcmp(cf.backend, "x86_aperf"), 0);
    assert_eq(cf.tsc_invariant, 1);
    assert_eq(cf.arat, 1);
    assert_eq(cf.ncpu, 2u);
    assert_eq(cf.cpu[0].state, MONITOR_CPUFREQ_STATE_OK);
    assert_eq(cf.cpu[0].source, MONITOR_CPUFREQ_SOURCE_X86_APERF);
    assert_eq(cf.cpu[0].cur_khz, 3842000u);
    assert_eq(cf.cpu[0].base_khz, 3000000u);
    assert_eq(cf.cpu[0].sampled_ns, 184000000500ULL);
    assert_eq(cf.cpu[1].state, MONITOR_CPUFREQ_STATE_STALE);

    /* Valid acpi_cppc static_meta payload */
    const char *valid_cppc =
        "Version: 1\n"
        "SampleNs: 9000\n"
        "Backend: acpi_cppc\n"
        "TscInvariant: na\n"
        "Arat: na\n"
        "CpuCount: 1\n"
        "cpu0:\tonline=1 state=static_meta reason=cpc_pcc_only source=acpi_cppc_meta cpc_space=pcc cur_khz=0 base_khz=2200000 min_khz=800000 max_khz=2600000 sampled_ns=9000\n";
    assert_eq(monitor_parse_cpufreq(valid_cppc, strlen(valid_cppc), &cf), 0);
    assert_eq(strcmp(cf.backend, "acpi_cppc"), 0);
    assert_eq(cf.tsc_invariant, -1);
    assert_eq(cf.arat, -1);
    assert_eq(cf.cpu[0].state, MONITOR_CPUFREQ_STATE_STATIC_META);
    assert_eq(cf.cpu[0].reason, MONITOR_CPUFREQ_REASON_CPC_PCC_ONLY);
    assert_eq(cf.cpu[0].cpc_space, MONITOR_CPUFREQ_CPC_SPACE_PCC);
    assert_eq(cf.cpu[0].max_khz, 2600000u);

    /* Valid none / unsupported payload */
    const char *valid_none =
        "Version: 1\nSampleNs: 10\nBackend: none\nTscInvariant: 0\nArat: 0\nCpuCount: 1\n"
        "cpu0:\tonline=1 state=unsupported reason=hypervisor source=none cpc_space=none cur_khz=0 base_khz=0 min_khz=0 max_khz=0 sampled_ns=10\n";
    assert_eq(monitor_parse_cpufreq(valid_none, strlen(valid_none), &cf), 0);
    assert_eq(cf.cpu[0].state, MONITOR_CPUFREQ_STATE_UNSUPPORTED);
    assert_eq(cf.cpu[0].reason, MONITOR_CPUFREQ_REASON_HYPERVISOR);

    /* Overlong (> MONITOR_CPUFREQ_CAP) -> -EOVERFLOW */
    assert_eq(monitor_parse_cpufreq(valid_none, MONITOR_CPUFREQ_CAP + 1u, &cf), -EOVERFLOW);

    /* Bad payloads -> -EINVAL */
    /* Missing required header key (Arat) */
    const char *bad_missing_hdr =
        "Version: 1\nSampleNs: 10\nBackend: none\nTscInvariant: 0\nCpuCount: 0\n";
    assert_eq(monitor_parse_cpufreq(bad_missing_hdr, strlen(bad_missing_hdr), &cf), -EINVAL);

    /* Duplicate header key */
    const char *bad_dup_hdr =
        "Version: 1\nSampleNs: 10\nSampleNs: 11\nBackend: none\nTscInvariant: 0\nArat: 0\nCpuCount: 0\n";
    assert_eq(monitor_parse_cpufreq(bad_dup_hdr, strlen(bad_dup_hdr), &cf), -EINVAL);

    /* Wrong Version */
    const char *bad_ver =
        "Version: 2\nSampleNs: 10\nBackend: none\nTscInvariant: 0\nArat: 0\nCpuCount: 0\n";
    assert_eq(monitor_parse_cpufreq(bad_ver, strlen(bad_ver), &cf), -EINVAL);

    /* Invalid TscInvariant */
    const char *bad_tsc =
        "Version: 1\nSampleNs: 10\nBackend: none\nTscInvariant: 2\nArat: 0\nCpuCount: 0\n";
    assert_eq(monitor_parse_cpufreq(bad_tsc, strlen(bad_tsc), &cf), -EINVAL);

    /* CpuCount > 64 */
    const char *bad_cnt =
        "Version: 1\nSampleNs: 10\nBackend: none\nTscInvariant: 0\nArat: 0\nCpuCount: 65\n";
    assert_eq(monitor_parse_cpufreq(bad_cnt, strlen(bad_cnt), &cf), -EINVAL);

    /* CpuCount mismatch (missing cpu1:) */
    const char *bad_mismatch =
        "Version: 1\nSampleNs: 10\nBackend: none\nTscInvariant: 0\nArat: 0\nCpuCount: 2\n"
        "cpu0:\tonline=1 state=unsupported reason=none source=none cpc_space=none cur_khz=0 base_khz=0 min_khz=0 max_khz=0 sampled_ns=10\n";
    assert_eq(monitor_parse_cpufreq(bad_mismatch, strlen(bad_mismatch), &cf), -EINVAL);

    /* Sparse cpu1 without cpu0 */
    const char *bad_sparse =
        "Version: 1\nSampleNs: 10\nBackend: none\nTscInvariant: 0\nArat: 0\nCpuCount: 1\n"
        "cpu1:\tonline=1 state=unsupported reason=none source=none cpc_space=none cur_khz=0 base_khz=0 min_khz=0 max_khz=0 sampled_ns=10\n";
    assert_eq(monitor_parse_cpufreq(bad_sparse, strlen(bad_sparse), &cf), -EINVAL);

    /* Leading zero cpu00: */
    const char *bad_zero =
        "Version: 1\nSampleNs: 10\nBackend: none\nTscInvariant: 0\nArat: 0\nCpuCount: 1\n"
        "cpu00:\tonline=1 state=unsupported reason=none source=none cpc_space=none cur_khz=0 base_khz=0 min_khz=0 max_khz=0 sampled_ns=10\n";
    assert_eq(monitor_parse_cpufreq(bad_zero, strlen(bad_zero), &cf), -EINVAL);

    /* Duplicate cpu0: */
    const char *bad_dup_cpu =
        "Version: 1\nSampleNs: 10\nBackend: none\nTscInvariant: 0\nArat: 0\nCpuCount: 2\n"
        "cpu0:\tonline=1 state=unsupported reason=none source=none cpc_space=none cur_khz=0 base_khz=0 min_khz=0 max_khz=0 sampled_ns=10\n"
        "cpu0:\tonline=1 state=unsupported reason=none source=none cpc_space=none cur_khz=0 base_khz=0 min_khz=0 max_khz=0 sampled_ns=10\n";
    assert_eq(monitor_parse_cpufreq(bad_dup_cpu, strlen(bad_dup_cpu), &cf), -EINVAL);

    /* Duplicate k=v key inside cpu line */
    const char *bad_dup_kv =
        "Version: 1\nSampleNs: 10\nBackend: none\nTscInvariant: 0\nArat: 0\nCpuCount: 1\n"
        "cpu0:\tonline=1 online=1 state=unsupported reason=none source=none cpc_space=none cur_khz=0 base_khz=0 min_khz=0 max_khz=0 sampled_ns=10\n";
    assert_eq(monitor_parse_cpufreq(bad_dup_kv, strlen(bad_dup_kv), &cf), -EINVAL);

    /* Collect ENOENT -> cpufreq_present=false, cpufreq_error=false */
    struct monitor_sample s;
    monitor_sample_init(&s);
    collect_fixture_reset(0);
    assert_eq(monitor_collect(&s), 0);
    assert_false(s.cpufreq_present);
    assert_false(s.cpufreq_error);
    monitor_sample_destroy(&s);

    /* Collect EACCES -> cpufreq_present=false, cpufreq_error=true */
    collect_fixture_reset(0);
    struct fake_file *ff = fixture_add("/proc/cpufreq", valid_x86);
    ff->open_err = EACCES;
    assert_eq(monitor_collect(&s), 0);
    assert_false(s.cpufreq_present);
    assert_true(s.cpufreq_error);
    monitor_sample_destroy(&s);

    /* Collect valid /proc/cpufreq -> cpufreq_present=true, cpufreq_error=false */
    collect_fixture_reset(0);
    fixture_add("/proc/cpufreq", valid_x86);
    assert_eq(monitor_collect(&s), 0);
    assert_true(s.cpufreq_present);
    assert_false(s.cpufreq_error);
    assert_eq(s.cpufreq.ncpu, 2u);
    assert_eq(s.cpufreq.cpu[0].cur_khz, 3842000u);
    monitor_sample_destroy(&s);
}

static void test_cpufreq_model_aggregation(void)
{
    struct monitor_model m;
    struct monitor_sample s;
    monitor_model_init(&m);
    memset(&s, 0, sizeof(s));

    /* Round 1: cpu0 online ok (max_khz=0, base_khz=3000000, cur=3842000),
     * cpu1 online ok (cur=1800000, max=4200000),
     * cpu2 offline ok (cur=5000000, max=6000000) -> MUST be excluded */
    s.stat_valid = 1;
    s.stat.tick_hz = 100;
    s.stat.ncpu = 3;
    for (uint32_t i = 0; i < 3; i++) {
        s.stat.cpu[i].cpu_id = i;
        s.stat.cpu[i].online = (i < 2) ? 1u : 0u;
        s.stat.cpu[i].valid = 1u;
        s.stat.cpu[i].tick_hz = 100u;
    }
    s.cpufreq_present = true;
    s.cpufreq_error = false;
    s.cpufreq.ncpu = 3;
    s.cpufreq.cpu[0].cpu_id = 0; s.cpufreq.cpu[0].online = 1;
    s.cpufreq.cpu[0].state = MONITOR_CPUFREQ_STATE_OK;
    s.cpufreq.cpu[0].cur_khz = 3842000u; s.cpufreq.cpu[0].base_khz = 3000000u; s.cpufreq.cpu[0].max_khz = 0u;

    s.cpufreq.cpu[1].cpu_id = 1; s.cpufreq.cpu[1].online = 1;
    s.cpufreq.cpu[1].state = MONITOR_CPUFREQ_STATE_OK;
    s.cpufreq.cpu[1].cur_khz = 1800000u; s.cpufreq.cpu[1].base_khz = 2400000u; s.cpufreq.cpu[1].max_khz = 4200000u;

    s.cpufreq.cpu[2].cpu_id = 2; s.cpufreq.cpu[2].online = 0;
    s.cpufreq.cpu[2].state = MONITOR_CPUFREQ_STATE_OK;
    s.cpufreq.cpu[2].cur_khz = 5000000u; s.cpufreq.cpu[2].max_khz = 6000000u;

    assert_eq(monitor_model_update(&m, &s), 0);
    assert_true(m.cpufreq_available);
    assert_eq(m.freq_ok_count, 2u);
    assert_eq(m.freq_min_cur_khz, 1800000u);
    assert_eq(m.freq_max_cur_khz, 3842000u);
    assert_eq(m.freq_cap_max_khz, 4200000u);
    assert_eq(m.ncpu_rows, 2u);
    assert_true(m.cpu_rows[0].freq_valid);
    assert_eq(m.cpu_rows[0].freq_khz, 3842000u);
    assert_eq(m.cpu_rows[0].freq_max_khz, 3000000u); /* fallback to base_khz */

    /* Round 2: static_meta only (freq_ok_count == 0, base_khz=3000000, max_khz=0) */
    s.cpufreq.ncpu = 1;
    s.cpufreq.cpu[0].state = MONITOR_CPUFREQ_STATE_STATIC_META;
    s.cpufreq.cpu[0].cur_khz = 0u;
    s.cpufreq.cpu[0].base_khz = 3000000u;
    s.cpufreq.cpu[0].max_khz = 0u;
    assert_eq(monitor_model_update(&m, &s), 0);
    assert_true(m.cpufreq_available);
    assert_eq(m.freq_ok_count, 0u);
    assert_eq(m.freq_min_cur_khz, 0u);
    assert_eq(m.freq_max_cur_khz, 0u);
    assert_eq(m.freq_cap_max_khz, 3000000u);
    assert_false(m.cpu_rows[0].freq_valid);

    /* Round 3: cpufreq error -> must clear all fields (no stale carryover) */
    s.cpufreq_present = false;
    s.cpufreq_error = true;
    assert_eq(monitor_model_update(&m, &s), 0);
    assert_false(m.cpufreq_available);
    assert_eq(m.freq_ok_count, 0u);
    assert_eq(m.freq_min_cur_khz, 0u);
    assert_eq(m.freq_max_cur_khz, 0u);
    assert_eq(m.freq_cap_max_khz, 0u);
    assert_false(m.cpu_rows[0].freq_valid);

    monitor_model_destroy(&m);
}

static void test_cpufreq_fmt_khz_edges(void)
{
    char buf[32];

    assert_eq(monitor_fmt_khz(0u, buf, sizeof(buf)), 0);
    assert_eq(strcmp(buf, "--"), 0);

    assert_eq(monitor_fmt_khz(1u, buf, sizeof(buf)), 0);
    assert_eq(strcmp(buf, "<1 MHz"), 0);

    assert_eq(monitor_fmt_khz(499u, buf, sizeof(buf)), 0);
    assert_eq(strcmp(buf, "<1 MHz"), 0);

    assert_eq(monitor_fmt_khz(500u, buf, sizeof(buf)), 0);
    assert_eq(strcmp(buf, "1 MHz"), 0);

    assert_eq(monitor_fmt_khz(999499u, buf, sizeof(buf)), 0);
    assert_eq(strcmp(buf, "999 MHz"), 0);

    assert_eq(monitor_fmt_khz(999500u, buf, sizeof(buf)), 0);
    assert_eq(strcmp(buf, "1.00 GHz"), 0);

    assert_eq(monitor_fmt_khz(999600u, buf, sizeof(buf)), 0);
    assert_eq(strcmp(buf, "1.00 GHz"), 0);

    assert_eq(monitor_fmt_khz(1000000u, buf, sizeof(buf)), 0);
    assert_eq(strcmp(buf, "1.00 GHz"), 0);

    assert_eq(monitor_fmt_khz(UINT32_MAX - 5000u, buf, sizeof(buf)), 0);
    assert_eq(strcmp(buf, "4294.96 GHz"), 0);

    assert_eq(monitor_fmt_khz(UINT32_MAX, buf, sizeof(buf)), 0);
    assert_eq(strcmp(buf, "4294.97 GHz"), 0);

    /* Small-buffer truncation returns -EOVERFLOW and clears out */
    char tiny[6];
    tiny[0] = 'X';
    assert_eq(monitor_fmt_khz(3842000u, tiny, sizeof(tiny)), -EOVERFLOW);
    assert_eq(tiny[0], '\0');
    assert_eq(monitor_fmt_khz(1000u, NULL, 16u), -EINVAL);
    assert_eq(monitor_fmt_khz(1000u, tiny, 0u), -EINVAL);
}

static void test_cpufreq_render_output(void)
{
    struct monitor_model m;
    monitor_model_init(&m);
    m.ncpu_rows = 1;
    m.cpu_rows[0].cpu_id = 0;
    m.cpu_rows[0].online = true;
    m.cpu_rows[0].freq_valid = true;
    m.cpu_rows[0].freq_khz = 3842000u;

    /* Single frequency */
    m.cpufreq_available = true;
    m.freq_ok_count = 1;
    m.freq_min_cur_khz = 3842000u;
    m.freq_max_cur_khz = 3842000u;
    cap_reset();
    assert_eq(monitor_render(stdout, &m, 24, 0), 0);
    assert_not_null(strstr(cap(), "Freq: 3.84 GHz"));
    assert_not_null(strstr(cap(), "3.84 GHz"));

    /* Range */
    m.freq_ok_count = 2;
    m.freq_min_cur_khz = 1800000u;
    m.freq_max_cur_khz = 3842000u;
    cap_reset();
    assert_eq(monitor_render(stdout, &m, 24, 0), 0);
    assert_not_null(strstr(cap(), "Freq: 1.80-3.84 GHz"));

    /* Cap only (static_meta) */
    m.freq_ok_count = 0;
    m.freq_min_cur_khz = 0;
    m.freq_max_cur_khz = 0;
    m.freq_cap_max_khz = 2600000u;
    cap_reset();
    assert_eq(monitor_render(stdout, &m, 24, 0), 0);
    assert_not_null(strstr(cap(), "Freq: -- (cap 2.60 GHz)"));

    /* Unavailable */
    m.cpufreq_available = false;
    m.freq_cap_max_khz = 0;
    cap_reset();
    assert_eq(monitor_render(stdout, &m, 24, 0), 0);
    assert_not_null(strstr(cap(), "Freq: --"));
}

/* ── Per-group setup hooks for shuffle isolation ─────────────────── */

static void setup_collect(void)
{
    collect_fixture_reset(0);
}

static void setup_model(void)
{
    model_malloc_balance = 0;
    model_malloc_fail_after = -1;
}

static void setup_render(void)
{
    model_malloc_balance = 0;
    model_malloc_fail_after = -1;
    render_fixture_reset();
}

HOST_CASE(HOSTTEST_SUITE_ID, test_stat_parse, setup_collect, test_stat_parse, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_meminfo_parse, setup_collect, test_meminfo_parse, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_status_parse_and_name_decode, setup_collect, test_status_parse_and_name_decode, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_thermal_parse, setup_collect, test_thermal_parse, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_collect_scan_and_fd_discipline, setup_collect, test_collect_scan_and_fd_discipline, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_collect_dedup_enoent_invalid_drop, setup_collect, test_collect_dedup_enoent_invalid_drop, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_collect_overlong_and_metric_isolation, setup_collect, test_collect_overlong_and_metric_isolation, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_collect_oom_rolls_back_round, setup_collect, test_collect_oom_rolls_back_round, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_collect_short_reads, setup_collect, test_collect_short_reads, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_collect_read_cap_boundaries, setup_collect, test_collect_read_cap_boundaries, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_collect_zero_tick_hz, setup_collect, test_collect_zero_tick_hz, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_collect_null_and_pid_validation, setup_collect, test_collect_null_and_pid_validation, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_collect_opendir_failure_distinguishable, setup_collect, test_collect_opendir_failure_distinguishable, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_sample_init_on_garbage_memory, setup_collect, test_sample_init_on_garbage_memory, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_status_vmrss_parse, setup_collect, test_status_vmrss_parse, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_parse_stat_16_and_64_cpus, setup_collect, test_parse_stat_16_and_64_cpus, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_dual_core_deltas, setup_model, test_dual_core_deltas, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_rounding, setup_model, test_rounding, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_invalid_cases_rebuild_baseline, setup_model, test_invalid_cases_rebuild_baseline, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_epoch_change_and_tick_hz, setup_model, test_epoch_change_and_tick_hz, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_process_history, setup_model, test_process_history, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_procs_scan_not_run_keeps_rows, setup_model, test_procs_scan_not_run_keeps_rows, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_process_clamp_and_raw, setup_model, test_process_clamp_and_raw, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_sorting, setup_model, test_sorting, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_near_uint64_max, setup_model, test_near_uint64_max, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_forces_128_bit_intermediates, setup_model, test_forces_128_bit_intermediates, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_history_ring, setup_model, test_history_ring, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_oom_preserves_baseline, setup_model, test_oom_preserves_baseline, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_first_alloc_oom_history, setup_model, test_first_alloc_oom_history, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_second_alloc_oom_history, setup_model, test_second_alloc_oom_history, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_api_contract, setup_model, test_api_contract, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_offline_cpu_skipped, setup_model, test_offline_cpu_skipped, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_model_init_on_garbage_memory, setup_model, test_model_init_on_garbage_memory, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_model_reset, setup_model, test_model_reset, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_process_rss_propagation, setup_model, test_process_rss_propagation, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_model_64_cpu_delta, setup_model, test_model_64_cpu_delta, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_percent_and_invalid, setup_render, test_percent_and_invalid, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_pmm_label, setup_render, test_pmm_label, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_thermal_source_labels, setup_render, test_thermal_source_labels, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_thermal_stale_and_unsupported, setup_render, test_thermal_stale_and_unsupported, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_proc_name_escaped_plain, setup_render, test_proc_name_escaped_plain, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_narrow_truncation_keeps_ansi, setup_render, test_narrow_truncation_keeps_ansi, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_output_writes_whole_lines, setup_render, test_output_writes_whole_lines, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_longest_line_stays_one_write, setup_render, test_longest_line_stays_one_write, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_first_round_all_dashes, setup_render, test_first_round_all_dashes, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_offline_cpu_not_rendered, setup_render, test_offline_cpu_not_rendered, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_unknown_argument, setup_render, test_unknown_argument, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_samples_mode_plain_finite, setup_render, test_samples_mode_plain_finite, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_stdin_eof_exits, setup_render, test_stdin_eof_exits, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_q_restores_terminal, setup_render, test_q_restores_terminal, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_sigint_restores_terminal, setup_render, test_sigint_restores_terminal, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_sigterm_restores_terminal, setup_render, test_sigterm_restores_terminal, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_init_failure_after_terminal_setup, setup_render, test_init_failure_after_terminal_setup, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_tcgetattr_failure_no_restore, setup_render, test_tcgetattr_failure_no_restore, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_three_second_delay_one_catchup, setup_render, test_three_second_delay_one_catchup, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_process_rss_column_and_overflow, setup_render, test_process_rss_column_and_overflow, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_shorter_proc_list_erases_below, setup_render, test_shorter_proc_list_erases_below, NULL);

HOST_CASE(HOSTTEST_SUITE_ID, test_cpufreq_parse_and_collect, setup_collect, test_cpufreq_parse_and_collect, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_cpufreq_model_aggregation, setup_model, test_cpufreq_model_aggregation, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_cpufreq_fmt_khz_edges, setup_render, test_cpufreq_fmt_khz_edges, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_cpufreq_render_output, setup_render, test_cpufreq_render_output, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
