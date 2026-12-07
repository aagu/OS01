/* @os01-test
 * id: test_aarch64_boot_desc
 * layer: host
 * subsystem: boot
 * timing: strict
 * tier: pr
 * link: aarch64-boot-desc
 * scenarios: [boot.aarch64.ap_boot_desc]
 */
/* hosttests/cases/test_aarch64_boot_desc.c — remove-nr-cpus P4 Task 10.
 *
 * Behavioural coverage of the low-address AP boot contract
 * (spec §3.4.2), using the PRODUCTION helpers the BSP calls:
 *   - aarch64_ap_boot_desc field offsets/size (assembly ABI);
 *   - aarch64_ap_meta_fits() capacity bounds and the
 *     aarch64_ap_slot_pa()/mpidr-pa/stack-top formulas, with every
 *     derived PA checked against the TTBR0 identity-map bound;
 *   - the aarch64_smp_start_sequence() seam: reservation/publish failure
 *     returns before the runner, so the stubbed CPU_ON counter is zero;
 *   - a 65-core fixture: CPU 64's idle stack is STACK_SIZE aligned and
 *     independently owned, and is admitted only after the gate opens with
 *     the frozen accepted bit set.
 *
 * The parts that cannot be host-linked are the MMIO/asm redistributor
 * and secondary_entry.S paths; they are exercised by the AArch64 QEMU
 * SMP leg (descriptor PA/VA values recorded in the guest serial log).
 */
#include "test_framework.h"
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <arch/aarch64/boot_layout.h>
#include <arch/aarch64/boot_percpu.h>
#include <arch/aarch64/ap_sched.h>
#include <arch/aarch64/ap_idle_plan.h>
#include <arch/aarch64/ap_boot_plan.h>

/* aarch64_ap_sched_admitted() reads the runtime CPU count. */
uint32_t num_cpus = 65;
uint32_t percpu_table_capacity(void) { return 65; }

/* ── start-sequence stubs ──────────────────────────────────────── */
static unsigned g_storage_calls, g_publish_calls, g_boot_run_calls,
                g_cpu_on_calls;
static int g_storage_rc, g_publish_rc, g_boot_rc;

static void reset_stubs(void)
{
    g_storage_calls = g_publish_calls = g_boot_run_calls = g_cpu_on_calls = 0;
    g_storage_rc = g_publish_rc = g_boot_rc = 0;
}

static int stub_storage_prepare(uint32_t cpu_count)
{
    (void)cpu_count;
    g_storage_calls++;
    return g_storage_rc;
}

static int stub_publish(void *ctx, uint32_t cpu_count)
{
    (void)ctx;
    (void)cpu_count;
    g_publish_calls++;
    return g_publish_rc;
}

static int stub_boot_run(void *ctx)
{
    (void)ctx;
    g_boot_run_calls++;
    g_cpu_on_calls++;        /* the runner is the only CPU_ON issuer */
    return g_boot_rc;
}

static const struct aarch64_smp_start_ops g_ops = {
    .storage_prepare = stub_storage_prepare,
    .publish = stub_publish,
    .boot_run = stub_boot_run,
};

