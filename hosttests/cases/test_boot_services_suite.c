/* @os01-test
 * id: test_boot_services_suite
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: nightly
 * link: boot-services-suite
 * framework: none
 * scenarios: [boot.services.late_host, boot.services.services_host, boot.services.mechanisms_host, boot.services.sequence_host]
 */
/*
 * hosttests/cases/test_boot_services_suite.c — Aggregated BOOT-5 Task 3
 * boot-services host test suite (late + services + mechanisms + sequence).
 *
 * Aggregates:
 *   - test_boot_services_late.c       (3 cases, 24 static asserts)
 *   - test_boot_services_services.c   (3 cases,  5 static asserts)
 *   - test_boot_services_mechanisms.c (2 cases, 20 static asserts)
 *   - test_boot_services_sequence.c   (5 cases, 60 static asserts)
 */

#include "test_framework.h"
#include <init/userspace.h>
#include <init/services.h>
#include <selftest/boot_late.h>
#include <selftest/ktest.h>
#include <sched/task.h>
#include <sched/boot.h>
#include <memory/memory.h>
#include <memory/pmm.h>
#include <percpu/percpu.h>
#include <core/boot_failure.h>
#include <arch/boot.h>
#include <arch/x86_64/tss.h>
#include <errno.h>
#include <setjmp.h>
#include <string.h>
#include "../mock/boot_services_mechanisms_runtime.h"
#include "../mock/test_cpu_capacity.h"

#define HOSTTEST_SUITE_ID "hosttests"

/* ── Shared globals & logging stubs ────────────────────────────────── */
int g_log_level = 0;
static int log_warn_calls = 0;

void _log_warn_impl(const char *f, ...)
{
    (void)f;
    log_warn_calls++;
}
void _log_info_impl(const char *f, ...) { (void)f; }
void _log_err_impl(const char *f, ...) { (void)f; }
void _log_debug_impl(const char *f, ...) { (void)f; }
void serial_printk(const char *f, ...) { (void)f; }
void printk(const char *f, ...) { (void)f; }

union task_union init_task_union;
mm_t init_mm;
struct Physical_Memory_Manager PMMngr = {
    .start_code = 0x100000,
    .end_code = 0x200000,
    .end_data = 0x300000,
    .end_rodata = 0x400000,
    .start_brk = 0x500000,
};
char _data = 0;
char _rodata = 0;
uint64_t _stack_start = 0x600000;

static percpu_t mock_percpu_data[TEST_MAX_CPUS];
percpu_t *percpu_data = mock_percpu_data;
task_t *host_test_current = &init_task_union.task;
static unsigned mock_cpu = 0;
void *arch_this_cpu_ptr(void) { return &percpu_data[mock_cpu]; }

/* ═══════════════════════════════════════════════════════════════════════
 * Group 1: test_boot_services_late (3 cases, 24 static asserts)
 * ═══════════════════════════════════════════════════════════════════════ */

uint32_t num_cpus = 1;

#define MAX_LATE_TRACE 32
static char late_trace[MAX_LATE_TRACE][32];
static int late_trace_count = 0;

static void record_late_trace(const char *name)
{
    if (late_trace_count < MAX_LATE_TRACE) {
        snprintf(late_trace[late_trace_count++], 32, "%s", name);
    }
}

static int probe_create_calls = 0;
void sched_boot_probe_create(void)
{
    probe_create_calls++;
}

int test_kernel_mutex(void) { record_late_trace("kernel_mutex"); return 0; }
int test_kthread_self_reap(void) { record_late_trace("kthread_self_reap"); return 0; }
int test_sched_boot_probe(void) { record_late_trace("sched_boot_probe"); return 0; }
int test_init_pid(void) { record_late_trace("init_pid"); return 0; }
int test_fd_refcount(void) { record_late_trace("fd_refcount"); return 0; }
int test_bcache_smp_coherence(void) { record_late_trace("bcache_smp_coherence"); return 0; }
int test_sched_accounting(void) { record_late_trace("sched_accounting"); return 0; }
int test_pgrp_signal(void) { record_late_trace("pgrp_signal"); return 0; }
int test_tty_vintr(void) { record_late_trace("tty_vintr"); return 0; }
int test_x86_intr(void) { record_late_trace("x86_intr"); return 0; }
int test_x86_fork_rollback(void) { record_late_trace("x86_fork_rollback"); return 0; }
int test_exec_retire(void) { record_late_trace("exec_retire"); return 0; }
int test_x86_fork_truncate(void) { record_late_trace("x86_fork_truncate"); return 0; }
int test_sched_scan_wake(void) { record_late_trace("sched_scan_wake"); return 0; }
int test_dynamic_smp_last_cpu(void)
{
    record_late_trace("dynamic_smp_last_cpu");
    return 0;
}

