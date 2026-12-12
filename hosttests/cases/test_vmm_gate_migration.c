/* hosttests/cases/test_vmm_gate_migration.c — remove-nr-cpus P3 Task 7.
 *
 * Compiles the REAL kernel/arch/aarch64/memory/vmm_gate.c (unmodified,
 * via mock/vmm_gate_test_runtime.h) against a 65-CPU fixture and pins
 * the §3.3.2 early-slot migration plus the §3.3.1 capacity-driven
 * high-CPU consumers:
 *
 *   1. arch_boot_direct_map_init() publishes the M1 root into the
 *      AARCH64_PT_EARLY_ROOTS static table BEFORE DTB parsing /
 *      num_cpus publication; the early table keeps its overflow
 *      violation semantics.
 *   2. aarch64_pt_registry_init(65) grows the registry to exactly
 *      2 * 65 + 8 = 138 slots and EVERY early-published root (the M1
 *      root included) stays findable by aarch64_pt_root_is_published().
 *   3. A second growth request to 2 * 66 + 8 = 140 migrates again with
 *      no root loss; ncpus == 0 fails closed (-EINVAL).
 *   4. On the 65-CPU fixture (dtb_cpu_count == 65, 66-slot percpu
 *      table): CPU 64 publishes ipi_ready through the single one-shot
 *      publication site, the user-mm runtime gate admits a CPU-64
 *      caller, and aarch64_user_pick_cpu() selects / affinity-masks
 *      CPU 64 — the pre-P3 fixed-capacity guards rejected all of these.
 *
 * The x86-side spawn admission (spawn_boot_target_allowed →
 * sched_pick_cpu_mask) is covered by the additional high-CPU cases in
 * test_sched_cpumask.c (same commit).
 *
 * Ordering: the registry cases run FIRST (pre-SMP), because
 * smp_starting_enter() is a one-way process-global latch.
 */
/* @os01-test
 * id: test_vmm_gate_migration
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: pr
 * link: vmm-gate-migration
 * scenarios: [sched.vmm_gate.migration]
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

#ifndef OS01_KERNEL_SRC
#error "OS01_KERNEL_SRC must be defined to the kernel source root"
#endif

/* ── 65-CPU fixture ───────────────────────────────────────────────
 * percpu_data layout mirrors mock/vmm_gate_test_runtime.h (the type
 * the production object was compiled against); the test owns the
 * definition so it can observe percpu_data[].ipi_ready on CPU 64.
 * 66 slots: 65 discovered CPUs plus one capacity edge. */
#define MIG_TOPOLOGY_CPUS  65u
#define MIG_TABLE_SLOTS     66u

typedef struct {
    uint64_t self, need_resched;
    uint32_t online, scheduler_ok;
    uint32_t ipi_ready, tlb_ack_gen;
} vmm_test_percpu_t;
static vmm_test_percpu_t mock_percpu_data[MIG_TABLE_SLOTS];
vmm_test_percpu_t *percpu_data = mock_percpu_data;

/* Settable caller CPU (the production gate object reads cpu_id()
 * through the mock in vmm_gate_test_runtime.h). */
uint32_t g_test_cpu_id = 0;

static uint32_t mock_cpu_count_val = MIG_TOPOLOGY_CPUS;
uint32_t num_cpus = MIG_TOPOLOGY_CPUS;
uint32_t percpu_table_capacity(void) { return MIG_TABLE_SLOTS; }
uint32_t dtb_cpu_count(void) { return mock_cpu_count_val; }
static uint32_t g_kfree_calls = 0;
void *kzalloc(size_t sz) { return calloc(1, sz); }
size_t kfree(void *p)
{
    if (p)
        g_kfree_calls++;
    free(p);
    return 0;
}

static bool mock_boot_creation_open;
bool sched_boot_creation_open(void) { return mock_boot_creation_open; }

/* Weak-default vmm_gate_violation override (the kernel default spins
 * forever). Mirrors test_foundational_primitives.c exactly. */
static jmp_buf viol_jb;
static int viol_armed;
void vmm_gate_violation(const char *reason)
{
    (void)reason;
    if (viol_armed) {
        viol_armed = 0;
        longjmp(viol_jb, 1);
    }
    fprintf(stderr, "vmm_gate_violation outside armed test\n");
    exit(2);
}

