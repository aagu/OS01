/*
 * kernel/driver/cpufreq.c — arch-neutral read-only CPU frequency cache + weak defaults
 *
 * Mirrors kernel/driver/thermal.c:
 * - Per-CPU cache array allocated dynamically for published num_cpus.
 * - One leaf spinlock_T (irqsave) per CPU slot; group publish and group copy.
 * - Read-side staleness demotion (3s) applies ONLY to CPUFREQ_OK;
 *   CPUFREQ_STATIC_META (static ACPI _CPC capabilities) is exempt.
 * - Weak backend defaults return unsupported/backend_unavailable/"none" and
 *   no-op arch_cpufreq_tick() so both x86_64 and aarch64 link cleanly.
 */

#include <arch/cpufreq.h>
#include <arch/spinlock.h>
#include <arch/clocksource.h>
#include <percpu/percpu.h>
#include <memory/slab.h>
#include <errno.h>
#include <subsys/subsys.h>

#include <string.h>

struct cpufreq_cache_entry {
    spinlock_T            lock;   /* strict leaf lock (irqsave) */
    struct cpufreq_sample sample;
};

static struct cpufreq_cache_entry *s_cache;
static uint32_t                    s_cache_capacity;
static uint32_t                    s_cpufreq_ready;

__attribute__((weak)) int arch_cpufreq_init(void)
{
    return 0;
}

__attribute__((weak)) int arch_cpufreq_on_acpi_ready(void)
{
    return 0;
}

__attribute__((weak)) void arch_cpufreq_tick(uint32_t cpu)
{
    (void)cpu;
}

__attribute__((weak)) void arch_cpufreq_global_info(struct cpufreq_global_info *out)
{
    if (!out)
        return;
    out->backend_name  = "none";
    out->tsc_invariant = -1;
    out->arat          = -1;
}

static void cpufreq_fill_default(uint32_t cpu, struct cpufreq_sample *out)
{
    memset(out, 0, sizeof(*out));
    out->state      = CPUFREQ_UNSUPPORTED;
    out->reason     = CPUFREQ_REASON_BACKEND_UNAVAILABLE;
    out->source     = CPUFREQ_SOURCE_NONE;
    out->cpc_space  = CPUFREQ_CPC_SPACE_NONE;
    out->cpu_id     = cpu;
    out->sampled_ns = arch_clocksource_read_ns();
}

void cpufreq_publish(uint32_t cpu, const struct cpufreq_sample *in)
{
    if (!in ||
        !__atomic_load_n(&s_cpufreq_ready, __ATOMIC_ACQUIRE) ||
        cpu >= s_cache_capacity) {
        return;
    }

    struct cpufreq_sample s = *in;
    s.cpu_id = cpu;

    uint64_t flags = spin_lock_irqsave(&s_cache[cpu].lock);
    s_cache[cpu].sample = s;
    spin_unlock_irqrestore(&s_cache[cpu].lock, flags);
}

int cpufreq_subsys_init(void)
{
    if (__atomic_load_n(&s_cpufreq_ready, __ATOMIC_ACQUIRE))
        return 0;

    if (!s_cache) {
        uint32_t ncpus = num_cpus ? num_cpus : 1u;
        struct cpufreq_cache_entry *table =
            kzalloc((size_t)ncpus * sizeof(*table));
        if (!table)
            return 0; /* optional subsystem: boot continues, reads fail-closed */
        s_cache = table;
        s_cache_capacity = ncpus;
    }

    for (uint32_t i = 0; i < s_cache_capacity; i++) {
        spin_init(&s_cache[i].lock);
        cpufreq_fill_default(i, &s_cache[i].sample);
    }

    /* Publish ready BEFORE arch_cpufreq_init() so the backend can use
     * cpufreq_publish() directly to populate initial per-CPU states. */
    __atomic_store_n(&s_cpufreq_ready, 1u, __ATOMIC_RELEASE);

    (void)arch_cpufreq_init();
    return 0;
}

void cpufreq_read(uint32_t cpu, struct cpufreq_sample *out)
{
    if (!out)
        return;

    if (!__atomic_load_n(&s_cpufreq_ready, __ATOMIC_ACQUIRE) ||
        cpu >= s_cache_capacity) {
        cpufreq_fill_default(cpu, out);
        return;
    }

    uint64_t flags = spin_lock_irqsave(&s_cache[cpu].lock);
    *out = s_cache[cpu].sample;
    spin_unlock_irqrestore(&s_cache[cpu].lock, flags);

    /* Read-side staleness demotion applies ONLY to live CPUFREQ_OK samples.
     * CPUFREQ_STATIC_META represents static firmware capabilities and never stales. */
    if (out->state == CPUFREQ_OK) {
        uint64_t now_ns = arch_clocksource_read_ns();
        if (now_ns > out->sampled_ns &&
            (now_ns - out->sampled_ns) > CPUFREQ_STALE_NS) {
            out->state = CPUFREQ_STALE;
        }
    }
}

#ifndef OS01_HOST_TEST
static const char *const _cpufreq_deps[] = {"clocksource"};

static int cpufreq_subsys_register(void)
{
    return register_subsys_deps("cpufreq", cpufreq_subsys_init,
                                SUBSYS_PHASE_STORAGE, SUBSYS_FLAG_OPTIONAL,
                                _cpufreq_deps, 1);
}
SUBSYS_INITCALL(cpufreq_subsys_register);
#endif /* OS01_HOST_TEST */

#ifdef OS01_HOST_TEST
void cpufreq_test_reset(void)
{
    __atomic_store_n(&s_cpufreq_ready, 0u, __ATOMIC_RELEASE);
    s_cache = NULL;
    s_cache_capacity = 0u;
}
#endif
