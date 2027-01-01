#include <sched/capacity.h>
#include <log/log.h>

static uint32_t g_cap_min = SCHED_CAPACITY_SCALE;
static uint32_t g_cap_max = SCHED_CAPACITY_SCALE;
static bool g_asymmetric = false;

void sched_cpu_capacity_set_raw(uint32_t cpu, uint32_t raw_cap, uint32_t arch_id)
{
    uint32_t cap_limit = percpu_table_capacity();
    if (!percpu_data || cpu >= cap_limit)
        return;
    if (raw_cap == 0u)
        raw_cap = SCHED_CAPACITY_SCALE;
    __atomic_store_n(&percpu_data[cpu].cpu_arch_id, arch_id, __ATOMIC_RELEASE);
    __atomic_store_n(&percpu_data[cpu].cpu_capacity, raw_cap, __ATOMIC_RELEASE);
}

void sched_capacity_finalize(uint32_t ncpus)
{
    uint32_t cap_limit = percpu_table_capacity();
    if (!percpu_data || ncpus == 0u || cap_limit == 0u) {
        __atomic_store_n(&g_cap_min, SCHED_CAPACITY_SCALE, __ATOMIC_RELEASE);
        __atomic_store_n(&g_cap_max, SCHED_CAPACITY_SCALE, __ATOMIC_RELEASE);
        __atomic_store_n(&g_asymmetric, false, __ATOMIC_RELEASE);
        return;
    }
    if (ncpus > cap_limit)
        ncpus = cap_limit;

    uint32_t max_raw = 0u;
    uint32_t online_count = 0u;
    for (uint32_t i = 0u; i < ncpus; i++) {
        if (!__atomic_load_n(&percpu_data[i].online, __ATOMIC_ACQUIRE))
            continue;
        uint32_t raw = __atomic_load_n(&percpu_data[i].cpu_capacity,
                                       __ATOMIC_ACQUIRE);
        if (raw == 0u)
            raw = SCHED_CAPACITY_SCALE;
        if (raw > max_raw)
            max_raw = raw;
        online_count++;
    }
    if (online_count == 0u || max_raw == 0u) {
        __atomic_store_n(&g_cap_min, SCHED_CAPACITY_SCALE, __ATOMIC_RELEASE);
        __atomic_store_n(&g_cap_max, SCHED_CAPACITY_SCALE, __ATOMIC_RELEASE);
        __atomic_store_n(&g_asymmetric, false, __ATOMIC_RELEASE);
        return;
    }

    uint32_t min_norm = SCHED_CAPACITY_SCALE;
    uint32_t max_norm = 0u;
    uint32_t big_count = 0u;
    uint32_t mid_count = 0u;
    uint32_t little_count = 0u;

    for (uint32_t i = 0u; i < ncpus; i++) {
        if (!__atomic_load_n(&percpu_data[i].online, __ATOMIC_ACQUIRE))
            continue;
        uint32_t raw = __atomic_load_n(&percpu_data[i].cpu_capacity,
                                       __ATOMIC_ACQUIRE);
        if (raw == 0u)
            raw = SCHED_CAPACITY_SCALE;
        uint32_t norm = (uint32_t)(((uint64_t)raw * SCHED_CAPACITY_SCALE) /
                                   (uint64_t)max_raw);
        if (norm < SCHED_CAPACITY_MIN)
            norm = SCHED_CAPACITY_MIN;
        if (norm > SCHED_CAPACITY_SCALE)
            norm = SCHED_CAPACITY_SCALE;
        __atomic_store_n(&percpu_data[i].cpu_capacity, norm, __ATOMIC_RELEASE);
        if (norm < min_norm)
            min_norm = norm;
        if (norm > max_norm)
            max_norm = norm;
        if (norm >= 768u)
            big_count++;
        else if (norm >= 512u)
            mid_count++;
        else
            little_count++;
    }

    bool asym = (min_norm < max_norm);
    __atomic_store_n(&g_cap_min, min_norm, __ATOMIC_RELEASE);
    __atomic_store_n(&g_cap_max, max_norm, __ATOMIC_RELEASE);
    __atomic_store_n(&g_asymmetric, asym, __ATOMIC_RELEASE);

    if (asym) {
        if (mid_count > 0u) {
            log_info("[sched] capacity: asymmetric=1 cpus=%u big=%u mid=%u little=%u range=%u..%u\n",
                     (unsigned)online_count, (unsigned)big_count, (unsigned)mid_count,
                     (unsigned)little_count, (unsigned)min_norm, (unsigned)max_norm);
        } else {
            log_info("[sched] capacity: asymmetric=1 cpus=%u big=%u little=%u range=%u..%u\n",
                     (unsigned)online_count, (unsigned)big_count, (unsigned)little_count,
                     (unsigned)min_norm, (unsigned)max_norm);
        }
    } else {
        log_info("[sched] capacity: asymmetric=0 cpus=%u capacity=%u\n",
                 (unsigned)online_count, (unsigned)max_norm);
    }
}

bool sched_is_asymmetric(void)
{
    return __atomic_load_n(&g_asymmetric, __ATOMIC_ACQUIRE);
}

uint32_t sched_capacity_min(void)
{
    return __atomic_load_n(&g_cap_min, __ATOMIC_ACQUIRE);
}

uint32_t sched_capacity_max(void)
{
    return __atomic_load_n(&g_cap_max, __ATOMIC_ACQUIRE);
}

enum sched_cpu_tier sched_cpu_tier(uint32_t cpu)
{
    if (!sched_is_asymmetric())
        return SCHED_CPU_TIER_SYM;
    uint32_t cap = sched_cpu_capacity(cpu);
    if (cap >= 768u)
        return SCHED_CPU_TIER_BIG;
    if (cap >= 512u)
        return SCHED_CPU_TIER_MID;
    return SCHED_CPU_TIER_LITTLE;
}

const char *sched_cpu_tier_name(enum sched_cpu_tier tier)
{
    switch (tier) {
    case SCHED_CPU_TIER_BIG:
        return "big";
    case SCHED_CPU_TIER_MID:
        return "mid";
    case SCHED_CPU_TIER_LITTLE:
        return "little";
    case SCHED_CPU_TIER_SYM:
    default:
        return "sym";
    }
}

int sched_capacity_read_cpu(uint32_t cpu, struct sched_cpu_capacity_info *out)
{
    if (!out || !percpu_data || cpu >= num_cpus || cpu >= percpu_table_capacity())
        return -1;
    out->online   = __atomic_load_n(&percpu_data[cpu].online, __ATOMIC_ACQUIRE);
    out->capacity = sched_cpu_capacity_of(&percpu_data[cpu]);
    out->tier     = (uint32_t)sched_cpu_tier(cpu);
    out->arch_id  = __atomic_load_n(&percpu_data[cpu].cpu_arch_id, __ATOMIC_ACQUIRE);
    return 0;
}
