#ifndef OS01_SCHED_CAPACITY_TEST_RUNTIME_H
#define OS01_SCHED_CAPACITY_TEST_RUNTIME_H

/* Minimal preinclude runtime for host-compiling kernel/sched/capacity.c
 * and kernel/arch/aarch64/cpu/capacity.c.
 *
 * Replaces only the per-CPU backing array, num_cpus, and klog sink;
 * the normalization, tier classification, MIDR table, placement, and
 * imbalance math run directly from production sources. */

#define OS01_HOST_TEST 1
#define _KERNEL_PERCPU_H
#define _KERNEL_LOG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct percpu {
    uint32_t cpu_id;
    uint32_t online;
    uint32_t scheduler_ok;
    uint32_t ipi_ready;
    uint32_t nr_running;
    uint32_t cpu_capacity;
    uint32_t cpu_arch_id;
} percpu_t;

extern percpu_t *percpu_data;
extern uint32_t num_cpus;

static inline uint32_t percpu_table_capacity(void)
{
    return num_cpus;
}

#define KLOG_MOD_SCHED 0
#define log_info(fmt, ...)       ((void)0)
#define klog_info(mod, fmt, ...) ((void)0)
#define klog_warn(mod, fmt, ...) ((void)0)
#define klog_err(mod, fmt, ...)  ((void)0)

#endif /* OS01_SCHED_CAPACITY_TEST_RUNTIME_H */
