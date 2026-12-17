/* hosttests/cases/test_aarch64_mm_quiesce.c
 *
 * Host unit tests for the PRODUCTION AArch64 cross-core IPI mm/TLB quiesce
 * engine (kernel/arch/aarch64/memory/user_mm_quiesce.c) and refcounted
 * PT root registry (kernel/arch/aarch64/memory/vmm_gate.c).
 *
 * Covers:
 *   1. Refcounted aarch64_pt_root_acquire/release vs idempotent
 *      publish/unpublish_local (multi-CPU refs=2 -> 1 -> 0, registry growth
 *      preserving refs with a single kfree).
 *   2. Fast path (0 remote holders -> 0 IPIs, aarch64_asid_tlbi(asid) invoked).
 *   3. Cross-core IPI path (CPU 1 & CPU 3 hold root_pa, CPU 2 holds another
 *      root -> target mask == {1, 3}, SGI 5 handler detaches remote roots,
 *      sets need_resched, advances ack_gen including uint32 wrap-around,
 *      aarch64_asid_tlbi(asid) invoked).
 *   4. Fail-closed paths (local TTBR0 == root_pa -> -EBUSY; IRQ-masked with
 *      remote holders -> -EBUSY; uninitialized quiesce -> -EBUSY; non-formal
 *      published root still busy after IPI -> -EBUSY; root_pa == 0 -> -EINVAL).
 *   5. Timeout path (remote CPU fails to ACK -> vmm_gate_violation fired with
 *      IRQs masked and mm_quiesce_lock unlocked).
 */
/* @os01-test
 * id: test_aarch64_mm_quiesce
 * layer: host
 * subsystem: memory
 * timing: strict
 * tier: pr
 * link: aarch64-mm-quiesce
 * scenarios: [memory.aarch64.mm_quiesce]
 */

#include <test_framework.h>
#include <errno.h>
#include <stdint.h>
#include <stdbool.h>
#include <setjmp.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include <arch/aarch64/vmm_gate.h>
#include <lib/cpumask.h>

#define TEST_MAX_CPUS 8u
#define TEST_KERNEL_ROOT_PA 0x000040000000ULL

static percpu_t mock_percpu[TEST_MAX_CPUS];
percpu_t *percpu_data = mock_percpu;
uint32_t num_cpus = 4u;
uint32_t g_test_cpu_id = 0u;
bool g_test_irqs_disabled = false;

uint32_t percpu_table_capacity(void) { return TEST_MAX_CPUS; }
uint32_t dtb_cpu_count(void) { return num_cpus; }

static uint32_t g_kfree_calls = 0;
void *kzalloc(size_t sz) { return calloc(1, sz); }
size_t kfree(void *p)
{
    if (p)
        g_kfree_calls++;
    free(p);
    return 0;
}

bool sched_boot_creation_open(void) { return true; }

/* Simulated per-CPU TTBR0 register */
static uint64_t mock_ttbr0_pa[TEST_MAX_CPUS];

uint64_t aarch64_mm_quiesce_test_read_ttbr0_pa(void)
{
    return mock_ttbr0_pa[cpu_id()];
}

/* Mock TLBI tracker */
static uint32_t g_tlbi_calls = 0;
static uint8_t  g_last_tlbi_asid = 0;

void aarch64_asid_tlbi(uint8_t asid)
{
    g_tlbi_calls++;
    g_last_tlbi_asid = asid;
}

/* Mock restore_kernel_root: mirrors production user_task.c behavior on the
 * current CPU (switch TTBR0 to kernel root, release old root from vmm_gate,
 * clear user_live_*). */
static uint32_t g_restore_calls = 0;

void aarch64_user_restore_kernel_root(void)
{
    uint32_t c = cpu_id();
    uint64_t old_pa = mock_percpu[c].user_live_root_pa;
    uint8_t old_is_user = mock_percpu[c].user_live_root_is_user;

    g_restore_calls++;
    mock_ttbr0_pa[c] = TEST_KERNEL_ROOT_PA;
    if (old_is_user && old_pa != 0)
        aarch64_pt_root_release(old_pa);
    mock_percpu[c].user_live_root_is_user = 0;
    mock_percpu[c].user_live_root_pa = TEST_KERNEL_ROOT_PA;
    mock_percpu[c].user_live_ttbr0 = TEST_KERNEL_ROOT_PA;
    mock_percpu[c].user_live_asid = 0;
}

/* Mock IPI broadcast: records target mask and optionally delivers SGI 5
 * synchronously to each target CPU (unless g_ipi_drop_ack is set for timeout). */
