#ifndef _KERNEL_SCHED_CAPACITY_TYPES_H
#define _KERNEL_SCHED_CAPACITY_TYPES_H

/* Pure, minimal capacity metadata shared by scheduler and procfs without
 * pulling in <percpu/percpu.h> or <lib/cpumask.h>. */

#include <stdbool.h>
#include <stdint.h>

enum sched_cpu_tier {
    SCHED_CPU_TIER_SYM    = 0, /* Symmetric topology (min_cap == max_cap) */
    SCHED_CPU_TIER_LITTLE = 1, /* cap < 512  (e.g., Cortex-A520: 386) */
    SCHED_CPU_TIER_MID    = 2, /* 512 <= cap < 768 */
    SCHED_CPU_TIER_BIG    = 3, /* cap >= 768 (e.g., Cortex-A720: 1024) */
};

struct sched_cpu_capacity_info {
    uint32_t online;
    uint32_t capacity;
    uint32_t tier;
    uint32_t arch_id;
};

bool sched_is_asymmetric(void);
uint32_t sched_capacity_min(void);
uint32_t sched_capacity_max(void);
int sched_capacity_read_cpu(uint32_t cpu, struct sched_cpu_capacity_info *out);

#endif /* _KERNEL_SCHED_CAPACITY_TYPES_H */
