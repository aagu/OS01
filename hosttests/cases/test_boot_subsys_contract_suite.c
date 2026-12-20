/* @os01-test
 * id: test_boot_subsys_contract_suite
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: nightly
 * link: boot-subsys-contract-suite
 * framework: none
 * scenarios: [boot.failure.subsys_host, boot.contract.subsys_host, boot.contract.cpu_prepare_host]
 */
/*
 * hosttests/cases/test_boot_subsys_contract_suite.c — Aggregated BOOT-3/BOOT-4
 * subsystem failure policy and stage contract host test suite.
 *
 * Aggregates:
 *   - test_boot_failure_subsys.c        ( 8 cases, 75 static asserts)
 *   - test_boot_contract_subsys.c       (17 cases, 113 static asserts)
 *   - test_boot_contract_cpu_prepare.c  ( 9 cases, 84 static asserts)
 */

#include "test_framework.h"
#include <subsys/subsys.h>
#include <core/boot_failure.h>
#include <percpu/percpu.h>
#include <errno.h>
#include <setjmp.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <stdbool.h>


#ifndef OS01_KERNEL_SRC
#define OS01_KERNEL_SRC "."
#endif

/* Number of CPUs for tests */
uint32_t num_cpus = 4;

/* Global log level for log.h */
int g_log_level = 6;

/* Log capture buffer */
static char log_capture_buf[16384];
static size_t log_capture_len = 0;

static void log_capture_reset(void)
{
    log_capture_buf[0] = '\0';
    log_capture_len = 0;
}

void _log_info_impl(const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    char buf[512];
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    size_t l = strlen(buf);
    if (log_capture_len + l < sizeof(log_capture_buf) - 1) {
        memcpy(log_capture_buf + log_capture_len, buf, l);
        log_capture_len += l;
        log_capture_buf[log_capture_len] = '\0';
    }
}

void _log_warn_impl(const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    char buf[512];
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    size_t l = strlen(buf);
    if (log_capture_len + l < sizeof(log_capture_buf) - 1) {
        memcpy(log_capture_buf + log_capture_len, buf, l);
        log_capture_len += l;
        log_capture_buf[log_capture_len] = '\0';
    }
}

void _log_err_impl(const char *fmt, ...)
{
    (void)fmt;
}

/* Mock boot_failure_stop & warn */
static int stop_calls = 0;
static char last_stop_stage[32];
static char last_stop_component[64];
static int64_t last_stop_rc = 0;
static int last_stop_phase = 0;
static int last_stop_cpu = 0;
static jmp_buf stop_jmp;
static int jump_on_stop = 0;

__attribute__((noreturn))
void boot_failure_stop(const char *stage, const char *component,
                       int64_t rc, int phase, int cpu)
{
    stop_calls++;
    snprintf(last_stop_stage, sizeof(last_stop_stage), "%s", stage ? stage : "unknown");
    snprintf(last_stop_component, sizeof(last_stop_component), "%s", component ? component : "unknown");
    last_stop_rc = rc;
    last_stop_phase = phase;
    last_stop_cpu = cpu;

    if (jump_on_stop) {
        longjmp(stop_jmp, 1);
    }
    abort();
}

static int warn_calls = 0;
static char last_warn_stage[32];
static char last_warn_component[64];
static int64_t last_warn_rc = 0;
static int last_warn_phase = 0;
static int last_warn_cpu = 0;

void boot_failure_warn(const char *stage, const char *component,
                       int64_t rc, int phase, int cpu)
{
    warn_calls++;
    snprintf(last_warn_stage, sizeof(last_warn_stage), "%s", stage ? stage : "unknown");
    snprintf(last_warn_component, sizeof(last_warn_component), "%s", component ? component : "unknown");
    last_warn_rc = rc;
    last_warn_phase = phase;
    last_warn_cpu = cpu;
}


/* ══ Section 1: BOOT-3 boot_failure_subsys ═══════════════════════ */
static void reset_subsys_test(void)
{
    subsys_test_reset();
    stop_calls = 0;
    warn_calls = 0;
    last_stop_stage[0] = '\0';
    last_stop_component[0] = '\0';
    last_stop_rc = 0;
    last_stop_phase = 0;
    last_stop_cpu = 0;
    last_warn_stage[0] = '\0';
    last_warn_component[0] = '\0';
    last_warn_rc = 0;
    last_warn_phase = 0;
    last_warn_cpu = 0;
    jump_on_stop = 0;
    num_cpus = 2;
    g_log_level = 0;
    log_capture_reset();
}

/* Callbacks for testing */
static int init_ok(void) { return 0; }
static int init_fail_eio(void) { return -EIO; }
static int init_fail_enodev(void) { return -ENODEV; }
static int init_legacy_positive(void) { return 5; }

static int sentinel_ran = 0;
static int init_sentinel(void) { sentinel_ran = 1; return 0; }

static void test_required_failure_barrier(void)
{
    reset_subsys_test();
    sentinel_ran = 0;
    jump_on_stop = 1;

    register_subsys("mod_fail", init_fail_eio, SUBSYS_PHASE_3, 0);
    register_subsys("mod_sentinel", init_sentinel, SUBSYS_PHASE_3, 0);

    if (setjmp(stop_jmp) == 0) {
        subsys_init_phase(SUBSYS_PHASE_3);
    }

    assert_eq(1, stop_calls);
    assert_str_eq("subsys", last_stop_stage);
    assert_str_eq("mod_fail", last_stop_component);
    assert_eq(-EIO, last_stop_rc);
    assert_eq(3, last_stop_phase);
    assert_eq(-1, last_stop_cpu);
    /* Sentinel MUST NOT have run */
    assert_eq(0, sentinel_ran);
}

static void test_optional_failure_warn_and_continue(void)
{
    reset_subsys_test();
    sentinel_ran = 0;
    jump_on_stop = 0;

    register_subsys("mod_opt", init_fail_enodev, SUBSYS_PHASE_3, SUBSYS_FLAG_OPTIONAL);
    register_subsys("mod_sentinel", init_sentinel, SUBSYS_PHASE_3, 0);

    subsys_init_phase(SUBSYS_PHASE_3);

    assert_eq(0, stop_calls);
    assert_eq(1, warn_calls);
    assert_str_eq("subsys", last_warn_stage);
    assert_str_eq("mod_opt", last_warn_component);
    assert_eq(-ENODEV, last_warn_rc);
    assert_eq(3, last_warn_phase);
    assert_eq(-1, last_warn_cpu);

    /* Sentinel DID run */
    assert_eq(1, sentinel_ran);
    assert_eq(-1, subsys_status("mod_opt"));
    assert_eq(-ENODEV, subsys_result("mod_opt"));
    assert_eq(1, subsys_status("mod_sentinel"));
    assert_eq(0, subsys_result("mod_sentinel"));
}

