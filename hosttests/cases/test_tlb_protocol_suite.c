/* @os01-test
 * id: test_tlb_protocol_suite
 * layer: host
 * subsystem: intr
 * timing: strict
 * tier: nightly
 * link: tlb-protocol-suite
 * framework: none
 * scenarios: [intr.tlb.serial_protocol, memory.vmm.ack_wraparound]
 */
#include "../mock/test_cpu_capacity.h"
#include <arch/aarch64/vmm_backend.h>
/*
 * hosttests/cases/test_tlb_protocol_suite.c — Aggregated TLB shootdown
 * serial-protocol & ack-generation wraparound host test suite.
 *
 * Aggregates:
 *   - test_tlb_serial_protocol.c (9 cases, 37 static asserts)
 *   - test_vmm_ack_wraparound.c  (3 cases, 16 static asserts)
 */
#include <test_framework.h>
#include <stdint.h>
#include <setjmp.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include "../mock/tlb_test_runtime.h"

#define HOSTTEST_SUITE_ID "hosttests"

void tlb_shootdown(void);
int tlb_shootdown_init(uint32_t ncpus);

/* ── Shared test-supplied mock state (tlb.c references these symbols) ── */
percpu_t percpu_data[TEST_MAX_CPUS];
uint32_t num_cpus = 1;
uint64_t tlb_mock_cycles = 0;
uint32_t tlb_mock_local_flushes = 0;

static uint32_t mock_ipi_vector;
static uint64_t mock_ipi_mask;
static int      mock_ipi_calls;
static int      ack_on_broadcast;

void *kzalloc(size_t sz) { return calloc(1, sz); }
void kfree(void *p) { free(p); }

void ipi_broadcast(uint32_t vector, const cpumask_t *target_mask)
{
    uint64_t m = (target_mask && target_mask->bits) ? target_mask->bits[0] : 0ULL;
    mock_ipi_vector = vector;
    mock_ipi_mask = m;
    mock_ipi_calls++;
    if (ack_on_broadcast) {
        for (uint32_t cpu = 0; cpu < 64u; cpu++)
            if (m & (1UL << cpu))
                __atomic_fetch_add(&percpu_data[cpu].tlb_ack_gen, 1,
                                   __ATOMIC_RELEASE);
    }
}

static jmp_buf panic_jb;
static int panic_armed;

void tlb_shootdown_panic(const char *reason)
{
    (void)reason;
    if (panic_armed) {
        panic_armed = 0;
        longjmp(panic_jb, 1);
    }
    fprintf(stderr, "tlb_shootdown_panic outside armed test\n");
    exit(2);
}

#define EXPECT_PANIC(stmt) __extension__ ({ \
    int _hit; \
    if (setjmp(panic_jb) == 0) { \
        panic_armed = 1; \
        stmt; \
        panic_armed = 0; \
        _hit = 0; \
    } else { \
        _hit = 1; \
    } \
    _hit; })

/* ── Group 1: test_tlb_serial_protocol ─────────────────────────────── */

static void reset_mock_bsp_only(int ncpus)
{
    memset(percpu_data, 0, sizeof(percpu_data));
    num_cpus = ncpus;
    tlb_mock_cycles = 0;
    tlb_mock_local_flushes = 0;
    mock_ipi_vector = 0;
    mock_ipi_mask = 0;
    mock_ipi_calls = 0;
    ack_on_broadcast = 0;
    panic_armed = 0;
    percpu_data[0].cpu_id = 0;
    percpu_data[0].online = 1;
    percpu_data[0].ipi_ready = 1;
}

static void setup_serial(void)
{
    assert_eq(0, tlb_shootdown_init(TEST_MAX_CPUS));
    reset_mock_bsp_only(1);
}

static void case_ok_two_targets(void)
{
    TEST_SUITE("tlb_shootdown: two ready targets");
    reset_mock_bsp_only(3);
    percpu_data[1].online = 1; percpu_data[1].ipi_ready = 1;
    percpu_data[2].online = 1; percpu_data[2].ipi_ready = 1;
    ack_on_broadcast = 1;

    tlb_shootdown();

    assert_eq(tlb_mock_local_flushes, 1);
    assert_eq(mock_ipi_calls, 1);
    assert_eq(mock_ipi_vector, IPI_VECTOR_TLB);
    assert_eq(mock_ipi_mask, (uint64_t)(1UL << 1) | (1UL << 2));
    assert_eq(percpu_data[1].tlb_ack_gen, 1);
    assert_eq(percpu_data[2].tlb_ack_gen, 1);
    assert_false(panic_armed);
}

