/*
 * kernel/driver/thermal.c — arch-neutral thermal cache + weak defaults
 * (monitor plan Task 4, spec §3.1/§3.3).
 *
 * This file is deliberately ARCH-NEUTRAL (no x86 headers) so any arch
 * can compile it: the three backend hooks (arch_thermal_init,
 * arch_thermal_read, arch_thermal_start_worker) are weak and default to
 * an explicit "unsupported" sample.  A real backend overrides all three
 * from kernel/arch/<arch>/cpu/thermal.c — x86_64 core DTS (spec §3.2)
 * and aarch64 both provide strong definitions; nothing probes CPUID or
 * MSR here.
 *
 * Concurrency (spec §3.3): the cached state, value, reason, source and
 * time are published and copied as a GROUP under one lock per CPU —
 * never halves of two updates.  Each CPU's cache entry has its own
 * independent lock; thermal_read copies one entry and unlocks
 * immediately, making no claim about cross-core simultaneity.
 *
 * The kernel build lists this file explicitly in kernel/Makefile's
 * NEUTRAL_KERNEL_C_SOURCES (both architectures compile it; the arch
 * backends are collected separately from arch/<arch>/cpu/).
 * kernel/subsys/subsys.c's registration mechanism is used — thermal is
 * never hardcoded into kernel_main.
 */

#include <arch/thermal.h>
#include <arch/spinlock.h>
#include <arch/clocksource.h>
#include <percpu/percpu.h>
#include <memory/slab.h>
#include <errno.h>
#include <subsys/subsys.h>

#include <string.h>

struct thermal_cache_entry {
    spinlock_T lock;            /* irqsave; guards the whole entry */
    struct thermal_sample sample;
};

/* P3 (remove-nr-cpus §3.3.1): allocated by thermal_subsys_init() for the
 * published num_cpus (the thermal subsystem initializes in a post-
 * percpu phase on both architectures).  NULL / capacity 0 before that;
 * every reader guards on cache_capacity. */
static struct thermal_cache_entry *cache;
static uint32_t cache_capacity;

/* Release publication: written once by thermal_subsys_init() after
 * every cache lock holds its unlocked value (the .bss image is all
 * zeros, which is the LOCKED value for this spinlock). */
static uint32_t thermal_ready;

__attribute__((weak)) int arch_thermal_init(void)
{
    /* No backend on this arch — nothing to probe (and no CPUID walk:
     * MSR-safe probing is a separate prerequisite, spec §3.3). */
    return 0;
}

__attribute__((weak)) int arch_thermal_on_acpi_ready(void)
{
    return 0;
}

__attribute__((weak)) void arch_thermal_read(struct thermal_sample *out)
{
    if (!out)
        return;
    out->temp_mc   = 0;
    out->state     = THERMAL_UNSUPPORTED;
    out->reason    = THERMAL_REASON_BACKEND_UNAVAILABLE;
    out->cpu_id    = 0;
    out->source    = THERMAL_SOURCE_NONE;
    out->sampled_ns = arch_clocksource_read_ns();
}

/* Publish one fresh backend reading into cache[cpu] as a group. */
void thermal_publish(unsigned cpu)
{
    if (cpu >= cache_capacity) {
        /* Frontend should never publish out-of-range — surface the
         * bug rather than silently clamp.  arch_thermal_read still
         * returns a complete (unsupported) sample for arbitrary
         * cpu values via thermal_read(), but publishes must be in
         * range to keep lock-state honest. */
        return;
    }
    struct thermal_sample s;
    arch_thermal_read(&s);
    s.cpu_id = cpu;

    uint64_t flags = spin_lock_irqsave(&cache[cpu].lock);
    cache[cpu].sample = s;
    spin_unlock_irqrestore(&cache[cpu].lock, flags);
}

void thermal_publish_sample(uint32_t cpu, const struct thermal_sample *sample)
{
    if (!sample ||
        !__atomic_load_n(&thermal_ready, __ATOMIC_ACQUIRE) ||
        cpu >= cache_capacity) {
        return;
    }

    struct thermal_sample s = *sample;
    s.cpu_id = cpu;

    uint64_t flags = spin_lock_irqsave(&cache[cpu].lock);
    cache[cpu].sample = s;
    spin_unlock_irqrestore(&cache[cpu].lock, flags);
}