#define EXPECT_VIOLATION(stmt) __extension__ ({ \
    int _hit; \
    if (setjmp(viol_jb) == 0) { \
        viol_armed = 1; \
        stmt; \
        viol_armed = 0; \
        _hit = 0;                       /* violation did NOT fire */ \
    } else { \
        _hit = 1;                       /* captured */ \
    } \
    _hit; })

/* ── Case 1 + 2: early M1 root, growth migration, no root loss ──── */

static void case_registry_early_slot_and_growth(void)
{
    TEST_SUITE("case 1: M1 root published before num_cpus lands in the early table");

    assert_eq((uint32_t)AARCH64_PT_EARLY_ROOTS,
              aarch64_pt_registry_capacity());

    /* arch_boot_direct_map_init() shape: the M1 kernel root enters the
     * registry long before DTB parsing. */
    const uint64_t m1_root = 0x1000;
    assert_true(aarch64_pt_root_publish(m1_root));
    assert_true(aarch64_pt_root_is_published(&m1_root));

    TEST_SUITE("case 2: fill the early table -> overflow is a violation");
    for (uint32_t i = 1; i < AARCH64_PT_EARLY_ROOTS; i++) {
        uint64_t pa = 0x5000 + (uint64_t)i * 0x1000;
        assert_true(aarch64_pt_root_publish(pa));
    }
    assert_eq((unsigned)AARCH64_PT_EARLY_ROOTS,
              aarch64_pt_published_root_count());
    assert_true(EXPECT_VIOLATION(aarch64_pt_root_publish(0x21000)));

    TEST_SUITE("case 3: aarch64_pt_registry_init(65) -> 138 slots, M1 root survives");

    /* ncpus == 0 fails closed. */
    assert_eq(-EINVAL, aarch64_pt_registry_init(0));

    /* Grow for the approved 65-CPU topology: exactly 2 * 65 + 8.
     * The previous table was the static early_published_roots array,
     * so kfree must NOT be called on the first growth. */
    assert_eq(0, aarch64_pt_registry_init(MIG_TOPOLOGY_CPUS));
    assert_eq(2u * MIG_TOPOLOGY_CPUS + 8u, aarch64_pt_registry_capacity());
    assert_eq(0u, g_kfree_calls);

    /* The M1 root (and every early root) is still findable after the
     * table swap — the §3.3.2 migration contract. */
    assert_true(aarch64_pt_root_is_published(&m1_root));
    assert_eq((unsigned)AARCH64_PT_EARLY_ROOTS,
              aarch64_pt_published_root_count());
    for (uint32_t i = 1; i < AARCH64_PT_EARLY_ROOTS; i++) {
        uint64_t pa = 0x5000 + (uint64_t)i * 0x1000;
        assert_true(aarch64_pt_root_is_published(&pa));
    }

    /* The grown registry accepts roots the early table could not. */
    uint64_t late_root = 0x100000;
    assert_true(aarch64_pt_root_publish(late_root));
    assert_true(aarch64_pt_root_is_published(&late_root));

    /* Re-init with the same count reuses the table (idempotent). */
    assert_eq(0, aarch64_pt_registry_init(MIG_TOPOLOGY_CPUS));
    assert_eq(2u * MIG_TOPOLOGY_CPUS + 8u, aarch64_pt_registry_capacity());
    assert_true(aarch64_pt_root_is_published(&m1_root));

    /* Fill to the exact 138-slot capacity, then overflow again. */
    for (uint32_t i = 0;
         aarch64_pt_published_root_count() < 2u * MIG_TOPOLOGY_CPUS + 8u;
         i++) {
        uint64_t pa = 0x200000 + (uint64_t)i * 0x1000;
        if (!aarch64_pt_root_is_published(&pa))
            assert_true(aarch64_pt_root_publish(pa));
    }
    assert_eq(2u * MIG_TOPOLOGY_CPUS + 8u, aarch64_pt_published_root_count());
    assert_true(EXPECT_VIOLATION(aarch64_pt_root_publish(0x900000)));

    TEST_SUITE("case 4: a second growth request migrates again, no root loss");
    assert_eq(0, aarch64_pt_registry_init(MIG_TABLE_SLOTS));
    assert_eq(2u * MIG_TABLE_SLOTS + 8u, aarch64_pt_registry_capacity());
    assert_eq(1u, g_kfree_calls);
    assert_true(aarch64_pt_root_is_published(&m1_root));
    assert_true(aarch64_pt_root_is_published(&late_root));
    assert_eq(2u * MIG_TOPOLOGY_CPUS + 8u, aarch64_pt_published_root_count());
}