static const struct ktest_case mock_late_cases[] = {
    { .suite = "sync",  .id = "kernel_mutex",         .fn = test_kernel_mutex,         .phase = KTEST_PHASE_POST_SMP, .flags = KTEST_FLAG_NONE },
    { .suite = "sched", .id = "kthread_self_reap",    .fn = test_kthread_self_reap,    .phase = KTEST_PHASE_POST_SMP, .flags = KTEST_FLAG_NONE },
    { .suite = "sched", .id = "sched_boot_probe",     .fn = test_sched_boot_probe,     .phase = KTEST_PHASE_POST_SMP, .flags = KTEST_FLAG_NONE },
    { .suite = "proc",  .id = "init_pid",             .fn = test_init_pid,             .phase = KTEST_PHASE_POST_SMP, .flags = KTEST_FLAG_NONE },
    { .suite = "fs",    .id = "fd_refcount",          .fn = test_fd_refcount,          .phase = KTEST_PHASE_POST_SMP, .flags = KTEST_FLAG_NONE },
    { .suite = "fs",    .id = "bcache_smp_coherence", .fn = test_bcache_smp_coherence, .phase = KTEST_PHASE_POST_SMP, .flags = KTEST_FLAG_NONE },
    { .suite = "sched", .id = "sched_accounting",     .fn = test_sched_accounting,     .phase = KTEST_PHASE_POST_SMP, .flags = KTEST_FLAG_NONE },
    { .suite = "proc",  .id = "pgrp_signal",          .fn = test_pgrp_signal,          .phase = KTEST_PHASE_POST_SMP, .flags = KTEST_FLAG_NONE },
    { .suite = "tty",   .id = "tty_vintr",            .fn = test_tty_vintr,            .phase = KTEST_PHASE_POST_SMP, .flags = KTEST_FLAG_NONE },
    { .suite = "arch",  .id = "x86_intr",             .fn = test_x86_intr,             .phase = KTEST_PHASE_POST_SMP, .flags = KTEST_FLAG_X86_ONLY },
    { .suite = "proc",  .id = "x86_fork_rollback",    .fn = test_x86_fork_rollback,    .phase = KTEST_PHASE_POST_SMP, .flags = KTEST_FLAG_X86_ONLY },
    { .suite = "proc",  .id = "exec_retire",          .fn = test_exec_retire,          .phase = KTEST_PHASE_POST_SMP, .flags = KTEST_FLAG_X86_ONLY },
    { .suite = "proc",  .id = "x86_fork_truncate",    .fn = test_x86_fork_truncate,    .phase = KTEST_PHASE_POST_SMP, .flags = KTEST_FLAG_X86_ONLY | KTEST_FLAG_MIN_2CPU },
    { .suite = "sched", .id = "sched_scan_wake",      .fn = test_sched_scan_wake,      .phase = KTEST_PHASE_POST_SMP, .flags = KTEST_FLAG_X86_ONLY | KTEST_FLAG_MIN_2CPU },
    { .suite = "sched", .id = "dynamic_smp_last_cpu", .fn = test_dynamic_smp_last_cpu, .phase = KTEST_PHASE_POST_SMP, .flags = KTEST_FLAG_X86_ONLY | KTEST_FLAG_GT_8CPU },
    { .suite = "arch",  .id = "late_hook_only",       .fn = NULL,                      .phase = KTEST_PHASE_POST_SMP, .flags = KTEST_FLAG_LATE_HOOK },
};