TEST_FUNC(test_descriptor_offsets_and_production_ranges)
{
    assert_eq(AARCH64_AP_DESC_CPU_COUNT_OFF,
              offsetof(aarch64_ap_boot_desc_t, cpu_count));
    assert_eq(AARCH64_AP_DESC_MPIDR_TABLE_OFF,
              offsetof(aarch64_ap_boot_desc_t, mpidr_table_pa));
    assert_eq(AARCH64_AP_DESC_BOOT_PERCPU_OFF,
              offsetof(aarch64_ap_boot_desc_t, boot_percpu_pa));
    assert_eq(AARCH64_AP_DESC_BOOT_STACKS_OFF,
              offsetof(aarch64_ap_boot_desc_t, boot_stacks_pa));
    assert_eq(AARCH64_AP_DESC_PERCPU_DATA_VA_OFF,
              offsetof(aarch64_ap_boot_desc_t, percpu_data_va));
    assert_eq(AARCH64_AP_DESC_RUNTIME_TTBR1_OFF,
              offsetof(aarch64_ap_boot_desc_t, runtime_ttbr1_pa));
    assert_eq(AARCH64_AP_DESC_SIZE, sizeof(aarch64_ap_boot_desc_t));
    assert_eq(AARCH64_BOOT_PERCPU_SIZE, sizeof(aarch64_boot_percpu_t));

    /* Frame capacity bounds come from the production predicate. */
    assert_true(aarch64_ap_meta_fits(1));
    assert_true(aarch64_ap_meta_fits(65));
    assert_false(aarch64_ap_meta_fits(0));
    assert_false(aarch64_ap_meta_fits(513));   /* 513 stacks > 2 MiB */

    /* Production address formulas. */
    const uint64_t slots_pa = 0x40200000u;
    const uint64_t stacks_pa = slots_pa + AARCH64_AP_META_FRAME_SIZE;
    uint64_t mpidr_pa = aarch64_ap_mpidr_pa(slots_pa, 65);
    uint64_t last_slot_pa = aarch64_ap_slot_pa(slots_pa, 64);
    uint64_t stack_top64 = aarch64_ap_stack_top_pa(stacks_pa, 64);

    assert_eq(slots_pa, aarch64_ap_slot_pa(slots_pa, 0));
    assert_eq(last_slot_pa + AARCH64_BOOT_PERCPU_SIZE, mpidr_pa);
    assert_eq(stacks_pa + 65u * AARCH64_BOOT_STACK_SIZE, stack_top64);
    assert_eq(0, stack_top64 & 0xfffu);

    assert_true(aarch64_ap_identity_range_ok(
        slots_pa, (uint64_t)65u * AARCH64_BOOT_PERCPU_SIZE));
    assert_true(aarch64_ap_identity_range_ok(
        mpidr_pa, (uint64_t)65u * sizeof(uint64_t)));
    assert_true(aarch64_ap_identity_range_ok(
        stacks_pa, (uint64_t)65u * AARCH64_BOOT_STACK_SIZE));

    /* A range crossing the map end is rejected. */
    assert_false(aarch64_ap_identity_range_ok(
        AARCH64_BOOT_MAP_END - 4096u, 8192u));
    assert_false(aarch64_ap_identity_range_ok(
        AARCH64_BOOT_MAP_END + 4096u, 4096u));
}

TEST_FUNC(test_start_sequence_failure_never_reaches_cpu_on)
{
    /* Storage reservation failure: no publication, no runner/CPU_ON. */
    reset_stubs();
    g_storage_rc = -ENOMEM;
    int rc = aarch64_smp_start_sequence(65, &g_ops, NULL);
    assert_eq(-ENOMEM, rc);
    assert_eq(1, g_storage_calls);
    assert_eq(0, g_publish_calls);
    assert_eq(0, g_boot_run_calls);
    assert_eq(0, g_cpu_on_calls);

    /* Publication failure: still no runner/CPU_ON. */
    reset_stubs();
    g_publish_rc = -EIO;
    rc = aarch64_smp_start_sequence(65, &g_ops, NULL);
    assert_eq(-EIO, rc);
    assert_eq(1, g_publish_calls);
    assert_eq(0, g_boot_run_calls);
    assert_eq(0, g_cpu_on_calls);

    /* Success: the runner (and only then CPU_ON) runs once. */
    reset_stubs();
    rc = aarch64_smp_start_sequence(65, &g_ops, NULL);
    assert_eq(0, rc);
    assert_eq(1, g_boot_run_calls);
    assert_eq(1, g_cpu_on_calls);

    /* Invalid input never calls anything. */
    reset_stubs();
    assert_eq(-EINVAL, aarch64_smp_start_sequence(0, &g_ops, NULL));
    assert_eq(-EINVAL, aarch64_smp_start_sequence(65, NULL, NULL));
    assert_eq(0, g_storage_calls + g_publish_calls + g_boot_run_calls);
}