static uint32_t g_ipi_calls = 0;
static uint8_t  g_last_ipi_vector = 0;
static uint32_t g_last_ipi_mask_bits = 0;
static bool     g_ipi_deliver = true;

void ipi_broadcast(uint8_t vector, const cpumask_t *targets)
{
    g_ipi_calls++;
    g_last_ipi_vector = vector;
    g_last_ipi_mask_bits = 0;

    uint32_t saved_cpu = g_test_cpu_id;
    uint32_t c;
    for_each_cpu(c, targets) {
        if (c < 32u)
            g_last_ipi_mask_bits |= (1u << c);
        if (g_ipi_deliver) {
            g_test_cpu_id = c;
            aarch64_mm_quiesce_sgi_handler(5u, 0, NULL);
        }
    }
    g_test_cpu_id = saved_cpu;
}

/* Violation trap hook */
static jmp_buf viol_jb;
static int viol_armed = 0;
static bool g_viol_irqs_disabled_at_hit = false;
static bool g_viol_lock_unlocked_at_hit = false;
static const char *g_viol_reason = NULL;

void vmm_gate_violation(const char *reason)
{
    g_viol_reason = reason;
    g_viol_irqs_disabled_at_hit = arch_irqs_disabled();
    g_viol_lock_unlocked_at_hit = aarch64_mm_quiesce_test_lock_is_unlocked();
    if (viol_armed) {
        viol_armed = 0;
        longjmp(viol_jb, 1);
    }
    fprintf(stderr, "vmm_gate_violation outside armed test: %s\n",
            reason ? reason : "(null)");
    exit(2);
}

#define EXPECT_VIOLATION(stmt) __extension__ ({ \
    int _hit; \
    if (setjmp(viol_jb) == 0) { \
        viol_armed = 1; \
        stmt; \
        viol_armed = 0; \
        _hit = 0; \
    } else { \
        _hit = 1; \
    } \
    _hit; })

static void reset_fixture(uint32_t ncpus)
{
    memset(mock_percpu, 0, sizeof(mock_percpu));
    num_cpus = ncpus;
    g_test_cpu_id = 0;
    g_test_irqs_disabled = false;
    g_tlbi_calls = 0;
    g_last_tlbi_asid = 0;
    g_restore_calls = 0;
    g_ipi_calls = 0;
    g_last_ipi_vector = 0;
    g_last_ipi_mask_bits = 0;
    g_ipi_deliver = true;
    for (uint32_t c = 0; c < TEST_MAX_CPUS; c++) {
        mock_percpu[c].online = (c < ncpus) ? 1u : 0u;
        mock_percpu[c].ipi_ready = (c < ncpus) ? 1u : 0u;
        mock_percpu[c].user_live_root_pa = TEST_KERNEL_ROOT_PA;
        mock_percpu[c].user_live_ttbr0 = TEST_KERNEL_ROOT_PA;
        mock_percpu[c].user_live_root_is_user = 0;
        mock_percpu[c].need_resched = 0;
        mock_ttbr0_pa[c] = TEST_KERNEL_ROOT_PA;
    }
}

static void attach_remote_user_root(uint32_t cpu, uint64_t root_pa, uint8_t asid)
{
    assert_true(aarch64_pt_root_acquire(root_pa));
    mock_ttbr0_pa[cpu] = root_pa;
    mock_percpu[cpu].user_live_root_pa = root_pa;
    mock_percpu[cpu].user_live_ttbr0 = root_pa | ((uint64_t)asid << 48);
    mock_percpu[cpu].user_live_asid = asid;
    mock_percpu[cpu].user_live_root_is_user = 1;
}

/* ── Suite 1: Refcounted registry & growth migration ──────────── */

static void suite_refcounted_registry(void)
{
    reset_fixture(4u);

    const uint64_t root_a = 0x50001000ULL;
    const uint64_t root_b = 0x50002000ULL;

    /* Multi-CPU acquire: refs = 0 -> 1 -> 2 */
    assert_true(aarch64_pt_root_acquire(root_a));
    assert_true(aarch64_pt_root_is_published(&root_a));
    assert_true(aarch64_pt_root_acquire(root_a));
    assert_true(aarch64_pt_root_is_published(&root_a));

    /* Idempotent publish on already-acquired root must preserve refs == 2 */
    assert_true(aarch64_pt_root_publish(root_a));
    assert_true(aarch64_pt_root_publish(root_b));
    assert_true(aarch64_pt_root_is_published(&root_b));

    /* Grow registry from early static table (16 slots) -> 24 slots (0 kfree) */
    g_kfree_calls = 0;
    assert_eq(aarch64_pt_registry_init(8u), 0);
    assert_eq(g_kfree_calls, 0u);
    assert_true(aarch64_pt_root_is_published(&root_a));
    assert_true(aarch64_pt_root_is_published(&root_b));

    /* Second growth (24 -> 40 slots): single kfree for the single struct array */
    assert_eq(aarch64_pt_registry_init(16u), 0);
    assert_eq(g_kfree_calls, 1u);
    assert_true(aarch64_pt_root_is_published(&root_a));
    assert_true(aarch64_pt_root_is_published(&root_b));

    /* Release root_a once: refs 2 -> 1, must STILL be published */
    aarch64_pt_root_release(root_a);
    assert_true(aarch64_pt_root_is_published(&root_a));

    /* Release root_a second time: refs 1 -> 0, must be unpublished */
    aarch64_pt_root_release(root_a);
    assert_false(aarch64_pt_root_is_published(&root_a));

    /* Force unpublish_local on root_b clears immediately */
    aarch64_pt_root_unpublish_local(root_b);
    assert_false(aarch64_pt_root_is_published(&root_b));
}