int ktest_collect_phase(enum ktest_phase phase,
                        const struct ktest_case **out, int max_out)
{
    int n = 0;
    size_t total = sizeof(mock_late_cases) / sizeof(mock_late_cases[0]);
    for (size_t i = 0; i < total; i++) {
        const struct ktest_case *tc = &mock_late_cases[i];
        if (tc->phase != phase)
            continue;
        if ((tc->flags & KTEST_FLAG_MIN_2CPU) && num_cpus < 2U)
            continue;
        if ((tc->flags & KTEST_FLAG_GT_8CPU) && num_cpus <= 8U)
            continue;
        if (n < max_out)
            out[n++] = tc;
    }
    return n;
}

static int end_run_calls = 0;
void selftest_record_late(const char *name, int result)
{
    (void)name; (void)result;
}
void selftest_end_run(void)
{
    end_run_calls++;
    record_late_trace("END");
}

static void setup_late(void)
{
    probe_create_calls = 0;
    late_trace_count = 0;
    end_run_calls = 0;
    num_cpus = 1;
}

static void test_creation_probe(void)
{
    probe_create_calls = 0;
    selftest_boot_creation_probe();
    assert_eq(1, probe_create_calls);
}

static void test_run_late_sequence(void)
{
    late_trace_count = 0;
    end_run_calls = 0;
    num_cpus = 1;

    selftest_boot_run_late();

    assert_eq(1, end_run_calls);
    assert_eq(13, late_trace_count);
    assert_str_eq("kernel_mutex", late_trace[0]);
    assert_str_eq("kthread_self_reap", late_trace[1]);
    assert_str_eq("sched_boot_probe", late_trace[2]);
    assert_str_eq("init_pid", late_trace[3]);
    assert_str_eq("fd_refcount", late_trace[4]);
    assert_str_eq("bcache_smp_coherence", late_trace[5]);
    assert_str_eq("sched_accounting", late_trace[6]);
    assert_str_eq("pgrp_signal", late_trace[7]);
    assert_str_eq("tty_vintr", late_trace[8]);
    assert_str_eq("x86_intr", late_trace[9]);
    assert_str_eq("x86_fork_rollback", late_trace[10]);
    assert_str_eq("exec_retire", late_trace[11]);
    assert_str_eq("END", late_trace[12]);
}

static void test_run_late_high_core_sequence(void)
{
    late_trace_count = 0;
    end_run_calls = 0;
    num_cpus = 16;

    selftest_boot_run_late();

    assert_eq(1, end_run_calls);
    assert_eq(16, late_trace_count);
    assert_str_eq("x86_intr", late_trace[9]);
    assert_str_eq("x86_fork_rollback", late_trace[10]);
    assert_str_eq("exec_retire", late_trace[11]);
    assert_str_eq("x86_fork_truncate", late_trace[12]);
    assert_str_eq("sched_scan_wake", late_trace[13]);
    assert_str_eq("dynamic_smp_last_cpu", late_trace[14]);
    assert_str_eq("END", late_trace[15]);
    num_cpus = 1;
}

HOST_CASE(HOSTTEST_SUITE_ID, late_creation_probe, setup_late, test_creation_probe, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, late_run_sequence, setup_late, test_run_late_sequence, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, late_run_high_core_sequence, setup_late, test_run_late_high_core_sequence, NULL);

/* ═══════════════════════════════════════════════════════════════════════
 * Group 2: test_boot_services_services (3 cases, 5 static asserts)
 * ═══════════════════════════════════════════════════════════════════════ */

static int net_lwip_init_calls = 0;
static int arch_thermal_start_worker_calls = 0;
static int mock_thermal_ret = 0;

void net_lwip_init(void)
{
    net_lwip_init_calls++;
}

int arch_thermal_start_worker(void)
{
    arch_thermal_start_worker_calls++;
    return mock_thermal_ret;
}

static void setup_services(void)
{
    g_log_level = 7;
    net_lwip_init_calls = 0;
    arch_thermal_start_worker_calls = 0;
    mock_thermal_ret = 0;
    log_warn_calls = 0;
}

static void test_services_prepare(void)
{
    net_lwip_init_calls = 0;
    boot_services_prepare();
    assert_eq(1, net_lwip_init_calls);
}