/* Percpu callbacks */
static int percpu_fail_on_cpu1(int cpu_id)
{
    if (cpu_id == 1) return -EIO;
    return 0;
}

static int percpu_fail_on_cpu0(int cpu_id)
{
    if (cpu_id == 0) return -EBUSY;
    return 0;
}

static void test_percpu_required_failure(void)
{
    reset_subsys_test();
    jump_on_stop = 1;

    register_subsys_percpu("percpu_req", percpu_fail_on_cpu0, 0);

    if (setjmp(stop_jmp) == 0) {
        subsys_init_percpu();
    }

    assert_eq(1, stop_calls);
    assert_str_eq("percpu", last_stop_stage);
    assert_str_eq("percpu_req", last_stop_component);
    assert_eq(-EBUSY, last_stop_rc);
    assert_eq(-1, last_stop_phase);
    assert_eq(0, last_stop_cpu);
}

static void test_percpu_optional_failure(void)
{
    reset_subsys_test();
    jump_on_stop = 0;

    register_subsys_percpu("percpu_opt", percpu_fail_on_cpu1, SUBSYS_FLAG_OPTIONAL);

    subsys_init_percpu();

    assert_eq(0, stop_calls);
    assert_eq(1, warn_calls);
    assert_str_eq("percpu", last_warn_stage);
    assert_str_eq("percpu_opt", last_warn_component);
    assert_eq(-EIO, last_warn_rc);
    assert_eq(-1, last_warn_phase);
    assert_eq(1, last_warn_cpu);

    cpumask_t mask;
    assert_eq(0, cpumask_alloc(&mask));
    int res = subsys_percpu_result("percpu_opt", &mask);
    assert_eq(-EIO, res);
    assert_true(cpumask_test(1, &mask));
    assert_false(cpumask_test(0, &mask));
    cpumask_free(&mask);

    /* Must NOT be marked 1 (success) when a cpu failed */
    int st = subsys_status("percpu_opt");
    assert_true(st < 0);
}

static void test_registration_validation(void)
{
    reset_subsys_test();

    /* NULL / empty name */
    assert_eq(-EINVAL, register_subsys(NULL, init_ok, 3, 0));
    assert_eq(-EINVAL, register_subsys("", init_ok, 3, 0));
    /* NULL callback */
    assert_eq(-EINVAL, register_subsys("test", NULL, 3, 0));
    /* Bad phase */
    assert_eq(-EINVAL, register_subsys("test", init_ok, 2, 0));
    assert_eq(-EINVAL, register_subsys("test", init_ok, 7, 0));
    /* Bad flags */
    assert_eq(-EINVAL, register_subsys("test", init_ok, 3, 0x10));

    /* Duplicate in BSP table */
    reset_subsys_test();
    assert_eq(0, register_subsys("dup_name", init_ok, 3, 0));
    assert_eq(-EEXIST, register_subsys("dup_name", init_ok, 4, 0));

    /* Table full (64 entries) */
    reset_subsys_test();
    char names[65][16];
    for (int i = 0; i < 64; i++) {
        snprintf(names[i], sizeof(names[i]), "sub_%d", i);
        assert_eq(0, register_subsys(names[i], init_ok, 3, 0));
    }
    snprintf(names[64], sizeof(names[64]), "sub_64");
    assert_eq(-ENOSPC, register_subsys(names[64], init_ok, 3, 0));

    /* Percpu validation */
    reset_subsys_test();
    assert_eq(-EINVAL, register_subsys_percpu(NULL, percpu_fail_on_cpu1, 0));
    assert_eq(-EINVAL, register_subsys_percpu("", percpu_fail_on_cpu1, 0));
    assert_eq(-EINVAL, register_subsys_percpu("p1", NULL, 0));
    assert_eq(-EINVAL, register_subsys_percpu("p1", percpu_fail_on_cpu1, 0x20));

    reset_subsys_test();
    assert_eq(0, register_subsys_percpu("p_dup", percpu_fail_on_cpu1, 0));
    assert_eq(-EEXIST, register_subsys_percpu("p_dup", percpu_fail_on_cpu1, 0));

    /* Percpu table full (16 entries) */
    reset_subsys_test();
    for (int i = 0; i < 16; i++) {
        snprintf(names[i], sizeof(names[i]), "psub_%d", i);
        assert_eq(0, register_subsys_percpu(names[i], percpu_fail_on_cpu1, 0));
    }
    snprintf(names[16], sizeof(names[16]), "psub_16");
    assert_eq(-ENOSPC, register_subsys_percpu(names[16], percpu_fail_on_cpu1, 0));
}

static int initcall_ok1(void) { return register_subsys("ic1", init_ok, 3, 0); }
static int initcall_ok2(void) { return register_subsys("ic2", init_ok, 3, 0); }
static int initcall_dup(void) { return register_subsys("ic1", init_ok, 4, 0); }
static int initcall_nonzero(void) { return -EIO; }
static int initcall_sentinel_ran = 0;
static int initcall_sentinel(void) { initcall_sentinel_ran = 1; return 0; }

static void test_initcall_iterator_and_latch(void)
{
    reset_subsys_test();
    jump_on_stop = 1;
    initcall_sentinel_ran = 0;

    /* An initcall that triggers a duplicate registration */
    subsys_initcall_t calls[] = {
        initcall_ok1,
        initcall_dup,      /* returns -EEXIST from register_subsys */
        initcall_sentinel
    };

    if (setjmp(stop_jmp) == 0) {
        subsys_register_initcalls(calls, calls + 3);
    }

    assert_eq(1, stop_calls);
    assert_str_eq("register", last_stop_stage);
    /* Should report the component that caused the registration error */
    assert_str_eq("ic1", last_stop_component);
    assert_eq(-EEXIST, last_stop_rc);
    assert_eq(0, initcall_sentinel_ran);

    /* An initcall that returns a non-zero error without latching */
    reset_subsys_test();
    jump_on_stop = 1;
    initcall_sentinel_ran = 0;

    subsys_initcall_t calls2[] = {
        initcall_ok2,
        initcall_nonzero,
        initcall_sentinel
    };

    if (setjmp(stop_jmp) == 0) {
        subsys_register_initcalls(calls2, calls2 + 3);
    }

    assert_eq(1, stop_calls);
    assert_str_eq("register", last_stop_stage);
    assert_eq(-EIO, last_stop_rc);
    assert_eq(0, initcall_sentinel_ran);
}