/* ── Suite 2: Fast path (0 remote holders) ────────────────────── */

static void suite_fast_path(void)
{
    reset_fixture(4u);
    aarch64_mm_quiesce_test_reset();
    assert_eq(aarch64_mm_quiesce_init(4u), 0);

    const uint64_t root_pa = 0x51001000ULL;
    /* Caller on CPU 0 has already detached TTBR0 and released root_pa */
    assert_false(aarch64_pt_root_is_published(&root_pa));

    int rc = aarch64_mm_quiesce_root(root_pa, 17u);
    assert_eq(rc, 0);
    assert_eq(g_ipi_calls, 0u);
    assert_eq(g_tlbi_calls, 1u);
    assert_eq(g_last_tlbi_asid, 17u);
    assert_true(aarch64_mm_quiesce_test_lock_is_unlocked());
}

/* ── Suite 3: Cross-core IPI path & uint32 wrap-around ────────── */

static void suite_cross_core_ipi_and_wraparound(void)
{
    reset_fixture(4u);
    aarch64_mm_quiesce_test_reset();
    assert_eq(aarch64_mm_quiesce_init(4u), 0);

    const uint64_t target_root = 0x52001000ULL;
    const uint64_t other_root  = 0x52002000ULL;

    /* CPU 0 is requester (already detached).
     * CPU 1 and CPU 3 hold target_root; CPU 2 holds other_root. */
    attach_remote_user_root(1u, target_root, 23u);
    attach_remote_user_root(2u, other_root,  24u);
    attach_remote_user_root(3u, target_root, 23u);

    /* Prime ack_gen on CPU 1 at UINT32_MAX to exercise uint32 wrap-around */
    aarch64_mm_quiesce_test_set_ack_gen(1u, 0xFFFFFFFFu);
    aarch64_mm_quiesce_test_set_ack_gen(3u, 0x7FFFFFFFu);

    int rc = aarch64_mm_quiesce_root(target_root, 23u);
    assert_eq(rc, 0);

    /* Exactly one IPI broadcast targeting {CPU 1, CPU 3} only */
    assert_eq(g_ipi_calls, 1u);
    assert_eq(g_last_ipi_vector, (uint8_t)AARCH64_IPI_VECTOR_MM_QUIESCE);
    assert_eq(g_last_ipi_mask_bits, (1u << 1) | (1u << 3));

    /* Both remote holders detached, kernel root restored, need_resched set */
    assert_eq(g_restore_calls, 2u);
    assert_eq(mock_percpu[1].user_live_root_is_user, 0u);
    assert_eq(mock_percpu[1].need_resched, 1ULL);
    assert_eq(mock_ttbr0_pa[1], TEST_KERNEL_ROOT_PA);
    assert_eq(mock_percpu[3].user_live_root_is_user, 0u);
    assert_eq(mock_percpu[3].need_resched, 1ULL);
    assert_eq(mock_ttbr0_pa[3], TEST_KERNEL_ROOT_PA);

    /* CPU 2 (unrelated root) untouched */
    assert_eq(mock_percpu[2].user_live_root_is_user, 1u);
    assert_eq(mock_percpu[2].user_live_root_pa, other_root);
    assert_eq(mock_percpu[2].need_resched, 0ULL);
    assert_true(aarch64_pt_root_is_published(&other_root));

    /* target_root no longer published; wrap-around ack_gen incremented */
    assert_false(aarch64_pt_root_is_published(&target_root));
    assert_eq(aarch64_mm_quiesce_test_get_ack_gen(1u), 0u);
    assert_eq(aarch64_mm_quiesce_test_get_ack_gen(3u), 0x80000000u);

    /* Inner-shareable ASID TLBI fired once with target ASID */
    assert_eq(g_tlbi_calls, 1u);
    assert_eq(g_last_tlbi_asid, 23u);
    assert_true(aarch64_mm_quiesce_test_lock_is_unlocked());

    /* Cleanup other_root */
    aarch64_pt_root_release(other_root);
    assert_false(aarch64_pt_root_is_published(&other_root));
}