static void test_services_start_success(void)
{
    arch_thermal_start_worker_calls = 0;
    log_warn_calls = 0;
    mock_thermal_ret = 0;

    boot_services_start();
    assert_eq(1, arch_thermal_start_worker_calls);
    assert_eq(0, log_warn_calls);
}

static void test_services_start_failure_warns(void)
{
    arch_thermal_start_worker_calls = 0;
    log_warn_calls = 0;
    mock_thermal_ret = -EIO;

    boot_services_start();
    assert_eq(1, arch_thermal_start_worker_calls);
    assert_eq(1, log_warn_calls);
}

HOST_CASE(HOSTTEST_SUITE_ID, services_prepare, setup_services, test_services_prepare, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, services_start_success, setup_services, test_services_start_success, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, services_start_failure_warns, setup_services, test_services_start_failure_warns, NULL);

/* ═══════════════════════════════════════════════════════════════════════
 * Group 3: test_boot_services_mechanisms (2 cases, 20 static asserts)
 * ═══════════════════════════════════════════════════════════════════════ */

extern void arch_sched_boot_prepare(void);
extern void arch_sched_boot_idle(void) __attribute__((noreturn));
extern struct tss_struct init_tss;
extern thread_t init_thread;

uint32_t TSS64_Table[128];

set_tss64_record_t g_set_tss64_rec;
int g_arch_cpu_halt_calls = 0;
int g_schedule_calls = 0;
int g_arch_local_irq_enable_calls = 0;
bool g_irq_enabled = true;
jmp_buf g_mechanisms_exit_jmp;

void mock_set_tss64(void *Table, unsigned long rsp0, unsigned long rsp1, unsigned long rsp2,
                    unsigned long ist1, unsigned long ist2, unsigned long ist3,
                    unsigned long ist4, unsigned long ist5, unsigned long ist6, unsigned long ist7)
{
    g_set_tss64_rec.call_count++;
    g_set_tss64_rec.table = (uint32_t *)Table;
    g_set_tss64_rec.rsp0 = rsp0;
    g_set_tss64_rec.rsp1 = rsp1;
    g_set_tss64_rec.rsp2 = rsp2;
    g_set_tss64_rec.ist1 = ist1;
    g_set_tss64_rec.ist2 = ist2;
    g_set_tss64_rec.ist3 = ist3;
    g_set_tss64_rec.ist4 = ist4;
    g_set_tss64_rec.ist5 = ist5;
    g_set_tss64_rec.ist6 = ist6;
    g_set_tss64_rec.ist7 = ist7;
}

void arch_cpu_halt(void)
{
    g_arch_cpu_halt_calls++;
    if (g_arch_cpu_halt_calls == 1) {
        assert_eq(0, g_schedule_calls);
        percpu_data[mock_cpu].need_resched = 1;
        g_irq_enabled = false;
    } else if (g_arch_cpu_halt_calls == 2) {
        assert_eq(1, g_schedule_calls);
        assert_true(g_irq_enabled);
        longjmp(g_mechanisms_exit_jmp, 1);
    }
}

void schedule(void)
{
    g_schedule_calls++;
    percpu_data[mock_cpu].need_resched = 0;
    g_irq_enabled = false;
}

void arch_local_irq_enable(void)
{
    g_arch_local_irq_enable_calls++;
    g_irq_enabled = true;
}

void idle_resume(void) {}

__attribute__((noreturn)) void sched_idle_loop(void)
{
    percpu_t *cpu = this_cpu();

    while (1) {
        arch_cpu_halt();
        if (__atomic_load_n(&cpu->need_resched, __ATOMIC_ACQUIRE)) {
            schedule();
            arch_local_irq_enable();
        }
    }
}

static void setup_mechanisms(void)
{
    memset(&g_set_tss64_rec, 0, sizeof(g_set_tss64_rec));
    memset(&init_tss, 0, sizeof(init_tss));
    memset(mock_percpu_data, 0, sizeof(mock_percpu_data));
    percpu_data = mock_percpu_data;
    mock_cpu = 0;
    g_arch_cpu_halt_calls = 0;
    g_schedule_calls = 0;
    g_arch_local_irq_enable_calls = 0;
    g_irq_enabled = true;
}

