#ifndef KERNEL_ARCH_AARCH64_AP_BOOT_PLAN_H
#define KERNEL_ARCH_AARCH64_AP_BOOT_PLAN_H

/* Pure, host-testable planning seams for the AArch64 AP start sequence
 * (remove-nr-cpus P4 Task 10 review fix).  The BSP's real
 * arch_smp_boot_aps() path uses these exact helpers, so the host fixture
 * exercises the production formulas and ordering rather than a copy. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <errno.h>

#include <arch/aarch64/boot_offsets.h>
#include <arch/aarch64/boot_layout.h>   /* AARCH64_BOOT_MAP_END */

/* One PMM 2 MiB frame carries the slot array + MPIDR table; a second
 * carries every AP boot stack at AARCH64_BOOT_STACK_SIZE stride. */
#define AARCH64_AP_META_FRAME_SIZE 0x200000u

static inline bool aarch64_ap_meta_fits(uint32_t cpu_count)
{
    if (cpu_count == 0u)
        return false;
    size_t slot_bytes = (size_t)cpu_count * AARCH64_BOOT_PERCPU_SIZE;
    size_t mpidr_bytes = (size_t)cpu_count * sizeof(uint64_t);
    size_t stack_bytes = (size_t)cpu_count * AARCH64_BOOT_STACK_SIZE;

    if (slot_bytes > AARCH64_AP_META_FRAME_SIZE)
        return false;
    if (mpidr_bytes > AARCH64_AP_META_FRAME_SIZE - slot_bytes)
        return false;
    if (stack_bytes > AARCH64_AP_META_FRAME_SIZE)
        return false;
    return true;
}

static inline uint64_t aarch64_ap_slot_pa(uint64_t slots_pa, uint32_t cpu)
{
    return slots_pa + (uint64_t)cpu * AARCH64_BOOT_PERCPU_SIZE;
}

static inline uint64_t aarch64_ap_mpidr_pa(uint64_t slots_pa, uint32_t cpu_count)
{
    size_t slot_bytes = (size_t)cpu_count * AARCH64_BOOT_PERCPU_SIZE;
    return slots_pa + (((uint64_t)slot_bytes + 7u) & ~UINT64_C(7));
}

static inline uint64_t aarch64_ap_stack_top_pa(uint64_t stacks_pa, uint32_t cpu)
{
    return stacks_pa + ((uint64_t)cpu + 1u) * AARCH64_BOOT_STACK_SIZE;
}

/* The AP reads these physical ranges with the MMU off, so they must lie
 * entirely inside the TTBR0 boot identity map. */
static inline bool aarch64_ap_identity_range_ok(uint64_t pa, uint64_t bytes)
{
    return pa <= AARCH64_BOOT_MAP_END &&
           bytes <= AARCH64_BOOT_MAP_END - pa;
}

/* The pre-PSCI start sequence: reserve AP scheduler storage, publish the
 * low-address boot metadata, and only then run the runner that may issue
 * CPU_ON.  A failure in the first two steps must leave boot_run/cpu_on
 * uncalled — the host fixture drives this with stubbed ops. */
struct aarch64_smp_start_ops {
    int (*storage_prepare)(uint32_t cpu_count);
    int (*publish)(void *ctx, uint32_t cpu_count);
    int (*boot_run)(void *ctx);
};

static inline int aarch64_smp_start_sequence(
    uint32_t cpu_count, const struct aarch64_smp_start_ops *ops, void *ctx)
{
    if (!ops || !ops->storage_prepare || !ops->publish || !ops->boot_run ||
        cpu_count == 0u)
        return -EINVAL;

    int rc = ops->storage_prepare(cpu_count);
    if (rc != 0)
        return rc < 0 ? rc : -ENOMEM;

    rc = ops->publish(ctx, cpu_count);
    if (rc != 0)
        return rc < 0 ? rc : -EINVAL;

    return ops->boot_run(ctx);
}

#endif
