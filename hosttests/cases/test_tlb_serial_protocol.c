/* @os01-test
 * id: test_tlb_serial_protocol
 * layer: host
 * subsystem: intr
 * timing: strict
 * tier: nightly
 * link: tlb-serial-protocol
 * framework: none
 * scenarios: []
 */
#include "../mock/test_cpu_capacity.h"
/* hosttests/cases/test_tlb_serial_protocol.c — M2/M3 Task 12 Step 1 (TDD).
 *
 * Compiles the PRODUCTION kernel/memory/tlb.c against the host with the
 * preinclude mock/tlb_test_runtime.h short-circuiting percpu/spinlock/
 * mmu/cpu/ipi headers.  The test TU supplies percpu_data[], num_cpus,
 * the ipi_broadcast / arch_flush_tlb_all mocks and overrides the weak
 * tlb_shootdown_panic() hook with a longjmp capture.
 *
 * Cases:
 *   1. two ready targets: initiator flushes locally, broadcasts the
 *      ready∧¬self mask, and both targets' gens reach their snapshot →
 *      returns with no panic;
 *   2. not-ready / offline / self targets are excluded from the mask;
 *   3. single CPU: no IPI, local flush only;
 *   4. uint32 wraparound: target gen 0xFFFFFFFF → 0 satisfies the
 *      equality wait (the reason the wait is ==, never <=);
 *   5. timeout: no target acks → tlb_shootdown_panic FATAL (longjmp).
 */
#include <test_framework.h>
#include <stdint.h>
#include <setjmp.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

/* Shared mock surface (TEST_MAX_CPUS, percpu_t, spinlock/cycle/flush stubs).
 * Included explicitly here because the test TU does not preinclude it;
 * the production TU gets it via -include on the Makefile rule. */
#include "../mock/tlb_test_runtime.h"

/* Production declaration (memory/vmm.h is too heavy for the host mock);
 * keep the signature pinned here exactly as the kernel declares it. */
void tlb_shootdown(void);

/* ── Test-supplied mock state (tlb.c references these symbols) ── */
percpu_t percpu_data[TEST_MAX_CPUS];
uint32_t num_cpus = 1;
uint64_t tlb_mock_cycles = 0;
uint32_t tlb_mock_local_flushes = 0;

static uint32_t mock_ipi_vector;
static uint64_t mock_ipi_mask;
static int      mock_ipi_calls;
static int      ack_on_broadcast;   /* emulate handler running per target */

void *kzalloc(size_t sz) { return calloc(1, sz); }
void kfree(void *p) { free(p); }
int tlb_shootdown_init(uint32_t ncpus);

void ipi_broadcast(uint32_t vector, const cpumask_t *target_mask)
{
    uint64_t m = (target_mask && target_mask->bits) ? target_mask->bits[0] : 0ULL;
    mock_ipi_vector = vector;
    mock_ipi_mask = m;
    mock_ipi_calls++;
    if (ack_on_broadcast) {
        /* Emulates IPI delivery + per-target handler (unconditional
         * flush + gen bump).  The gen snapshot inside tlb_shootdown is
         * taken BEFORE this call, so host-side this is race-free. */
        for (uint32_t cpu = 0; cpu < 64u; cpu++)  /* single-word mask */
            if (m & (1UL << cpu))
                __atomic_fetch_add(&percpu_data[cpu].tlb_ack_gen, 1,
                                   __ATOMIC_RELEASE);
    }
}

/* Weak-hook override: longjmp capture (mirrors the EXPECT_VIOLATION
 * pattern in test_foundational_primitives.c). */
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
        _hit = 0;                       /* no FATAL captured */ \
    } else { \
        _hit = 1;                       /* FATAL captured */ \
    } \
    _hit; })

static void reset_mock(int ncpus)
{
    memset(percpu_data, 0, sizeof(percpu_data));
    num_cpus = ncpus;
    tlb_mock_cycles = 0;
    tlb_mock_local_flushes = 0;
    mock_ipi_vector = 0;
    mock_ipi_mask = 0;
    mock_ipi_calls = 0;
    ack_on_broadcast = 0;
    percpu_data[0].cpu_id = 0;
    percpu_data[0].online = 1;
    percpu_data[0].ipi_ready = 1;       /* initiator itself is ready */
}