static void case_mask_excludes_unready_offline_self(void)
{
    TEST_SUITE("tlb_shootdown: target mask filter");
    reset_mock_bsp_only(4);
    percpu_data[1].online = 1; percpu_data[1].ipi_ready = 0;
    percpu_data[2].online = 0; percpu_data[2].ipi_ready = 1;
    percpu_data[3].online = 1; percpu_data[3].ipi_ready = 1;
    ack_on_broadcast = 1;

    tlb_shootdown();

    assert_eq(mock_ipi_mask, 1UL << 3);
    assert_eq(percpu_data[3].tlb_ack_gen, 1);
}

static void case_offline_ready_excluded(void)
{
    TEST_SUITE("tlb_shootdown: offline_ready_excluded");
    reset_mock_bsp_only(3);
    percpu_data[1].online = 0; percpu_data[1].ipi_ready = 1;
    percpu_data[2].online = 1; percpu_data[2].ipi_ready = 1;
    ack_on_broadcast = 1;

    tlb_shootdown();

    assert_eq(mock_ipi_mask, 1UL << 2);
    assert_eq(percpu_data[1].tlb_ack_gen, 0);
    assert_eq(percpu_data[2].tlb_ack_gen, 1);
    assert_false(panic_armed);
}

static void case_online_ipi_missing_excluded(void)
{
    TEST_SUITE("tlb_shootdown: online_ipi_missing_excluded");
    reset_mock_bsp_only(2);
    percpu_data[1].online = 1; percpu_data[1].ipi_ready = 0;
    ack_on_broadcast = 1;

    tlb_shootdown();

    assert_eq(mock_ipi_mask, 0);
    assert_eq(mock_ipi_calls, 0);
    assert_eq(tlb_mock_local_flushes, 1);
    assert_eq(percpu_data[1].tlb_ack_gen, 0);
    assert_false(panic_armed);
}

static void case_online_ipi_without_scheduler_included(void)
{
    TEST_SUITE("tlb_shootdown: online_ipi_without_scheduler_included");
    reset_mock_bsp_only(2);
    percpu_data[1].online = 1; percpu_data[1].ipi_ready = 1;
    percpu_data[1].scheduler_ok = 0;
    ack_on_broadcast = 1;

    tlb_shootdown();

    assert_eq(mock_ipi_mask, 1UL << 1);
    assert_eq(percpu_data[1].tlb_ack_gen, 1);
    assert_false(panic_armed);
}

static void case_unready_gen_defers_until_ready(void)
{
    TEST_SUITE("tlb_shootdown: unready CPU gen defers until ready");
    reset_mock_bsp_only(2);
    percpu_data[1].online = 1; percpu_data[1].ipi_ready = 0;
    ack_on_broadcast = 1;

    tlb_shootdown();

    assert_eq(mock_ipi_mask, 0);
    assert_eq(percpu_data[1].tlb_ack_gen, 0);
    assert_false(panic_armed);

    percpu_data[1].ipi_ready = 1;
    tlb_shootdown();
    assert_eq(mock_ipi_mask, 1UL << 1);
    assert_eq(percpu_data[1].tlb_ack_gen, 1);
    assert_false(panic_armed);

    tlb_shootdown();
    assert_eq(percpu_data[1].tlb_ack_gen, 2);
    assert_false(panic_armed);
}

static void case_single_cpu_no_broadcast(void)
{
    TEST_SUITE("tlb_shootdown: single CPU");
    reset_mock_bsp_only(1);
    ack_on_broadcast = 1;

    tlb_shootdown();

    assert_eq(mock_ipi_calls, 0);
    assert_eq(tlb_mock_local_flushes, 1);
    assert_eq(percpu_data[0].tlb_ack_gen, 1);
}

static void case_wraparound(void)
{
    TEST_SUITE("tlb_shootdown: uint32 gen wraparound");
    reset_mock_bsp_only(2);
    percpu_data[1].online = 1; percpu_data[1].ipi_ready = 1;
    percpu_data[1].tlb_ack_gen = UINT32_MAX;
    ack_on_broadcast = 1;

    tlb_shootdown();

    assert_eq(percpu_data[1].tlb_ack_gen, 0);
    assert_false(panic_armed);
}

