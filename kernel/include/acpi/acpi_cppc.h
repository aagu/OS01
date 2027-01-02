#ifndef _KERNEL_ACPI_CPPC_H
#define _KERNEL_ACPI_CPPC_H

/*
 * kernel/include/acpi/acpi_cppc.h — read-only uACPI _CPC metadata probe
 * (CPUFREQ-S0, Milestone 2)
 *
 * Strictly read-only on AArch64 when full AML is enabled: maps MADT GICC
 * entries to OS01 logical CPUs, evaluates ACPI0007 / legacy Processor _CPC
 * packages, records static frequency bounds and GAS address-space types, and
 * performs ZERO PCC shared-memory or doorbell writes.
 */

#include <stdbool.h>
#include <stdint.h>

#define ACPI_CPPC_MAX_CPUS 64U

struct acpi_cppc_cpu_meta {
    bool     valid;
    uint32_t cpu_id;
    uint32_t acpi_uid;
    uint32_t revision;
    uint32_t num_entries;
    uint32_t min_khz;
    uint32_t base_khz;
    uint32_t max_khz;
    uint32_t cpc_space; /* enum cpufreq_cpc_space */
};

#if defined(OS01_HAS_AML) && (OS01_HAS_AML != 0) && \
    !defined(UACPI_BAREBONES_MODE) && defined(__aarch64__)

int  acpi_cppc_probe(void);
bool acpi_cppc_available(void);
bool acpi_cppc_get_cpu(uint32_t cpu, struct acpi_cppc_cpu_meta *out);

#else

static inline int acpi_cppc_probe(void)
{
    return 0;
}

static inline bool acpi_cppc_available(void)
{
    return false;
}

static inline bool acpi_cppc_get_cpu(uint32_t cpu, struct acpi_cppc_cpu_meta *out)
{
    (void)cpu;
    (void)out;
    return false;
}

#endif

#endif /* _KERNEL_ACPI_CPPC_H */