/* Backwards-compat alias for the legacy cache_publish call sites. */
static inline void cache_publish(unsigned cpu) { thermal_publish(cpu); }

int thermal_subsys_init(void)
{
    if (__atomic_load_n(&thermal_ready, __ATOMIC_ACQUIRE))
        return 0;   /* one-time init; never re-init under live readers */

    if (!cache) {
        uint32_t ncpus = num_cpus ? num_cpus : 1u;
        struct thermal_cache_entry *table =
            kzalloc((size_t)ncpus * sizeof(*table));
        if (!table)
            return -ENOMEM;   /* optional subsystem: boot continues,
                                every read reports the unsupported group */
        cache = table;
        cache_capacity = ncpus;
    }

    for (unsigned i = 0; i < cache_capacity; i++) {
        memset(&cache[i].sample, 0, sizeof(cache[i].sample));
        spin_init(&cache[i].lock);
    }

    /* Backend probe failure is not fatal: the published samples carry
     * the unsupported state/reason and the UI shows unavailable. */
    (void)arch_thermal_init();
    for (unsigned i = 0; i < cache_capacity; i++)
        cache_publish(i);

    /* RELEASE: the locks are valid and populated before ready shows. */
    __atomic_store_n(&thermal_ready, 1, __ATOMIC_RELEASE);
    return 0;
}

void thermal_read(uint32_t cpu, struct thermal_sample *out)
{
    if (!out)
        return;

    if (cpu >= cache_capacity ||
        !__atomic_load_n(&thermal_ready, __ATOMIC_ACQUIRE)) {
        /* Pre-init (or out-of-range) reads stay off the locks and never
         * touch live backend MMIO/MSR hardware; report a deterministic
         * unsupported sample. */
        out->temp_mc    = 0;
        out->state      = THERMAL_UNSUPPORTED;
        out->reason     = THERMAL_REASON_BACKEND_UNAVAILABLE;
        out->cpu_id     = cpu;
        out->source     = THERMAL_SOURCE_NONE;
        out->sampled_ns = arch_clocksource_read_ns();
        return;
    }

    /* Group copy under this CPU's independent lock, unlocked
     * immediately — no other lock is nested here. */
    uint64_t flags = spin_lock_irqsave(&cache[cpu].lock);
    *out = cache[cpu].sample;
    spin_unlock_irqrestore(&cache[cpu].lock, flags);

    if (out->state == THERMAL_OK) {
        uint64_t now_ns = arch_clocksource_read_ns();
        if (now_ns > out->sampled_ns &&
            (now_ns - out->sampled_ns) > THERMAL_STALE_NS) {
            out->state = THERMAL_STALE;
        }
    }
}

#ifndef OS01_HOST_TEST
static const char *const _thermal_deps[] = {"clocksource"};

/* Self-registration via the .subsys_init linker section (same mechanism
 * as serial/keyboard/pit).  Phase 6 is the last subsystem phase, so the
 * clocksource is running when the first samples are taken.  Optional:
 * a missing or failed thermal backend must never block boot. */
static int thermal_subsys_register(void)
{
    return register_subsys_deps("thermal", thermal_subsys_init,
                                SUBSYS_PHASE_STORAGE, SUBSYS_FLAG_OPTIONAL,
                                _thermal_deps, 1);
}
SUBSYS_INITCALL(thermal_subsys_register);
#endif /* OS01_HOST_TEST */

/* ── Arch-neutral worker startup hook (thermal plan Task 3) ──
 *
 * Called from kernel/sched/core.c::task_init() on the BSP, after
 * scheduler_ok=1 has been published and before the idle loop drains
 * the scheduler.  Backends may use this to spawn an
 * arch_specific sampler via kernel_thread_on_cpu() (Task 2).
 * The weak default returns 0 — no worker started, the cache stays
 * whatever arch_thermal_init published (unsupported/backend_
 * unavailable/source=none on arches with no backend).
 */
__attribute__((weak)) int arch_thermal_start_worker(void)
{
    return 0;
}

#ifdef OS01_HOST_TEST
void thermal_test_reset(void)
{
    __atomic_store_n(&thermal_ready, 0, __ATOMIC_RELEASE);
    cache = NULL;
    cache_capacity = 0;
}
#endif