static void test_arch_sched_boot_prepare(void)
{
    memset(&g_set_tss64_rec, 0, sizeof(g_set_tss64_rec));
    memset(&init_tss, 0, sizeof(init_tss));
    init_thread.rsp0 = 0x9000;
    init_tss.rsp1 = 0x1111;
    init_tss.rsp2 = 0x2222;
    init_tss.ist1 = 0x1001;
    init_tss.ist2 = 0x1002;
    init_tss.ist3 = 0x1003;
    init_tss.ist4 = 0x1004;
    init_tss.ist5 = 0x1005;
    init_tss.ist6 = 0x1006;
    init_tss.ist7 = 0x1007;

    arch_sched_boot_prepare();

    assert_eq(1, g_set_tss64_rec.call_count);
    assert_true(g_set_tss64_rec.table == TSS64_Table);
    assert_eq(0x9000, g_set_tss64_rec.rsp0);
    assert_eq(0x1111, g_set_tss64_rec.rsp1);
    assert_eq(0x2222, g_set_tss64_rec.rsp2);
    assert_eq(0x1001, g_set_tss64_rec.ist1);
    assert_eq(0x1002, g_set_tss64_rec.ist2);
    assert_eq(0x1003, g_set_tss64_rec.ist3);
    assert_eq(0x1004, g_set_tss64_rec.ist4);
    assert_eq(0x1005, g_set_tss64_rec.ist5);
    assert_eq(0x1006, g_set_tss64_rec.ist6);
    assert_eq(0x1007, g_set_tss64_rec.ist7);
    assert_eq(0x9000, init_tss.rsp0);
}

static void test_arch_sched_boot_idle(void)
{
    g_arch_cpu_halt_calls = 0;
    g_schedule_calls = 0;
    g_arch_local_irq_enable_calls = 0;
    g_irq_enabled = true;
    percpu_data[mock_cpu].need_resched = 0;

    if (setjmp(g_mechanisms_exit_jmp) == 0) {
        arch_sched_boot_idle();
    }

    assert_eq(2, g_arch_cpu_halt_calls);
    assert_eq(1, g_schedule_calls);
    assert_eq(1, g_arch_local_irq_enable_calls);
    assert_true(g_irq_enabled);
}

HOST_CASE(HOSTTEST_SUITE_ID, mechanisms_arch_sched_boot_prepare, setup_mechanisms, test_arch_sched_boot_prepare, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, mechanisms_arch_sched_boot_idle, setup_mechanisms, test_arch_sched_boot_idle, NULL);

/* ═══════════════════════════════════════════════════════════════════════
 * Group 4: test_boot_services_sequence (5 cases, 60 static asserts)
 * Uses seq_* renamed callouts compiled into boot5_userspace_production.o.
 * ═══════════════════════════════════════════════════════════════════════ */

#define MAX_SEQ_TRACE 32
static char seq_trace[MAX_SEQ_TRACE][32];
static int seq_trace_count = 0;

static void record_seq(const char *name)
{
    if (seq_trace_count < MAX_SEQ_TRACE) {
        snprintf(seq_trace[seq_trace_count++], 32, "%s", name);
    }
}

static int find_seq(const char *name)
{
    for (int i = 0; i < seq_trace_count; i++) {
        if (strcmp(seq_trace[i], name) == 0)
            return i;
    }
    return -1;
}

static jmp_buf g_seq_jmp;
static char last_fail_stage[32];
static char last_fail_comp[32];
static int64_t last_fail_rc = 0;

void boot_failure_stop(const char *stage, const char *comp, int64_t rc, int phase, int cpu)
{
    (void)phase; (void)cpu;
    snprintf(last_fail_stage, sizeof(last_fail_stage), "%s", stage ? stage : "");
    snprintf(last_fail_comp, sizeof(last_fail_comp), "%s", comp ? comp : "");
    last_fail_rc = rc;
    record_seq("boot_failure_stop");
    longjmp(g_seq_jmp, 1);
}

static int mock_stdio_rc = 0;
static int64_t mock_spawn_rc = 1;
static int mock_reg_rc = 0;
static bool net_saw_window_open = false;
static bool net_saw_scheduler_ok = false;
static bool thermal_saw_window_closed = false;
static bool thermal_saw_scheduler_ok = false;