/* ── Case 5: 65-CPU fixture, CPU 64 runtime consumers ───────────── */

static void case_cpu64_runtime_consumers(void)
{
    TEST_SUITE("case 5: CPU 64 ipi_ready publication / user-mm gate / pick");

    /* Bring-up latch (one-way, process-global in vmm_gate.c). */
    smp_starting_enter();

    /* Every discovered CPU — CPU 64 included — publishes through the
     * single one-shot site; the pre-P3 fixed-capacity guard rejected
     * CPU 64 here. */
    for (uint32_t c = 0; c < MIG_TOPOLOGY_CPUS; c++)
        ipi_ready_publish_and_count(c);
    assert_eq(1u, mock_percpu_data[MIG_TOPOLOGY_CPUS - 1].ipi_ready);

    /* count == dtb_cpu_count: the M3 gate opens. */
    vmm_gate_check();

    /* User-mm runtime gate admits a CPU-64 caller once it is fully
     * ready; the BSP (scheduler_ok not yet published, no boot-creation
     * window) is still -EAGAIN. */
    for (uint32_t c = 0; c < MIG_TOPOLOGY_CPUS; c++)
        mock_percpu_data[c].online = 1;
    mock_percpu_data[MIG_TOPOLOGY_CPUS - 1].scheduler_ok = 1;

    g_test_cpu_id = MIG_TOPOLOGY_CPUS - 1;
    assert_eq(0, aarch64_user_mm_runtime_check());
    g_test_cpu_id = 0;
    assert_eq(-EAGAIN, aarch64_user_mm_runtime_check());

    /* pick_cpu: with CPU 64 the ONLY scheduler-ready CPU, the snapshot
     * contains exactly bit 64 and the round-robin picks 64. */
    cpumask_t picked_mask = {0};
    int picked = aarch64_user_pick_cpu(&picked_mask);
    assert_eq((int)(MIG_TOPOLOGY_CPUS - 1), picked);
    assert_true(cpumask_test(MIG_TOPOLOGY_CPUS - 1, &picked_mask));
    assert_true(cpumask_next(MIG_TOPOLOGY_CPUS - 1, &picked_mask) >=
                MIG_TOPOLOGY_CPUS);

    /* With every CPU ready the snapshot spans the whole topology —
     * bit 64 included (the high word of the dynamic mask). */
    for (uint32_t c = 0; c < MIG_TOPOLOGY_CPUS; c++)
        mock_percpu_data[c].scheduler_ok = 1;
    picked = aarch64_user_pick_cpu(&picked_mask);
    assert_true(picked >= 0 && (uint32_t)picked < MIG_TOPOLOGY_CPUS);
    assert_true(cpumask_test(0, &picked_mask));
    assert_true(cpumask_test(MIG_TOPOLOGY_CPUS - 1, &picked_mask));

    /* ...and the BSP is admitted too (the "x86 normal user creation"
     * contract shared by both architectures' spawn paths). */
    assert_eq(0, aarch64_user_mm_runtime_check());

    /* The runtime gate stays topology-bound: a caller beyond the
     * discovered set is -EOPNOTSUPP, not a crash. */
    g_test_cpu_id = MIG_TOPOLOGY_CPUS;   /* == 65: out of topology */
    assert_eq(-EOPNOTSUPP, aarch64_user_mm_runtime_check());
    g_test_cpu_id = 0;

    /* Bumping cpu_count past the allocated table capacity fails
     * closed instead of indexing off the end. */
    mock_cpu_count_val = MIG_TABLE_SLOTS + 1u;
    assert_eq(-EOPNOTSUPP, aarch64_user_mm_runtime_check());
    cpumask_t over_mask = {0};
    assert_eq(-EOPNOTSUPP, aarch64_user_pick_cpu(&over_mask));
    mock_cpu_count_val = MIG_TOPOLOGY_CPUS;

    /* Defensive: the gate is still open at the real topology. */
    vmm_gate_check();
}

int main(void)
{
    /* Registry cases MUST run first: they exercise the pre-SMP early
     * table; case 5 latches smp_starting permanently. */
    case_registry_early_slot_and_growth();
    case_cpu64_runtime_consumers();

    printf("\n%s: %d total, %d passed, %d failed\n", "test_vmm_gate_migration",
           __test_stats.total, __test_stats.passed, __test_stats.failed);
    return __test_stats.failed ? 1 : 0;
}