static void case_ok_two_targets(void)
{
    TEST_SUITE("tlb_shootdown: two ready targets");
    reset_mock(3);
    percpu_data[1].online = 1; percpu_data[1].ipi_ready = 1;
    percpu_data[2].online = 1; percpu_data[2].ipi_ready = 1;
    ack_on_broadcast = 1;

    tlb_shootdown();

    assert_eq(tlb_mock_local_flushes, 1);   /* local flush happened */
    assert_eq(mock_ipi_calls, 1);
    assert_eq(mock_ipi_vector, IPI_VECTOR_TLB);
    assert_eq(mock_ipi_mask, (uint64_t)(1UL << 1) | (1UL << 2));
    assert_eq(percpu_data[1].tlb_ack_gen, 1);   /* snapshot+1 reached */
    assert_eq(percpu_data[2].tlb_ack_gen, 1);
    assert_false(panic_armed);
}

static void case_mask_excludes_unready_offline_self(void)
{
    TEST_SUITE("tlb_shootdown: target mask filter");
    reset_mock(4);
    percpu_data[1].online = 1; percpu_data[1].ipi_ready = 0; /* not ready */
    percpu_data[2].online = 0; percpu_data[2].ipi_ready = 1; /* offline  */
    percpu_data[3].online = 1; percpu_data[3].ipi_ready = 1; /* target   */
    ack_on_broadcast = 1;

    tlb_shootdown();

    assert_eq(mock_ipi_mask, 1UL << 3);
    assert_eq(percpu_data[3].tlb_ack_gen, 1);
}

/* M3.1 audit gate (Task 13; ipc-noready coverage as a hosttest — the
 * dedicated QEMU sub-mode was judged disproportionate, see
 * docs/memory/memory.md "vmm 变更调用链审计（M3.1 验收）"): a CPU that is
 * online but NOT yet ipi_ready is never targeted, so its ack generation
 * must be unchanged by the shootdown; once it publishes ipi_ready, the
 * NEXT shootdown targets it and bumps its gen exactly once. */

/* BOOT-1 Task 2: the three target-qualification states, named per the
 * plan.  The shootdown condition stays online ∧ ipi_ready ∧ ¬self —
 * scheduler_ok must NOT gate shootdown eligibility (an unadmitted but
 * IPI-ready aarch64 AP still services shared-page-table shootdowns). */

static void case_offline_ready_excluded(void)
{
    TEST_SUITE("tlb_shootdown: offline_ready_excluded");
    reset_mock(3);
    /* offline but ipi_ready: must NOT be targeted ... */
    percpu_data[1].online = 0; percpu_data[1].ipi_ready = 1;
    /* ...while a fully ready peer is. */
    percpu_data[2].online = 1; percpu_data[2].ipi_ready = 1;
    ack_on_broadcast = 1;

    tlb_shootdown();

    assert_eq(mock_ipi_mask, 1UL << 2);
    assert_eq(percpu_data[1].tlb_ack_gen, 0);    /* untouched */
    assert_eq(percpu_data[2].tlb_ack_gen, 1);
    assert_false(panic_armed);
}

static void case_online_ipi_missing_excluded(void)
{
    TEST_SUITE("tlb_shootdown: online_ipi_missing_excluded");
    reset_mock(2);
    percpu_data[1].online = 1; percpu_data[1].ipi_ready = 0;
    ack_on_broadcast = 1;

    tlb_shootdown();

    assert_eq(mock_ipi_mask, 0);                 /* no ready target */
    assert_eq(mock_ipi_calls, 0);                /* no IPI at all */
    assert_eq(tlb_mock_local_flushes, 1);        /* local flush still ran */
    assert_eq(percpu_data[1].tlb_ack_gen, 0);    /* untouched */
    assert_false(panic_armed);
}