void sched_boot_creation_begin(void) { record_seq("creation_begin"); }
bool sched_boot_creation_open(void) { return true; }
void futex_init(void) { record_seq("futex"); }
void console_init(void) { record_seq("console"); }
void seq_arch_sched_boot_prepare(void) { record_seq("archprepare"); }
void sched_boot_publish_idle(void) { record_seq("publishidle"); }

int sched_boot_prepare_stdio(task_t *t, const char **failed_comp)
{
    (void)t;
    record_seq("stdio");
    if (mock_stdio_rc != 0) {
        *failed_comp = "dev_tty";
        return mock_stdio_rc;
    }
    return 0;
}
void boot3_test_sentinel(const char *name) { (void)name; }
void vfs_end_bootstrap(void) { record_seq("end"); }

void boot3_test_spawn_enter(void) {}
void boot5_test_arm(void) {}
void boot5_test_after_init(void) {}
const char *boot3_test_init_path(void) { return "/bin/init"; }
int64_t spawn_user_task(const char *path, const char *const *argv)
{
    (void)path; (void)argv;
    record_seq("spawn");
    return mock_spawn_rc;
}
int sched_boot_register_user_init(int64_t pid)
{
    (void)pid;
    record_seq("reginit");
    return mock_reg_rc;
}
void boot3_test_spawn_leave(void) {}

void seq_selftest_boot_creation_probe(void) { record_seq("probe"); }

void seq_boot_services_prepare(void)
{
    record_seq("net");
    net_saw_window_open = sched_boot_creation_open();
    net_saw_scheduler_ok = percpu_data[0].scheduler_ok;
}

void sched_boot_start(void)
{
    record_seq("schedstart");
    percpu_data[0].scheduler_ok = 1;
}

void seq_boot_services_start(void)
{
    record_seq("thermal");
    thermal_saw_window_closed = true;
    thermal_saw_scheduler_ok = percpu_data[0].scheduler_ok;
}

void seq_selftest_boot_run_late(void) { record_seq("late"); }

void seq_arch_sched_boot_idle(void)
{
    record_seq("archidle");
    longjmp(g_seq_jmp, 2);
}

static void reset_sequence_state(void)
{
    g_log_level = 0;
    seq_trace_count = 0;
    mock_stdio_rc = 0;
    mock_spawn_rc = 1;
    mock_reg_rc = 0;
    net_saw_window_open = false;
    net_saw_scheduler_ok = false;
    thermal_saw_window_closed = false;
    thermal_saw_scheduler_ok = false;
    memset(last_fail_stage, 0, sizeof(last_fail_stage));
    memset(last_fail_comp, 0, sizeof(last_fail_comp));
    last_fail_rc = 0;
    memset(mock_percpu_data, 0, sizeof(mock_percpu_data));
    percpu_data = mock_percpu_data;
    memset(&init_task_union, 0, sizeof(init_task_union));
    memset(&init_mm, 0, sizeof(init_mm));
}

static void test_normal_sequence(void)
{
    reset_sequence_state();

    int val = setjmp(g_seq_jmp);
    if (val == 0) {
        kernel_start_userspace();
    }

    assert_eq(2, val);

    int idx_begin = find_seq("creation_begin");
    int idx_futex = find_seq("futex");
    int idx_console = find_seq("console");
    int idx_archprep = find_seq("archprepare");
    int idx_pubidle = find_seq("publishidle");
    int idx_stdio = find_seq("stdio");
    int idx_end = find_seq("end");
    int idx_spawn = find_seq("spawn");
    int idx_reginit = find_seq("reginit");
    int idx_probe = find_seq("probe");
    int idx_net = find_seq("net");
    int idx_schedstart = find_seq("schedstart");
    int idx_thermal = find_seq("thermal");
    int idx_late = find_seq("late");
    int idx_idle = find_seq("archidle");

    assert_true(idx_begin >= 0);
    assert_true(idx_futex > idx_begin);
    assert_true(idx_console > idx_futex);
    assert_true(idx_archprep > idx_console);
    assert_true(idx_pubidle > idx_archprep);
    assert_true(idx_stdio > idx_pubidle);
    assert_true(idx_end > idx_stdio);
    assert_true(idx_spawn > idx_end);
    assert_true(idx_reginit > idx_spawn);
    assert_true(idx_probe > idx_reginit);
    assert_true(idx_net > idx_probe);
    assert_true(idx_schedstart > idx_net);
    assert_true(idx_thermal > idx_schedstart);
    assert_true(idx_late > idx_thermal);
    assert_true(idx_idle > idx_late);

    assert_true(net_saw_window_open);
    assert_false(net_saw_scheduler_ok);
    assert_true(thermal_saw_window_closed);
    assert_true(thermal_saw_scheduler_ok);

    assert_eq(PMMngr.start_code, init_mm.start_code);
    assert_eq(PMMngr.end_code, init_mm.end_code);
    assert_eq((uint64_t)&_data, init_mm.start_data);
    assert_eq(PMMngr.end_data, init_mm.end_data);
    assert_eq((uint64_t)&_rodata, init_mm.start_rodata);
    assert_eq(PMMngr.end_rodata, init_mm.end_rodata);
    assert_eq(PMMngr.start_brk, init_mm.end_brk);
    assert_eq(0x600000, init_mm.start_stack);
}

