#ifndef KERNEL_ARCH_AARCH64_AP_IDLE_PLAN_H
#define KERNEL_ARCH_AARCH64_AP_IDLE_PLAN_H

/* Pure idle-storage geometry shared by the AP scheduler and its host
 * fixture (remove-nr-cpus P4 Task 10).  Kept free of kernel state so a
 * 65-core host fixture can exercise the exact alignment/ownership
 * contract the BSP applies before the first PSCI CPU_ON. */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <sched/task.h>   /* STACK_SIZE */

/* Lowest aligned union base inside a raw allocation of @raw_bytes. */
static inline uintptr_t aarch64_ap_idle_base(uintptr_t raw, size_t raw_bytes)
{
    uintptr_t aligned = (raw + STACK_SIZE - 1u) & ~(uintptr_t)(STACK_SIZE - 1u);
    if (aligned < raw || aligned + STACK_SIZE < aligned ||
        aligned + STACK_SIZE > raw + raw_bytes)
        return 0;
    return aligned;
}

/* A usable idle stack base is STACK_SIZE aligned and owns exactly the
 * [base, base + STACK_SIZE) range (task metadata included). */
static inline bool aarch64_ap_idle_base_ok(uintptr_t base)
{
    return base != 0 && (base & (uintptr_t)(STACK_SIZE - 1u)) == 0;
}

#endif