static void case_online_ipi_without_scheduler_included(void)
{
    TEST_SUITE("tlb_shootdown: online_ipi_without_scheduler_included");
    reset_mock(2);
    /* IPI-only state: online ∧ ipi_ready but scheduler_ok == 0 — exactly
     * an unadmitted aarch64 AP that must still flush shared mappings. */
    percpu_data[1].online = 1; percpu_data[1].ipi_ready = 1;
    percpu_data[1].scheduler_ok = 0;
    ack_on_broadcast = 1;

    tlb_shootdown();

    assert_eq(mock_ipi_mask, 1UL << 1);          /* IS a target */
    assert_eq(percpu_data[1].tlb_ack_gen, 1);    /* acked exactly once */
    assert_false(panic_armed);
}

/* M3.1 audit gate continuation: unready-now means targeted-later. */
static void case_unready_gen_defers_until_ready(void)
{
    TEST_SUITE("tlb_shootdown: unready CPU gen defers until ready");
    reset_mock(2);
    percpu_data[1].online = 1; percpu_data[1].ipi_ready = 0; /* AP, not ready */
    ack_on_broadcast = 1;

    tlb_shootdown();

    /* Shootdown only waited on ready CPUs; the unready AP is untouched. */
    assert_eq(mock_ipi_mask, 0);                 /* no ready target: no IPI */
    assert_eq(percpu_data[1].tlb_ack_gen, 0);    /* gen unchanged */
    assert_false(panic_armed);

    /* AP publishes its IPI channel; the next shootdown must target it. */
    percpu_data[1].ipi_ready = 1;
    tlb_shootdown();
    assert_eq(mock_ipi_mask, 1UL << 1);
    assert_eq(percpu_data[1].tlb_ack_gen, 1);    /* first bump */
    assert_false(panic_armed);

    /* And a further shootdown bumps it again (gen+1 per shootdown). */
    tlb_shootdown();
    assert_eq(percpu_data[1].tlb_ack_gen, 2);
    assert_false(panic_armed);
}

static void case_single_cpu_no_broadcast(void)
{
    TEST_SUITE("tlb_shootdown: single CPU");
    reset_mock(1);
    ack_on_broadcast = 1;

    tlb_shootdown();

    assert_eq(mock_ipi_calls, 0);           /* empty mask → no IPI */
    assert_eq(tlb_mock_local_flushes, 1);   /* local flush still happens */
    assert_eq(percpu_data[0].tlb_ack_gen, 1);
}

static void case_wraparound(void)
{
    TEST_SUITE("tlb_shootdown: uint32 gen wraparound");
    reset_mock(2);
    percpu_data[1].online = 1; percpu_data[1].ipi_ready = 1;
    percpu_data[1].tlb_ack_gen = UINT32_MAX;    /* next ack wraps to 0 */
    ack_on_broadcast = 1;

    tlb_shootdown();

    /* The ==-wait (never <=) must accept gen 0 == snapshot+1 (mod 2^32). */
    assert_eq(percpu_data[1].tlb_ack_gen, 0);
    assert_false(panic_armed);
}

static void case_timeout_fatal(void)
{
    TEST_SUITE("tlb_shootdown: timeout → FATAL");
    reset_mock(2);
    percpu_data[1].online = 1; percpu_data[1].ipi_ready = 1;
    /* ack_on_broadcast == 0: no target acks → the wait must spin to the
     * deadline.  arch_cpu_pause() advances tlb_mock_cycles by 1e8 per
     * iteration (mock header), so TLB_SD_TIMEOUT_CYCLES (1e9) is
     * exhausted in ~10 wait-loop iterations. */
    assert_true(EXPECT_PANIC(tlb_shootdown()));
    assert_false(panic_armed);      /* hook disarmed by the capture */
}

int main(void)
{
    assert_eq(0, tlb_shootdown_init(TEST_MAX_CPUS));
    case_ok_two_targets();
    case_mask_excludes_unready_offline_self();
    case_offline_ready_excluded();
    case_online_ipi_missing_excluded();
    case_online_ipi_without_scheduler_included();
    case_unready_gen_defers_until_ready();
    case_single_cpu_no_broadcast();
    case_wraparound();
    case_timeout_fatal();

    printf("\n  tlbsp: total=%d passed=%d failed=%d\n",
           __test_stats.total, __test_stats.passed, __test_stats.failed);
    return __test_stats.failed > 0 ? 1 : 0;
}