static void test_stdio_failure_stops(void)
{
    reset_sequence_state();
    mock_stdio_rc = -5;

    int val = setjmp(g_seq_jmp);
    if (val == 0) {
        kernel_start_userspace();
    }

    assert_eq(1, val);
    assert_str_eq("stdio", last_fail_stage);
    assert_str_eq("dev_tty", last_fail_comp);
    assert_eq(-5, last_fail_rc);

    assert_true(find_seq("stdio") >= 0);
    assert_eq(-1, find_seq("end"));
    assert_eq(-1, find_seq("spawn"));
}

static void test_spawn_failure_negative_stops(void)
{
    reset_sequence_state();
    mock_spawn_rc = -11;

    int val = setjmp(g_seq_jmp);
    if (val == 0) {
        kernel_start_userspace();
    }

    assert_eq(1, val);
    assert_str_eq("init", last_fail_stage);
    assert_str_eq("/bin/init", last_fail_comp);
    assert_eq(-11, last_fail_rc);

    assert_true(find_seq("end") >= 0);
    assert_true(find_seq("spawn") >= 0);
    assert_eq(-1, find_seq("probe"));
    assert_eq(-1, find_seq("net"));
    assert_eq(-1, find_seq("schedstart"));
}

static void test_spawn_failure_positive_stops(void)
{
    reset_sequence_state();
    mock_spawn_rc = 2;

    int val = setjmp(g_seq_jmp);
    if (val == 0) {
        kernel_start_userspace();
    }

    assert_eq(1, val);
    assert_str_eq("init", last_fail_stage);
    assert_str_eq("/bin/init", last_fail_comp);
    assert_eq(2, last_fail_rc);

    assert_true(find_seq("spawn") >= 0);
    assert_eq(-1, find_seq("probe"));
    assert_eq(-1, find_seq("net"));
}

static void test_register_init_failure_stops(void)
{
    reset_sequence_state();
    mock_spawn_rc = 1;
    mock_reg_rc = -22;

    int val = setjmp(g_seq_jmp);
    if (val == 0) {
        kernel_start_userspace();
    }

    assert_eq(1, val);
    assert_str_eq("init", last_fail_stage);
    assert_str_eq("/bin/init", last_fail_comp);
    assert_eq(-22, last_fail_rc);

    assert_true(find_seq("spawn") >= 0);
    assert_true(find_seq("reginit") >= find_seq("spawn"));
    assert_eq(-1, find_seq("probe"));
    assert_eq(-1, find_seq("net"));
    assert_eq(-1, find_seq("schedstart"));
}

HOST_CASE(HOSTTEST_SUITE_ID, sequence_normal, reset_sequence_state, test_normal_sequence, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, sequence_stdio_failure_stops, reset_sequence_state, test_stdio_failure_stops, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, sequence_spawn_failure_negative_stops, reset_sequence_state, test_spawn_failure_negative_stops, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, sequence_spawn_failure_positive_stops, reset_sequence_state, test_spawn_failure_positive_stops, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, sequence_register_init_failure_stops, reset_sequence_state, test_register_init_failure_stops, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
