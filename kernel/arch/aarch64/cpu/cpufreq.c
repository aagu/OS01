/*
 * kernel/arch/aarch64/cpu/cpufreq.c — AArch64 cpufreq backend (CPUFREQ-S0)
 *
 * Defaults to backend="none" / state=unsupported until ACPI AML finishes
 * initializing; if acpi_cppc_probe() discovers valid _CPC metadata,
 * arch_cpufreq_on_acpi_ready() publishes CPUFREQ_STATIC_META per CPU.
 */

#include <acpi/acpi_cppc.h>
#include <arch/clocksource.h>
#include <arch/cpufreq.h>
#include <percpu/percpu.h>
#include <stdint.h>
#include <string.h>

static const char *s_backend_name = "none";

int arch_cpufreq_init(void)
{
    __atomic_store_n(&s_backend_name, "none", __ATOMIC_RELEASE);

    uint32_t cap = percpu_table_capacity();
    uint64_t now = arch_clocksource_read_ns();
    for (uint32_t cpu = 0; cpu < cap; ++cpu) {
        struct cpufreq_sample s;
        memset(&s, 0, sizeof(s));
        s.state      = CPUFREQ_UNSUPPORTED;
        s.reason     = CPUFREQ_REASON_BACKEND_UNAVAILABLE;
        s.source     = CPUFREQ_SOURCE_NONE;
        s.cpc_space  = CPUFREQ_CPC_SPACE_NONE;
        s.cpu_id     = cpu;
        s.sampled_ns = now;
        cpufreq_publish(cpu, &s);
    }
    return 0;
}

int arch_cpufreq_on_acpi_ready(void)
{
    if (!acpi_cppc_available())
        return 0;

    __atomic_store_n(&s_backend_name, "acpi_cppc", __ATOMIC_RELEASE);

    uint32_t cap = percpu_table_capacity();
    uint64_t now = arch_clocksource_read_ns();
    for (uint32_t cpu = 0; cpu < cap; ++cpu) {
        struct acpi_cppc_cpu_meta meta;
        struct cpufreq_sample s;
        memset(&s, 0, sizeof(s));
        s.cpu_id     = cpu;
        s.sampled_ns = now;

        if (acpi_cppc_get_cpu(cpu, &meta)) {
            s.min_khz   = meta.min_khz;
            s.base_khz  = meta.base_khz;
            s.max_khz   = meta.max_khz;
            s.state     = CPUFREQ_STATIC_META;
            s.reason    = (meta.cpc_space == CPUFREQ_CPC_SPACE_PCC)
                              ? CPUFREQ_REASON_CPC_PCC_ONLY
                              : CPUFREQ_REASON_CPC_META_ONLY;
            s.source    = CPUFREQ_SOURCE_ACPI_CPPC_META;
            s.cpc_space = meta.cpc_space;
        } else {
            s.state     = CPUFREQ_UNSUPPORTED;
            s.reason    = CPUFREQ_REASON_NO_CPC;
            s.source    = CPUFREQ_SOURCE_NONE;
            s.cpc_space = CPUFREQ_CPC_SPACE_NONE;
        }
        cpufreq_publish(cpu, &s);
    }
    return 0;
}

void arch_cpufreq_global_info(struct cpufreq_global_info *out)
{
    if (!out)
        return;
    out->backend_name  = __atomic_load_n(&s_backend_name, __ATOMIC_ACQUIRE);
    out->tsc_invariant = -1;
    out->arat          = -1;
}