static void test_sealing_table(void)
{
    reset_subsys_test();
    jump_on_stop = 1;

    register_subsys("m1", init_ok, SUBSYS_PHASE_3, 0);
    subsys_init_phase(SUBSYS_PHASE_3);

    /* Late registration after phase 3 has run must fail */
    int rc = register_subsys("late", init_ok, SUBSYS_PHASE_4, 0);
    assert_true(rc < 0);

    /* Next phase execution catches the latch */
    if (setjmp(stop_jmp) == 0) {
        subsys_init_phase(SUBSYS_PHASE_4);
    }
    assert_eq(1, stop_calls);
    assert_str_eq("register", last_stop_stage);
}

static void test_queries(void)
{
    reset_subsys_test();

    assert_eq(-ENOENT, subsys_result("nonexistent"));
    assert_eq(-ENOENT, subsys_require_ready("nonexistent"));

    register_subsys("q_unrun", init_ok, 3, 0);
    assert_eq(-EAGAIN, subsys_result("q_unrun"));
    assert_eq(-EAGAIN, subsys_require_ready("q_unrun"));

    register_subsys("q_leg", init_legacy_positive, 3, SUBSYS_FLAG_OPTIONAL);
    subsys_init_phase(3);

    assert_eq(0, subsys_result("q_unrun"));
    assert_eq(0, subsys_require_ready("q_unrun"));

    /* Legacy positive rc is kept in raw result but mapped to -EIO in require_ready */
    assert_eq(5, subsys_result("q_leg"));
    assert_eq(-EIO, subsys_require_ready("q_leg"));
}


/* ══ Section 2: BOOT-4 boot_contract_subsys ══════════════════════ */
static void reset_test_state(void)
{
    subsys_test_reset();
    stop_calls = 0;
    warn_calls = 0;
    memset(last_stop_stage, 0, sizeof(last_stop_stage));
    memset(last_stop_component, 0, sizeof(last_stop_component));
    last_stop_rc = 0;
    last_stop_phase = 0;
    last_stop_cpu = 0;
    memset(last_warn_stage, 0, sizeof(last_warn_stage));
    memset(last_warn_component, 0, sizeof(last_warn_component));
    last_warn_rc = 0;
    last_warn_phase = 0;
    last_warn_cpu = 0;
    jump_on_stop = 0;
    num_cpus = 2;
    g_log_level = 0;
    log_capture_reset();
}

/* Trace helpers */
static char exec_trace[32][32];
static int exec_count = 0;

static void trace_exec(const char *name)
{
    if (exec_count < 32) {
        snprintf(exec_trace[exec_count], sizeof(exec_trace[exec_count]), "%s", name);
        exec_count++;
    }
}

/* Dummy callbacks */
static int init_fail(void) { return -EIO; }

static int init_cb_producer(void) { trace_exec("producer"); return 0; }
static int init_cb_consumer(void) { trace_exec("consumer"); return 0; }
static int init_cb_indep(void)    { trace_exec("independent"); return 0; }

static int init_cb_A(void) { trace_exec("A"); return 0; }
static int init_cb_B(void) { trace_exec("B"); return 0; }
static int init_cb_C(void) { trace_exec("C"); return 0; }

/* ── Test cases ─────────────────────────────────────────── */

/* 1. Consumer registered before producer; producer must execute first */
static void test_subsys_deps_reorders_consumer_and_producer(void)
{
    reset_test_state();
    exec_count = 0;

    static const char *const cons_deps[] = {"producer"};
    /* Consumer registered first */
    int r1 = register_subsys_deps("consumer", init_cb_consumer,
                                  SUBSYS_PHASE_CONTROLLERS, 0, cons_deps, 1);
    assert_eq(0, r1);

    /* Producer registered second */
    int r2 = register_subsys_deps("producer", init_cb_producer,
                                  SUBSYS_PHASE_CONTROLLERS, 0, NULL, 0);
    assert_eq(0, r2);

    subsys_init_phase(SUBSYS_PHASE_CONTROLLERS);

    assert_eq(2, exec_count);
    assert_str_eq("producer", exec_trace[0]);
    assert_str_eq("consumer", exec_trace[1]);
    assert_eq(1, subsys_status("producer"));
    assert_eq(1, subsys_status("consumer"));
}

/* 2. Chain resolution: A -> B -> C registered in order A, B, C; must execute C, B, A */
static void test_subsys_deps_chain_resolution(void)
{
    reset_test_state();
    exec_count = 0;

    static const char *const a_deps[] = {"B"};
    static const char *const b_deps[] = {"C"};

    assert_eq(0, register_subsys_deps("A", init_cb_A, SUBSYS_PHASE_DEVICE_IRQ, 0, a_deps, 1));
    assert_eq(0, register_subsys_deps("B", init_cb_B, SUBSYS_PHASE_DEVICE_IRQ, 0, b_deps, 1));
    assert_eq(0, register_subsys_deps("C", init_cb_C, SUBSYS_PHASE_DEVICE_IRQ, 0, NULL, 0));

    subsys_init_phase(SUBSYS_PHASE_DEVICE_IRQ);

    assert_eq(3, exec_count);
    assert_str_eq("C", exec_trace[0]);
    assert_str_eq("B", exec_trace[1]);
    assert_str_eq("A", exec_trace[2]);
}

/* 3. Independent items not blocked by preceding pending items */
static void test_subsys_deps_independent_items_not_blocked(void)
{
    reset_test_state();
    exec_count = 0;

    static const char *const cons_deps[] = {"producer"};
    /* Order: Consumer (waits for producer), Independent (no deps), Producer (no deps) */
    assert_eq(0, register_subsys_deps("consumer", init_cb_consumer, SUBSYS_PHASE_TIME, 0, cons_deps, 1));
    assert_eq(0, register_subsys_deps("independent", init_cb_indep, SUBSYS_PHASE_TIME, 0, NULL, 0));
    assert_eq(0, register_subsys_deps("producer", init_cb_producer, SUBSYS_PHASE_TIME, 0, NULL, 0));

    subsys_init_phase(SUBSYS_PHASE_TIME);

    assert_eq(3, exec_count);
    /* In round 1, independent and producer are ready (order: independent, then producer) */
    assert_str_eq("independent", exec_trace[0]);
    assert_str_eq("producer", exec_trace[1]);
    /* In round 2, consumer is ready */
    assert_str_eq("consumer", exec_trace[2]);
}

