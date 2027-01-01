#ifndef _KERNEL_SCHED_CAPACITY_H
#define _KERNEL_SCHED_CAPACITY_H

/* Heterogeneous CPU capacity model and inline scheduler placement/imbalance
 * helpers (spec: docs/superpowers/specs/2027-01-01-hetero-capacity-sched-design.md).
 *
 * Hot-path read/math/selection helpers live here as `static inline` functions
 * so standalone hosttests that compile vmm_gate.c or balance.c without
 * kernel/sched/capacity.c do not incur new link dependencies.  Only minimal
 * headers (<percpu/percpu.h> and <lib/cpumask.h>) are included so hosttest
 * preinclude mocks that short-circuit _KERNEL_PERCPU_H compile cleanly. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <percpu/percpu.h>
#include <lib/cpumask.h>

#define SCHED_CAPACITY_SHIFT  10u
#define SCHED_CAPACITY_SCALE  (1u << SCHED_CAPACITY_SHIFT) /* 1024 */
#define SCHED_CAPACITY_MIN    1u

enum sched_cpu_tier {
    SCHED_CPU_TIER_SYM    = 0, /* Symmetric topology (min_cap == max_cap) */
    SCHED_CPU_TIER_LITTLE = 1, /* cap < 512  (e.g., Cortex-A520: 386) */
    SCHED_CPU_TIER_MID    = 2, /* 512 <= cap < 768 */
    SCHED_CPU_TIER_BIG    = 3, /* cap >= 768 (e.g., Cortex-A720: 1024) */
};

static inline uint32_t sched_cpu_capacity_of(const percpu_t *cpu)
{
    if (!cpu)
        return SCHED_CAPACITY_SCALE;
    uint32_t cap = __atomic_load_n(&cpu->cpu_capacity, __ATOMIC_ACQUIRE);
    return cap == 0u ? SCHED_CAPACITY_SCALE : cap;
}

static inline uint32_t sched_cpu_capacity(uint32_t cpu)
{
    const percpu_t *base = percpu_data;
    if (!base || cpu >= num_cpus)
        return SCHED_CAPACITY_SCALE;
    return sched_cpu_capacity_of(&base[cpu]);
}

/* Fixed-point load-per-capacity metric: (nr << 20) / cap.
 * Zero FPU; cannot overflow uint64_t for any uint32_t nr (+ 1). */
static inline uint64_t sched_cpu_load_per_cap(uint64_t nr, uint32_t cap)
{
    if (cap == 0u)
        cap = SCHED_CAPACITY_SCALE;
    return (nr << 20) / (uint64_t)cap;
}

/* Provably oscillation-free imbalance gate for pull-based load balancing:
 *   - Symmetric pair: exact legacy gate (idle steal or gap >= 2).
 *   - Big pulling from Little: idle big always rescues queued task;
 *     busy big pulls only if src_nr >= 2 and src load/cap > dst post-move load/cap.
 *   - Little pulling from Big: never steal sole task off a big core (src_nr >= 2);
 *     idle little pulls when big has >= 2; busy little compares load/cap. */
static inline bool sched_should_pull(uint32_t dst_nr, uint32_t dst_cap,
                                     uint32_t src_nr, uint32_t src_cap)
{
    if (src_nr == 0u)
        return false;
    if (dst_cap == 0u)
        dst_cap = SCHED_CAPACITY_SCALE;
    if (src_cap == 0u)
        src_cap = SCHED_CAPACITY_SCALE;

    uint64_t dst_after = (uint64_t)dst_nr + 1ULL;

    if (dst_cap == src_cap)
        return (dst_nr == 0u) || ((uint64_t)src_nr > dst_after);

    if (dst_cap > src_cap) {
        if (dst_nr == 0u)
            return true;
        if (src_nr < 2u)
            return false;
        return sched_cpu_load_per_cap((uint64_t)src_nr, src_cap) >
               sched_cpu_load_per_cap(dst_after, dst_cap);
    }

    if (src_nr < 2u)
        return false;
    if (dst_nr == 0u)
        return true;
    return sched_cpu_load_per_cap((uint64_t)src_nr, src_cap) >
           sched_cpu_load_per_cap(dst_after, dst_cap);
}

/* Capacity-aware CPU placement across [0, ncpus):
 *   1. Idle CPUs (nr_running == 0) strictly beat busy CPUs; higher capacity wins.
 *   2. When all eligible CPUs are busy, minimize projected (nr + 1) / cap;
 *      higher capacity breaks ties.
 *   3. Equal-tier ties:
 *      - rr_cursor != NULL: circular scan from (*rr_cursor % ncpus) with
 *        lock-free CAS advance (preserves concurrent spread in aarch64_user_pick_cpu).
 *      - rr_cursor == NULL: caller_cpu wins for locality, else lowest cpu_id.
 * Returns ncpus if no eligible CPU exists. */