TEST_FUNC(test_cpu64_idle_stack_alignment_and_ownership)
{
    enum { NCPUS = 65 };
    void *raw[NCPUS];
    uintptr_t base[NCPUS];
    memset(raw, 0, sizeof(raw));
    memset(base, 0, sizeof(base));

    for (uint32_t cpu = 65 - 8; cpu < NCPUS; cpu++) {
        /* Deliberately misalign the raw block to force real alignment;
         * one extra STACK_SIZE of slack is exactly what the BSP reserves. */
        raw[cpu] = malloc(2u * STACK_SIZE + 1u);
        assert_true(raw[cpu] != NULL);
        if (!raw[cpu]) continue;
        uintptr_t r = (uintptr_t)raw[cpu] + (cpu & 7u);
        base[cpu] = aarch64_ap_idle_base(r, 2u * STACK_SIZE);
        assert_true(aarch64_ap_idle_base_ok(base[cpu]));
        assert_true((base[cpu] & (uintptr_t)(STACK_SIZE - 1u)) == 0);
        assert_true(base[cpu] >= r);
        assert_true(base[cpu] + STACK_SIZE <= r + 2u * STACK_SIZE);
    }

    assert_true(base[64] != 0);
    assert_true(base[64] != base[63]);
    assert_true(base[64] + STACK_SIZE <= base[63] ||
                base[63] + STACK_SIZE <= base[64]);

    /* A truncated allocation cannot yield a valid STACK_SIZE-aligned
     * union: this is the shape a failed reservation takes. */
    void *small = malloc(STACK_SIZE / 2);
    assert_true(small != NULL);
    if (small) {
        assert_eq(0, aarch64_ap_idle_base((uintptr_t)small, STACK_SIZE / 2));
        free(small);
    }

    for (uint32_t cpu = 65 - 8; cpu < NCPUS; cpu++)
        free(raw[cpu]);
}

TEST_FUNC(test_cpu64_admission_requires_gate_and_ack)
{
    cpumask_t accepted = { .bits = NULL };
    uint64_t bits[2] = { 0, 0 };
    accepted.bits = bits;

    /* CPU 64 ACKed, CPU 7 ACKed, CPU 63 not. */
    bits[0] = (UINT64_C(1) << 7);
    bits[1] = (UINT64_C(1) << 0);

    assert_true(!aarch64_ap_sched_admitted(0, &accepted, 7));
    assert_true(!aarch64_ap_sched_admitted(0, &accepted, 64));
    assert_true(aarch64_ap_sched_admitted(1, &accepted, 7));
    assert_true(aarch64_ap_sched_admitted(1, &accepted, 64));
    assert_true(!aarch64_ap_sched_admitted(1, &accepted, 63));
    assert_true(!aarch64_ap_sched_admitted(1, &accepted, 65));

    assert_true(!aarch64_ap_sched_admitted(1, NULL, 64));
    cpumask_t empty = { .bits = NULL };
    assert_true(!aarch64_ap_sched_admitted(1, &empty, 0));
}

TEST_LIST_BEGIN
    TEST_ENTRY(test_descriptor_offsets_and_production_ranges),
    TEST_ENTRY(test_start_sequence_failure_never_reaches_cpu_on),
    TEST_ENTRY(test_cpu64_idle_stack_alignment_and_ownership),
    TEST_ENTRY(test_cpu64_admission_requires_gate_and_ack),
TEST_LIST_END

int main(void)
{
    TEST_SUITE("aarch64-boot-desc");
    RUN_ALL_TESTS();
    return __test_stats.failed > 0 ? 1 : 0;
}