/* 4. Earlier phase not run yields -EAGAIN without executing consumer */
static void test_subsys_deps_earlier_phase_not_run_yields_eagain(void)
{
    reset_test_state();
    exec_count = 0;

    static const char *const cons_deps[] = {"producer_p4"};
    /* Producer in phase TIME (4) */
    assert_eq(0, register_subsys_deps("producer_p4", init_cb_producer, SUBSYS_PHASE_TIME, 0, NULL, 0));
    /* Consumer in phase DEVICE_IRQ (5) requires producer_p4 */
    assert_eq(0, register_subsys_deps("consumer_p5", init_cb_consumer, SUBSYS_PHASE_DEVICE_IRQ, 0, cons_deps, 1));

    /* Dispatch phase 5 directly without phase 4 */
    jump_on_stop = 1;
    if (setjmp(stop_jmp) == 0) {
        subsys_init_phase(SUBSYS_PHASE_DEVICE_IRQ);
        assert_true(false); /* Should not reach */
    }

    assert_eq(1, stop_calls);
    assert_str_eq("subsys", last_stop_stage);
    assert_str_eq("consumer_p5", last_stop_component);
    assert_eq(-EAGAIN, last_stop_rc);
    assert_eq((int)SUBSYS_PHASE_DEVICE_IRQ, last_stop_phase);
    assert_eq(0, exec_count); /* Neither ran */
}

/* 5. Optional producer failed -> required consumer fatal -ENODEV */
static void test_subsys_deps_optional_producer_failed_required_consumer(void)
{
    reset_test_state();
    exec_count = 0;

    static const char *const cons_deps[] = {"opt_prod"};
    assert_eq(0, register_subsys_deps("opt_prod", init_fail, SUBSYS_PHASE_TIME, SUBSYS_FLAG_OPTIONAL, NULL, 0));
    assert_eq(0, register_subsys_deps("req_cons", init_cb_consumer, SUBSYS_PHASE_TIME, 0, cons_deps, 1));

    jump_on_stop = 1;
    if (setjmp(stop_jmp) == 0) {
        subsys_init_phase(SUBSYS_PHASE_TIME);
        assert_true(false);
    }

    assert_eq(1, warn_calls);
    assert_str_eq("subsys", last_warn_stage);
    assert_str_eq("opt_prod", last_warn_component);

    assert_eq(1, stop_calls);
    assert_str_eq("subsys", last_stop_stage);
    assert_str_eq("req_cons", last_stop_component);
    assert_eq(-ENODEV, last_stop_rc);
    assert_eq(0, exec_count); /* Consumer did not execute */
}

/* 6. Optional producer failed -> optional consumer skipped with -ENODEV & WARN, independent continues */
static void test_subsys_deps_optional_producer_failed_optional_consumer(void)
{
    reset_test_state();
    exec_count = 0;

    static const char *const cons_deps[] = {"opt_prod"};
    assert_eq(0, register_subsys_deps("opt_prod", init_fail, SUBSYS_PHASE_STORAGE, SUBSYS_FLAG_OPTIONAL, NULL, 0));
    assert_eq(0, register_subsys_deps("opt_cons", init_cb_consumer, SUBSYS_PHASE_STORAGE, SUBSYS_FLAG_OPTIONAL, cons_deps, 1));
    assert_eq(0, register_subsys_deps("indep", init_cb_indep, SUBSYS_PHASE_STORAGE, 0, NULL, 0));

    subsys_init_phase(SUBSYS_PHASE_STORAGE);

    assert_eq(0, stop_calls);
    assert_eq(2, warn_calls); /* opt_prod warned, opt_cons warned */
    assert_str_eq("subsys", last_warn_stage);
    assert_str_eq("opt_cons", last_warn_component);
    assert_eq(-ENODEV, last_warn_rc);

    assert_eq(-1, subsys_status("opt_cons"));
    assert_eq(-ENODEV, subsys_result("opt_cons"));

    assert_eq(1, exec_count);
    assert_str_eq("independent", exec_trace[0]);
    assert_eq(1, subsys_status("indep"));
}

/* 7. Preflight RED: Missing dependency -> -ENOENT fatal before any callback runs */
static void test_subsys_deps_missing_dependency(void)
{
    reset_test_state();
    exec_count = 0;

    static const char *const bad_deps[] = {"ghost"};
    assert_eq(0, register_subsys_deps("indep", init_cb_indep, SUBSYS_PHASE_CONTROLLERS, 0, NULL, 0));
    assert_eq(0, register_subsys_deps("consumer", init_cb_consumer, SUBSYS_PHASE_CONTROLLERS, 0, bad_deps, 1));

    jump_on_stop = 1;
    if (setjmp(stop_jmp) == 0) {
        subsys_init_phase(SUBSYS_PHASE_CONTROLLERS);
        assert_true(false);
    }

    assert_eq(1, stop_calls);
    assert_str_eq("register", last_stop_stage);
    assert_str_eq("consumer", last_stop_component);
    assert_eq(-ENOENT, last_stop_rc);
    assert_eq(0, exec_count); /* Zero callbacks executed */
}

/* 8. Preflight RED: Future phase dependency -> -EINVAL fatal before any callback runs */
static void test_subsys_deps_future_phase(void)
{
    reset_test_state();
    exec_count = 0;

    static const char *const fut_deps[] = {"storage_prod"};
    /* Consumer in phase 4 requires producer in phase 6 */
    assert_eq(0, register_subsys_deps("time_cons", init_cb_consumer, SUBSYS_PHASE_TIME, 0, fut_deps, 1));
    assert_eq(0, register_subsys_deps("storage_prod", init_cb_producer, SUBSYS_PHASE_STORAGE, 0, NULL, 0));

    jump_on_stop = 1;
    if (setjmp(stop_jmp) == 0) {
        subsys_init_phase(SUBSYS_PHASE_TIME);
        assert_true(false);
    }

    assert_eq(1, stop_calls);
    assert_str_eq("register", last_stop_stage);
    assert_str_eq("time_cons", last_stop_component);
    assert_eq(-EINVAL, last_stop_rc);
    assert_eq(0, exec_count);
}