static inline unsigned sched_pick_cpu_for_mask(uint32_t ncpus,
                                               const cpumask_t *allowed,
                                               bool allow_all,
                                               bool require_ipi_ready,
                                               uint32_t caller_cpu,
                                               uint32_t *rr_cursor)
{
    const percpu_t *base = percpu_data;
    if (ncpus == 0u || !base)
        return ncpus;
    if (!allow_all && (!allowed || !allowed->bits || cpumask_empty(allowed)))
        return ncpus;

    if (rr_cursor != NULL) {
        for (;;) {
            uint32_t cur = __atomic_load_n(rr_cursor, __ATOMIC_RELAXED);
            uint32_t start = cur % ncpus;
            unsigned best = ncpus;
            bool best_idle = false;
            uint32_t best_cap = 0u;
            uint64_t best_load = UINT64_MAX;

            for (uint32_t off = 0u; off < ncpus; off++) {
                uint32_t i = (start + off) % ncpus;
                if (!allow_all && !cpumask_test(i, allowed))
                    continue;
                if (!__atomic_load_n(&percpu_data[i].online, __ATOMIC_ACQUIRE) ||
                    !__atomic_load_n(&percpu_data[i].scheduler_ok, __ATOMIC_ACQUIRE))
                    continue;
                if (require_ipi_ready &&
                    !__atomic_load_n(&percpu_data[i].ipi_ready, __ATOMIC_ACQUIRE))
                    continue;

                uint32_t nr = __atomic_load_n(&percpu_data[i].nr_running,
                                              __ATOMIC_RELAXED);
                uint32_t cap = sched_cpu_capacity_of(&percpu_data[i]);
                bool is_idle = (nr == 0u);

                if (best == ncpus) {
                    best = i;
                    best_idle = is_idle;
                    best_cap = cap;
                    best_load = is_idle
                        ? 0u
                        : sched_cpu_load_per_cap((uint64_t)nr + 1ULL, cap);
                } else if (is_idle) {
                    if (!best_idle || cap > best_cap) {
                        best = i;
                        best_idle = true;
                        best_cap = cap;
                        best_load = 0u;
                    }
                } else if (!best_idle) {
                    uint64_t load = sched_cpu_load_per_cap((uint64_t)nr + 1ULL, cap);
                    if (load < best_load || (load == best_load && cap > best_cap)) {
                        best = i;
                        best_cap = cap;
                        best_load = load;
                    }
                }
            }

            if (best >= ncpus)
                return ncpus;

            uint32_t next = ((uint32_t)best + 1u) % ncpus;
            if (__atomic_compare_exchange_n(rr_cursor, &cur, next, true,
                                            __ATOMIC_RELAXED,
                                            __ATOMIC_RELAXED)) {
                return best;
            }
        }
    }

    unsigned best = ncpus;
    bool best_idle = false;
    uint32_t best_cap = 0u;
    uint64_t best_load = UINT64_MAX;

    for (uint32_t i = 0u; i < ncpus; i++) {
        if (!allow_all && !cpumask_test(i, allowed))
            continue;
        if (!__atomic_load_n(&percpu_data[i].online, __ATOMIC_ACQUIRE) ||
            !__atomic_load_n(&percpu_data[i].scheduler_ok, __ATOMIC_ACQUIRE))
            continue;
        if (require_ipi_ready &&
            !__atomic_load_n(&percpu_data[i].ipi_ready, __ATOMIC_ACQUIRE))
            continue;

        uint32_t nr = __atomic_load_n(&percpu_data[i].nr_running,
                                      __ATOMIC_RELAXED);
        uint32_t cap = sched_cpu_capacity_of(&percpu_data[i]);
        bool is_idle = (nr == 0u);

        if (best == ncpus) {
            best = i;
            best_idle = is_idle;
            best_cap = cap;
            best_load = is_idle
                ? 0u
                : sched_cpu_load_per_cap((uint64_t)nr + 1ULL, cap);
        } else if (is_idle) {
            if (!best_idle || cap > best_cap ||
                (cap == best_cap && i == caller_cpu)) {
                best = i;
                best_idle = true;
                best_cap = cap;
                best_load = 0u;
            }
        } else if (!best_idle) {
            uint64_t load = sched_cpu_load_per_cap((uint64_t)nr + 1ULL, cap);
            if (load < best_load ||
                (load == best_load && cap > best_cap) ||
                (load == best_load && cap == best_cap && i == caller_cpu)) {
                best = i;
                best_cap = cap;
                best_load = load;
            }
        }
    }

    return best;
}

/* Arch-neutral lifecycle API implemented in kernel/sched/capacity.c */
void sched_cpu_capacity_set_raw(uint32_t cpu, uint32_t raw_cap, uint32_t arch_id);
void sched_capacity_finalize(uint32_t ncpus);
bool sched_is_asymmetric(void);
uint32_t sched_capacity_min(void);
uint32_t sched_capacity_max(void);
struct sched_cpu_capacity_info {
    uint32_t online;
    uint32_t capacity;
    uint32_t tier;
    uint32_t arch_id;
};

enum sched_cpu_tier sched_cpu_tier(uint32_t cpu);
const char *sched_cpu_tier_name(enum sched_cpu_tier tier);
int sched_capacity_read_cpu(uint32_t cpu, struct sched_cpu_capacity_info *out);

#endif /* _KERNEL_SCHED_CAPACITY_H */