/* ── Suite 4: Fail-closed paths ───────────────────────────────── */

static void suite_fail_closed_paths(void)
{
    reset_fixture(4u);
    aarch64_mm_quiesce_test_reset();

    const uint64_t root_pa = 0x53001000ULL;

    /* 4a. root_pa == 0 -> -EINVAL */
    assert_eq(aarch64_mm_quiesce_root(0, 1u), -EINVAL);

    /* 4b. Uninitialized quiesce with remote holder -> -EBUSY */
    attach_remote_user_root(1u, root_pa, 31u);
    assert_eq(aarch64_mm_quiesce_root(root_pa, 31u), -EBUSY);
    assert_eq(g_ipi_calls, 0u);
    assert_eq(g_tlbi_calls, 0u);

    /* Initialize quiesce engine */
    assert_eq(aarch64_mm_quiesce_init(4u), 0);

    /* 4c. Local TTBR0 still points to root_pa -> -EBUSY */
    mock_ttbr0_pa[0] = root_pa;
    assert_eq(aarch64_mm_quiesce_root(root_pa, 31u), -EBUSY);
    assert_eq(g_ipi_calls, 0u);
    mock_ttbr0_pa[0] = TEST_KERNEL_ROOT_PA;

    /* 4d. Caller has IRQs masked while remote holder exists -> -EBUSY */
    g_test_irqs_disabled = true;
    assert_eq(aarch64_mm_quiesce_root(root_pa, 31u), -EBUSY);
    assert_eq(g_ipi_calls, 0u);
    g_test_irqs_disabled = false;

    /* 4e. Non-formal / leaked extra ref keeps root published after IPI -> -EBUSY */
    assert_true(aarch64_pt_root_acquire(root_pa)); /* extra ref not owned by any CPU */
    assert_eq(aarch64_mm_quiesce_root(root_pa, 31u), -EBUSY);
    assert_eq(g_ipi_calls, 1u);
    assert_eq(g_tlbi_calls, 0u);
    assert_true(aarch64_pt_root_is_published(&root_pa));
    assert_true(aarch64_mm_quiesce_test_lock_is_unlocked());

    /* Release the leaked ref -> subsequent quiesce succeeds via fast path */
    aarch64_pt_root_release(root_pa);
    assert_eq(aarch64_mm_quiesce_root(root_pa, 31u), 0);
    assert_eq(g_tlbi_calls, 1u);
}

/* ── Suite 5: Timeout path ────────────────────────────────────── */

static void suite_timeout_path(void)
{
    reset_fixture(4u);
    aarch64_mm_quiesce_test_reset();
    assert_eq(aarch64_mm_quiesce_init(4u), 0);

    const uint64_t root_pa = 0x54001000ULL;
    attach_remote_user_root(2u, root_pa, 42u);

    /* Drop IPI delivery so CPU 2 never ACKs */
    g_ipi_deliver = false;
    g_viol_irqs_disabled_at_hit = false;
    g_viol_lock_unlocked_at_hit = false;
    g_viol_reason = NULL;

    int hit = EXPECT_VIOLATION((void)aarch64_mm_quiesce_root(root_pa, 42u));
    assert_eq(hit, 1);
    assert_eq(g_ipi_calls, 1u);
    assert_eq(g_last_ipi_mask_bits, (1u << 2));
    assert_true(g_viol_irqs_disabled_at_hit);
    assert_true(g_viol_lock_unlocked_at_hit);
    assert_true(g_viol_reason != NULL);
    assert_eq(g_tlbi_calls, 0u);

    /* Clean up */
    aarch64_pt_root_release(root_pa);
    aarch64_mm_quiesce_test_reset();
}

int main(void)
{
    TEST_SUITE("aarch64_mm_quiesce: refcounted registry");
    suite_refcounted_registry();
    TEST_SUITE("aarch64_mm_quiesce: fast path");
    suite_fast_path();
    TEST_SUITE("aarch64_mm_quiesce: cross-core IPI & wrap-around");
    suite_cross_core_ipi_and_wraparound();
    TEST_SUITE("aarch64_mm_quiesce: fail-closed paths");
    suite_fail_closed_paths();
    TEST_SUITE("aarch64_mm_quiesce: timeout path");
    suite_timeout_path();
    TEST_RESULTS(); return __test_stats.failed ? 1 : 0;
}