/* 9. Registration validation: Self-dependency returns -EINVAL and latches */
static void test_subsys_deps_self_dependency(void)
{
    reset_test_state();

    static const char *const self_deps[] = {"myself"};
    int r = register_subsys_deps("myself", init_ok, SUBSYS_PHASE_CONTROLLERS, 0, self_deps, 1);
    assert_eq(-EINVAL, r);

    /* Second register rejected because latch has error */
    int r2 = register_subsys("second", init_ok, SUBSYS_PHASE_CONTROLLERS, 0);
    assert_eq(-EINVAL, r2);
}

/* 10. Registration validation: Duplicate dependency in requires returns -EINVAL */
static void test_subsys_deps_duplicate_dependency(void)
{
    reset_test_state();

    static const char *const dup_deps[] = {"dep1", "dep1"};
    int r = register_subsys_deps("client", init_ok, SUBSYS_PHASE_CONTROLLERS, 0, dup_deps, 2);
    assert_eq(-EINVAL, r);
}

/* 11. Registration validation: count > 8 returns -EINVAL */
static void test_subsys_deps_count_over_limit(void)
{
    reset_test_state();

    static const char *const many_deps[] = {
        "d1", "d2", "d3", "d4", "d5", "d6", "d7", "d8", "d9"
    };
    int r = register_subsys_deps("client", init_ok, SUBSYS_PHASE_CONTROLLERS, 0, many_deps, 9);
    assert_eq(-EINVAL, r);
}

/* 12. Registration validation: NULL or empty requires element returns -EINVAL */
static void test_subsys_deps_null_or_empty_requires_element(void)
{
    reset_test_state();
    static const char *const null_deps[] = {"valid", NULL};
    int r1 = register_subsys_deps("c1", init_ok, SUBSYS_PHASE_CONTROLLERS, 0, null_deps, 2);
    assert_eq(-EINVAL, r1);

    reset_test_state();
    static const char *const empty_deps[] = {"valid", ""};
    int r2 = register_subsys_deps("c2", init_ok, SUBSYS_PHASE_CONTROLLERS, 0, empty_deps, 2);
    assert_eq(-EINVAL, r2);
}

/* 13. Registration validation: count == 8 is valid */
static void test_subsys_deps_max_8_valid(void)
{
    reset_test_state();

    static const char *const eight_deps[] = {
        "d1", "d2", "d3", "d4", "d5", "d6", "d7", "d8"
    };
    /* Register 8 producers first */
    for (int i = 0; i < 8; i++) {
        assert_eq(0, register_subsys_deps(eight_deps[i], init_ok, SUBSYS_PHASE_CONTROLLERS, 0, NULL, 0));
    }
    int r = register_subsys_deps("consumer8", init_ok, SUBSYS_PHASE_CONTROLLERS, 0, eight_deps, 8);
    assert_eq(0, r);
}

/* 14. Cycle detection: A -> B, B -> C, C -> B registered in order A, B, C reports B (earliest actual cycle member)! */
static void test_subsys_deps_cycle_detection(void)
{
    reset_test_state();
    exec_count = 0;

    static const char *const a_deps[] = {"B"};
    static const char *const b_deps[] = {"C"};
    static const char *const c_deps[] = {"B"};

    /* Registration order: A, then B, then C */
    assert_eq(0, register_subsys_deps("A", init_cb_A, SUBSYS_PHASE_CONTROLLERS, 0, a_deps, 1));
    assert_eq(0, register_subsys_deps("B", init_cb_B, SUBSYS_PHASE_CONTROLLERS, 0, b_deps, 1));
    assert_eq(0, register_subsys_deps("C", init_cb_C, SUBSYS_PHASE_CONTROLLERS, 0, c_deps, 1));

    jump_on_stop = 1;
    if (setjmp(stop_jmp) == 0) {
        subsys_init_phase(SUBSYS_PHASE_CONTROLLERS);
        assert_true(false);
    }

    assert_eq(1, stop_calls);
    assert_str_eq("register", last_stop_stage);
    /* Crucial: A is NOT in the cycle! B and C are in the cycle. B was registered before C. Diagnosis must report B! */
    assert_str_eq("B", last_stop_component);
    assert_eq(-ELOOP, last_stop_rc);
    assert_eq(0, exec_count);
}

/* 15. Multiple cycles: reports the registration-order earliest actual cycle member */
static void test_subsys_deps_multiple_cycles(void)
{
    reset_test_state();

    static const char *const x1_deps[] = {"X2"};
    static const char *const x2_deps[] = {"X1"};
    static const char *const y1_deps[] = {"Y2"};
    static const char *const y2_deps[] = {"Y1"};

    /* Cycle 1: X1 <-> X2; Cycle 2: Y1 <-> Y2 */
    assert_eq(0, register_subsys_deps("X1", init_ok, SUBSYS_PHASE_TIME, 0, x1_deps, 1));
    assert_eq(0, register_subsys_deps("X2", init_ok, SUBSYS_PHASE_TIME, 0, x2_deps, 1));
    assert_eq(0, register_subsys_deps("Y1", init_ok, SUBSYS_PHASE_TIME, 0, y1_deps, 1));
    assert_eq(0, register_subsys_deps("Y2", init_ok, SUBSYS_PHASE_TIME, 0, y2_deps, 1));

    jump_on_stop = 1;
    if (setjmp(stop_jmp) == 0) {
        subsys_init_phase(SUBSYS_PHASE_TIME);
        assert_true(false);
    }

    assert_eq(1, stop_calls);
    assert_str_eq("register", last_stop_stage);
    assert_str_eq("X1", last_stop_component);
    assert_eq(-ELOOP, last_stop_rc);
}

/* 16. Invalid phase dispatch yields -EINVAL fatal */
static void test_subsys_deps_invalid_phase_dispatch(void)
{
    reset_test_state();

    jump_on_stop = 1;
    if (setjmp(stop_jmp) == 0) {
        subsys_init_phase(2);
        assert_true(false);
    }

    assert_eq(1, stop_calls);
    assert_str_eq("subsys", last_stop_stage);
    assert_str_eq("phase", last_stop_component);
    assert_eq(-EINVAL, last_stop_rc);

    reset_test_state();
    jump_on_stop = 1;
    if (setjmp(stop_jmp) == 0) {
        subsys_init_phase(7);
        assert_true(false);
    }

    assert_eq(1, stop_calls);
    assert_str_eq("subsys", last_stop_stage);
    assert_str_eq("phase", last_stop_component);
    assert_eq(-EINVAL, last_stop_rc);
}