static void case_timeout_fatal(void)
{
    TEST_SUITE("tlb_shootdown: timeout -> FATAL");
    reset_mock_bsp_only(2);
    percpu_data[1].online = 1; percpu_data[1].ipi_ready = 1;
    assert_true(EXPECT_PANIC(tlb_shootdown()));
    assert_false(panic_armed);
}

HOST_CASE(HOSTTEST_SUITE_ID, ok_two_targets, setup_serial, case_ok_two_targets, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, mask_excludes_unready_offline_self, setup_serial, case_mask_excludes_unready_offline_self, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, offline_ready_excluded, setup_serial, case_offline_ready_excluded, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, online_ipi_missing_excluded, setup_serial, case_online_ipi_missing_excluded, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, online_ipi_without_scheduler_included, setup_serial, case_online_ipi_without_scheduler_included, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, unready_gen_defers_until_ready, setup_serial, case_unready_gen_defers_until_ready, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, single_cpu_no_broadcast, setup_serial, case_single_cpu_no_broadcast, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, wraparound, setup_serial, case_wraparound, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, timeout_fatal, setup_serial, case_timeout_fatal, NULL);

/* ── Group 2: test_vmm_ack_wraparound ──────────────────────────────── */

static void reset_mock_all_online(int ncpus)
{
    memset(percpu_data, 0, sizeof(percpu_data));
    num_cpus = ncpus;
    tlb_mock_cycles = 0;
    tlb_mock_local_flushes = 0;
    mock_ipi_vector = 0;
    mock_ipi_mask = 0;
    mock_ipi_calls = 0;
    ack_on_broadcast = 0;
    panic_armed = 0;
    for (uint32_t i = 0; i < TEST_MAX_CPUS; i++) {
        percpu_data[i].cpu_id = i;
        percpu_data[i].online = 1;
        percpu_data[i].ipi_ready = 1;
    }
}

static void setup_wraparound(void)
{
    assert_eq(0, tlb_shootdown_init(TEST_MAX_CPUS));
    reset_mock_all_online(2);
}

static void case_wraparound_happy_path(void)
{
    TEST_SUITE("ack wraparound phase A: gen=UINT32_MAX -> 0, handler fires -> OK");
    reset_mock_all_online(2);
    percpu_data[1].tlb_ack_gen = UINT32_MAX;
    ack_on_broadcast = 1;

    tlb_shootdown();

    assert_eq(percpu_data[1].tlb_ack_gen, 0u);
    assert_eq(mock_ipi_calls, 1);
    assert_eq(mock_ipi_vector, IPI_VECTOR_TLB);
    assert_eq(mock_ipi_mask, (uint64_t)(1UL << 1));
    assert_false(panic_armed);
}

static void case_wraparound_stuck_handler_times_out(void)
{
    TEST_SUITE("ack wraparound phase B: gen=UINT32_MAX, handler stuck -> FATAL");
    reset_mock_all_online(2);
    percpu_data[1].tlb_ack_gen = UINT32_MAX;
    ack_on_broadcast = 0;

    int hit = EXPECT_PANIC(tlb_shootdown());

    assert_true(hit);
    assert_false(panic_armed);
    assert_eq(percpu_data[1].tlb_ack_gen, UINT32_MAX);
    assert_eq(mock_ipi_calls, 1);
}

static void case_brief_wraparound_sequence(void)
{
    TEST_SUITE("ack wraparound (brief verbatim): Phase A -> Phase B on same root");
    reset_mock_all_online(2);

    percpu_data[1].tlb_ack_gen = UINT32_MAX;
    ack_on_broadcast = 1;
    tlb_shootdown();
    assert_eq(percpu_data[1].tlb_ack_gen, 0u);
    assert_false(panic_armed);

    percpu_data[1].tlb_ack_gen = UINT32_MAX;
    ack_on_broadcast = 0;
    mock_ipi_calls = 0;

    int rc_hit = EXPECT_PANIC(tlb_shootdown());
    assert_true(rc_hit);
    assert_false(panic_armed);
    assert_eq(mock_ipi_calls, 1);
    assert_eq(percpu_data[1].tlb_ack_gen, UINT32_MAX);
}

HOST_CASE(HOSTTEST_SUITE_ID, wraparound_happy_path, setup_wraparound, case_wraparound_happy_path, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, wraparound_stuck_handler_times_out, setup_wraparound, case_wraparound_stuck_handler_times_out, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, brief_wraparound_sequence, setup_wraparound, case_brief_wraparound_sequence, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