/* 17. PIC & APIC production wrapper ordering: PIC registered first, APIC registered second -> APIC runs first */
static bool mock_ioapic_ready = false;
static int mock_apic_init(void)
{
    trace_exec("apic");
    mock_ioapic_ready = true;
    return 0;
}
static int mock_pic_init(void)
{
    trace_exec("pic");
    /* PIC asserts that IOAPIC is already available */
    if (!mock_ioapic_ready) {
        return -EIO;
    }
    return 0;
}

static void test_subsys_deps_pic_apic_production_wrappers(void)
{
    reset_test_state();
    exec_count = 0;
    mock_ioapic_ready = false;

    static const char *const pic_deps[] = {"apic"};
    /* PIC registered first */
    assert_eq(0, register_subsys_deps("pic", mock_pic_init, SUBSYS_PHASE_CONTROLLERS, SUBSYS_FLAG_OPTIONAL, pic_deps, 1));
    /* APIC registered second */
    assert_eq(0, register_subsys_deps("apic", mock_apic_init, SUBSYS_PHASE_CONTROLLERS, 0, NULL, 0));

    subsys_init_phase(SUBSYS_PHASE_CONTROLLERS);

    assert_eq(2, exec_count);
    assert_str_eq("apic", exec_trace[0]);
    assert_str_eq("pic", exec_trace[1]);
    assert_eq(1, subsys_status("apic"));
    assert_eq(1, subsys_status("pic"));
}


/* ══ Section 3: BOOT-4 boot_contract_cpu_prepare ═════════════════ */
static void test_reset_all(void)
{
    subsys_test_reset();
    log_capture_reset();
    stop_calls = 0;
    warn_calls = 0;
    last_stop_stage[0] = '\0';
    last_stop_component[0] = '\0';
    last_stop_rc = 0;
    last_stop_phase = 0;
    last_stop_cpu = 0;
    last_warn_stage[0] = '\0';
    last_warn_component[0] = '\0';
    last_warn_rc = 0;
    last_warn_phase = 0;
    last_warn_cpu = 0;
    jump_on_stop = 0;
    num_cpus = 4;
    g_log_level = 6;
}

/* Tracking callbacks */
static int cb1_called_targets[8];
static int cb1_call_count = 0;
static int cb1_executor[8];

static int mock_prep_cb1(int target_cpu)
{
    if (cb1_call_count < 8) {
        cb1_called_targets[cb1_call_count] = target_cpu;
        cb1_executor[cb1_call_count] = 0; /* BSP is always executor 0 */
        cb1_call_count++;
    }
    return 0;
}

/* Test 1: Executor is BSP and offline target is still called */
static void test_cpu_prepare_executor_and_targets(void)
{
    test_reset_all();
    cb1_call_count = 0;
    memset(cb1_called_targets, -1, sizeof(cb1_called_targets));

    /* Target 2 offline still passed to prepare_for_cpu */
    num_cpus = 4;
    int rc = register_subsys_cpu_prepare("prep_bsp", mock_prep_cb1, 0);
    assert_eq(0, rc);

    subsys_prepare_cpus();

    assert_eq(4, cb1_call_count);
    for (int i = 0; i < 4; i++) {
        assert_eq(i, cb1_called_targets[i]);
        assert_eq(0, cb1_executor[i]);
    }

    /* Check logs: cpu-prepare prep_bsp target=%u executor=bsp */
    assert_true(strstr(log_capture_buf, "cpu-prepare prep_bsp target=0 executor=bsp") != NULL);
    assert_true(strstr(log_capture_buf, "cpu-prepare prep_bsp target=1 executor=bsp") != NULL);
    assert_true(strstr(log_capture_buf, "cpu-prepare prep_bsp target=2 executor=bsp") != NULL);
    assert_true(strstr(log_capture_buf, "cpu-prepare prep_bsp target=3 executor=bsp") != NULL);

    /* Must NOT contain fake evidence like executor=target or lapic-timer-start */
    assert_true(strstr(log_capture_buf, "executor=target") == NULL);
    assert_true(strstr(log_capture_buf, "lapic-timer-start") == NULL);
}

/* Test 2: Required failure halts immediately with stage cpu-prepare */
static int fail_on_target_1(int target_cpu)
{
    if (target_cpu == 1) return -EIO;
    return 0;
}

static void test_cpu_prepare_required_failure_halts(void)
{
    test_reset_all();
    num_cpus = 4;

    int rc = register_subsys_cpu_prepare("prep_req", fail_on_target_1, 0);
    assert_eq(0, rc);

    jump_on_stop = 1;
    if (setjmp(stop_jmp) == 0) {
        subsys_prepare_cpus();
        assert_true(0); /* should not reach */
    }

    assert_eq(1, stop_calls);
    assert_str_eq("percpu", last_stop_stage);
    assert_str_eq("prep_req", last_stop_component);
    assert_eq(-EIO, last_stop_rc);
    assert_eq(-1, last_stop_phase);
    assert_eq(1, last_stop_cpu);
}

/* Test 3: Optional failure continues, sets failed_mask and records first rc */
static int fail_optional_targets(int target_cpu)
{
    if (target_cpu == 1) return -EIO;
    if (target_cpu == 2) return -EINVAL;
    return 0;
}

static void test_cpu_prepare_optional_failure_continues(void)
{
    test_reset_all();
    num_cpus = 4;

    int rc = register_subsys_cpu_prepare("prep_opt", fail_optional_targets, SUBSYS_FLAG_OPTIONAL);
    assert_eq(0, rc);

    subsys_prepare_cpus();

    assert_eq(0, stop_calls);
    assert_eq(2, warn_calls);
    assert_str_eq("percpu", last_warn_stage);
    assert_str_eq("prep_opt", last_warn_component);
    assert_eq(-EINVAL, last_warn_rc);
    assert_eq(-1, last_warn_phase);
    assert_eq(2, last_warn_cpu);

    cpumask_t failed_mask;
    assert_eq(0, cpumask_alloc(&failed_mask));
    int res = subsys_cpu_prepare_result("prep_opt", &failed_mask);
    assert_eq(-EIO, res);
    assert_true(cpumask_test(1, &failed_mask));
    assert_true(cpumask_test(2, &failed_mask));
    assert_false(cpumask_test(0, &failed_mask));
    assert_false(cpumask_test(3, &failed_mask));
    cpumask_free(&failed_mask);
    assert_eq(-1, subsys_status("prep_opt"));
}

/* Test 3b (final review A2): a failed optional prepare on a CPU above 63
 * must be representable.  The old uint64_t bit-shift (1ULL << cpu) was UB at
 * cpu == 64 and could not encode the failure; the cpumask_t set records it. */
static int fail_optional_high_cpu(int target_cpu)
{
    if (target_cpu == 64) return -EIO;
    return 0;
}

static void test_cpu_prepare_failure_mask_above_64(void)
{
    test_reset_all();
    num_cpus = 65;

    assert_eq(0, register_subsys_cpu_prepare("prep_high",
                                             fail_optional_high_cpu,
                                             SUBSYS_FLAG_OPTIONAL));
    subsys_prepare_cpus();

    /* Optional failure must not halt boot. */
    assert_eq(0, stop_calls);
    assert_eq(1, warn_calls);
    assert_eq(64, last_warn_cpu);

    cpumask_t failed_mask;
    assert_eq(0, cpumask_alloc(&failed_mask));
    int res = subsys_cpu_prepare_result("prep_high", &failed_mask);
    assert_eq(-EIO, res);
    assert_true(cpumask_test(64, &failed_mask));
    assert_false(cpumask_test(63, &failed_mask));
    assert_false(cpumask_test(0, &failed_mask));
    cpumask_free(&failed_mask);
    assert_eq(-1, subsys_status("prep_high"));
}

/* Test 4: Deprecated wrappers operate on same table and do not rerun */
static int deprecation_counter = 0;
static int mock_counted_cb(int target_cpu)
{
    (void)target_cpu;
    deprecation_counter++;
    return 0;
}

static void test_cpu_prepare_deprecated_api_compatibility_and_idempotence(void)
{
    test_reset_all();
    num_cpus = 2;
    deprecation_counter = 0;

    /* Register old API */
    int rc = register_subsys_percpu("compat_entry", mock_counted_cb, 0);
    assert_eq(0, rc);

    /* Dispatch with new API */
    subsys_prepare_cpus();
    assert_eq(2, deprecation_counter);

    /* Query with old API */
    cpumask_t mask_old;
    assert_eq(0, cpumask_alloc(&mask_old));
    int res_old = subsys_percpu_result("compat_entry", &mask_old);
    assert_eq(0, res_old);
    assert_true(cpumask_empty(&mask_old));

    /* Query with new API */
    cpumask_t mask_new;
    assert_eq(0, cpumask_alloc(&mask_new));
    int res_new = subsys_cpu_prepare_result("compat_entry", &mask_new);
    assert_eq(0, res_new);
    assert_true(cpumask_empty(&mask_new));
    cpumask_free(&mask_old);
    cpumask_free(&mask_new);

    /* Dispatch again with old API: must NOT rerun */
    subsys_init_percpu();
    assert_eq(2, deprecation_counter);

    /* Dispatch again with new API: must NOT rerun */
    subsys_prepare_cpus();
    assert_eq(2, deprecation_counter);
}

/* Test 5: Capacity limit 16 entries and late-register seal */
static void test_cpu_prepare_capacity_and_seal(void)
{
    test_reset_all();
    num_cpus = 1;

    char names[17][16];
    for (int i = 0; i < 16; i++) {
        snprintf(names[i], sizeof(names[i]), "cpup_%d", i);
        int rc = register_subsys_cpu_prepare(names[i], mock_prep_cb1, 0);
        assert_eq(0, rc);
    }

    /* 17th entry fails with -ENOSPC */
    snprintf(names[16], sizeof(names[16]), "cpup_16");
    int rc17 = register_subsys_cpu_prepare(names[16], mock_prep_cb1, 0);
    assert_eq(-ENOSPC, rc17);

    test_reset_all();
    /* Register 1 entry, dispatch, then late register fails with -EINVAL */
    assert_eq(0, register_subsys_cpu_prepare("cpup_seal", mock_prep_cb1, 0));
    subsys_prepare_cpus();

    int rc_late = register_subsys_cpu_prepare("cpup_late", mock_prep_cb1, 0);
    assert_eq(-EINVAL, rc_late);
}

/* Test 6: Same namespace coexistence with BSP table, subsys_status BSP priority */
static int bsp_init_cb(void) { return 0; }

static void test_cpu_prepare_namespace_and_status(void)
{
    test_reset_all();
    num_cpus = 2;

    /* Register same name in BSP table and CPU prepare table */
    assert_eq(0, register_subsys("shared_name", bsp_init_cb, SUBSYS_PHASE_TIME, 0));
    assert_eq(0, register_subsys_cpu_prepare("shared_name", mock_prep_cb1, 0));

    /* Before any dispatch: status is 0 (pending) */
    assert_eq(0, subsys_status("shared_name"));

    /* Dispatch CPU prepare table only */
    subsys_prepare_cpus();

    /* Status should still check BSP table first: BSP is still 0! */
    assert_eq(0, subsys_status("shared_name"));

    /* Dispatch BSP table */
    subsys_init_phase(SUBSYS_PHASE_TIME);

    /* Now BSP table is 1 */
    assert_eq(1, subsys_status("shared_name"));
}

/* Test 7: Corner cases for subsys_cpu_prepare_result */
static void test_cpu_prepare_result_corner_cases(void)
{
    test_reset_all();
    num_cpus = 2;

    cpumask_t mask;
    assert_eq(0, cpumask_alloc(&mask));
    cpumask_set_all(&mask);
    assert_eq(-ENOENT, subsys_cpu_prepare_result(NULL, &mask));
    assert_true(cpumask_empty(&mask));

    cpumask_set_all(&mask);
    assert_eq(-ENOENT, subsys_cpu_prepare_result("unknown", &mask));
    assert_true(cpumask_empty(&mask));

    assert_eq(0, register_subsys_cpu_prepare("unrun", mock_prep_cb1, 0));
    cpumask_set_all(&mask);
    assert_eq(0, subsys_cpu_prepare_result("unrun", &mask));
    assert_true(cpumask_empty(&mask));

    subsys_prepare_cpus();

    /* NULL failed_mask pointer handled gracefully */
    assert_eq(0, subsys_cpu_prepare_result("unrun", NULL));
    cpumask_free(&mask);
}

/* Test 7b: subsys_cpu_prepare_result safe if num_cpus changes after prepare */
static void test_cpu_prepare_result_decoupled_from_num_cpus_change(void)
{
    /* Grow: prepared at 4 CPUs (1 word), queried after num_cpus grows to 65 (2 words) */
    test_reset_all();
    num_cpus = 4;
    assert_eq(0, register_subsys_cpu_prepare("prep_grow", fail_optional_targets,
                                             SUBSYS_FLAG_OPTIONAL));
    subsys_prepare_cpus();

    num_cpus = 65;
    cpumask_t out_wide = {0};
    assert_eq(0, cpumask_alloc(&out_wide));
    cpumask_set_all(&out_wide);
    assert_eq(-EIO, subsys_cpu_prepare_result("prep_grow", &out_wide));
    assert_true(cpumask_test(1, &out_wide));
    assert_true(cpumask_test(2, &out_wide));
    assert_false(cpumask_test(0, &out_wide));
    assert_false(cpumask_test(64, &out_wide));
    cpumask_free(&out_wide);

    /* Shrink: prepared at 65 CPUs (2 words), queried after num_cpus shrinks to 4 (1 word) */
    test_reset_all();
    num_cpus = 65;
    assert_eq(0, register_subsys_cpu_prepare("prep_shrink", fail_optional_targets,
                                             SUBSYS_FLAG_OPTIONAL));
    subsys_prepare_cpus();

    num_cpus = 4;
    cpumask_t out_narrow = {0};
    assert_eq(0, cpumask_alloc(&out_narrow));
    cpumask_set_all(&out_narrow);
    assert_eq(-EIO, subsys_cpu_prepare_result("prep_shrink", &out_narrow));
    assert_true(cpumask_test(1, &out_narrow));
    assert_true(cpumask_test(2, &out_narrow));
    assert_false(cpumask_test(0, &out_narrow));
    cpumask_free(&out_narrow);
}

/* Test 8: Source/Symbol contract check (Step 2) */
static FILE *open_kernel_file(const char *relpath)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", OS01_KERNEL_SRC, relpath);
    FILE *f = fopen(path, "r");
    if (!f) {
        snprintf(path, sizeof(path), "../%s", relpath);
        f = fopen(path, "r");
    }
    if (!f) {
        snprintf(path, sizeof(path), "%s", relpath);
        f = fopen(path, "r");
    }
    return f;
}

static char *slurp_file(const char *relpath)
{
    FILE *f = open_kernel_file(relpath);
    if (!f) return NULL;
    size_t cap = 1 << 16, len = 0;
    char *buf = malloc(cap);
    for (;;) {
        if (len + 4096 + 1 > cap) {
            cap *= 2;
            buf = realloc(buf, cap);
        }
        size_t got = fread(buf + len, 1, 4096, f);
        len += got;
        if (got < 4096) break;
    }
    buf[len] = '\0';
    fclose(f);
    return buf;
}


/* ── Section 1 cases: BOOT-3 boot_failure_subsys (8 cases) ───────── */
HOST_CASE(HOSTTEST_SUITE_ID, failure_required_barrier, reset_subsys_test, test_required_failure_barrier, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, failure_optional_warn_and_continue, reset_subsys_test, test_optional_failure_warn_and_continue, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, failure_percpu_required, reset_subsys_test, test_percpu_required_failure, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, failure_percpu_optional, reset_subsys_test, test_percpu_optional_failure, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, failure_registration_validation, reset_subsys_test, test_registration_validation, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, failure_initcall_iterator_and_latch, reset_subsys_test, test_initcall_iterator_and_latch, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, failure_sealing_table, reset_subsys_test, test_sealing_table, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, failure_queries, reset_subsys_test, test_queries, NULL);

/* ── Section 2 cases: BOOT-4 boot_contract_subsys (17 cases) ─────── */
HOST_CASE(HOSTTEST_SUITE_ID, contract_deps_reorders_consumer_and_producer, reset_test_state, test_subsys_deps_reorders_consumer_and_producer, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, contract_deps_chain_resolution, reset_test_state, test_subsys_deps_chain_resolution, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, contract_deps_independent_items_not_blocked, reset_test_state, test_subsys_deps_independent_items_not_blocked, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, contract_deps_earlier_phase_not_run_yields_eagain, reset_test_state, test_subsys_deps_earlier_phase_not_run_yields_eagain, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, contract_deps_optional_producer_failed_required_consumer, reset_test_state, test_subsys_deps_optional_producer_failed_required_consumer, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, contract_deps_optional_producer_failed_optional_consumer, reset_test_state, test_subsys_deps_optional_producer_failed_optional_consumer, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, contract_deps_missing_dependency, reset_test_state, test_subsys_deps_missing_dependency, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, contract_deps_future_phase, reset_test_state, test_subsys_deps_future_phase, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, contract_deps_self_dependency, reset_test_state, test_subsys_deps_self_dependency, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, contract_deps_duplicate_dependency, reset_test_state, test_subsys_deps_duplicate_dependency, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, contract_deps_count_over_limit, reset_test_state, test_subsys_deps_count_over_limit, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, contract_deps_null_or_empty_requires_element, reset_test_state, test_subsys_deps_null_or_empty_requires_element, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, contract_deps_max_8_valid, reset_test_state, test_subsys_deps_max_8_valid, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, contract_deps_cycle_detection, reset_test_state, test_subsys_deps_cycle_detection, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, contract_deps_multiple_cycles, reset_test_state, test_subsys_deps_multiple_cycles, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, contract_deps_invalid_phase_dispatch, reset_test_state, test_subsys_deps_invalid_phase_dispatch, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, contract_deps_pic_apic_production_wrappers, reset_test_state, test_subsys_deps_pic_apic_production_wrappers, NULL);

/* ── Section 3 cases: BOOT-4 boot_contract_cpu_prepare (9 cases) ─── */
HOST_CASE(HOSTTEST_SUITE_ID, cpu_prepare_executor_and_targets, test_reset_all, test_cpu_prepare_executor_and_targets, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, cpu_prepare_required_failure_halts, test_reset_all, test_cpu_prepare_required_failure_halts, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, cpu_prepare_optional_failure_continues, test_reset_all, test_cpu_prepare_optional_failure_continues, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, cpu_prepare_failure_mask_above_64, test_reset_all, test_cpu_prepare_failure_mask_above_64, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, cpu_prepare_deprecated_api_compatibility_and_idempotence, test_reset_all, test_cpu_prepare_deprecated_api_compatibility_and_idempotence, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, cpu_prepare_capacity_and_seal, test_reset_all, test_cpu_prepare_capacity_and_seal, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, cpu_prepare_namespace_and_status, test_reset_all, test_cpu_prepare_namespace_and_status, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, cpu_prepare_result_corner_cases, test_reset_all, test_cpu_prepare_result_corner_cases, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, cpu_prepare_result_decoupled_from_num_cpus_change, test_reset_all, test_cpu_prepare_result_decoupled_from_num_cpus_change, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
