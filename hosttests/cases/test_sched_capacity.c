/* @os01-test
 * id: test_sched_capacity
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: pr
 * link: sched-capacity
 * scenarios: [sched.hetero_capacity.unit]
 */

#include <string.h>
#include "test_framework.h"
#include "../mock/sched_capacity_test_runtime.h"
#include <sched/capacity.h>
#include <arch/aarch64/capacity.h>

#define CAP_TEST_MAX_CPUS 16u

static percpu_t g_cpus[CAP_TEST_MAX_CPUS];
percpu_t *percpu_data = g_cpus;
uint32_t num_cpus = 0u;

static void reset_cpus(uint32_t n)
{
    memset(g_cpus, 0, sizeof(g_cpus));
    num_cpus = n;
    for (uint32_t i = 0u; i < n; i++) {
        g_cpus[i].cpu_id = i;
        g_cpus[i].online = 1u;
        g_cpus[i].scheduler_ok = 1u;
        g_cpus[i].ipi_ready = 1u;
        g_cpus[i].nr_running = 0u;
        g_cpus[i].cpu_capacity = SCHED_CAPACITY_SCALE;
        g_cpus[i].cpu_arch_id = 0u;
    }
}

static cpumask_t make_mask(uint64_t *bits, uint32_t nbits, uint64_t pattern)
{
    *bits = pattern;
    cpumask_t m = { .bits = bits, .capacity = nbits };
    return m;
}

/* M1: Sky1 / OPI6PLUS (8x Cortex-A720 + 4x Cortex-A520) MIDR decode + normalization. */
static void test_midr_sky1_normalize(void)
{
    reset_cpus(12u);

    const uint32_t midr_a720 = (0x41u << 24) | (0xD81u << 4);
    const uint32_t midr_a520 = (0x41u << 24) | (0xD80u << 4);

    assert_eq(aarch64_midr_raw_capacity(midr_a720), 900u);
    assert_eq(aarch64_midr_raw_capacity(midr_a520), 340u);

    /* Unknown implementer / part falls back to SCHED_CAPACITY_SCALE (1024). */
    assert_eq(aarch64_midr_raw_capacity((0x51u << 24) | (0xD80u << 4)), SCHED_CAPACITY_SCALE);
    assert_eq(aarch64_midr_raw_capacity((0x41u << 24) | (0xFFFu << 4)), SCHED_CAPACITY_SCALE);

    /* Record 8x A720 + 4x A520 */
    for (uint32_t i = 0u; i < 8u; i++)
        sched_cpu_capacity_set_raw(i, aarch64_midr_raw_capacity(midr_a720), midr_a720);
    for (uint32_t i = 8u; i < 12u; i++)
        sched_cpu_capacity_set_raw(i, aarch64_midr_raw_capacity(midr_a520), midr_a520);

    sched_capacity_finalize(12u);

    assert_true(sched_is_asymmetric());
    assert_eq(sched_capacity_max(), 1024u);
    assert_eq(sched_capacity_min(), 386u);

    for (uint32_t i = 0u; i < 8u; i++) {
        assert_eq(sched_cpu_capacity(i), 1024u);
        assert_eq(sched_cpu_tier(i), SCHED_CPU_TIER_BIG);
        assert_true(strcmp(sched_cpu_tier_name(sched_cpu_tier(i)), "big") == 0);
        struct sched_cpu_capacity_info info;
        assert_eq(sched_capacity_read_cpu(i, &info), 0);
        assert_eq(info.capacity, 1024u);
        assert_eq(info.tier, (uint32_t)SCHED_CPU_TIER_BIG);
        assert_eq(info.arch_id, midr_a720);
    }
    for (uint32_t i = 8u; i < 12u; i++) {
        assert_eq(sched_cpu_capacity(i), 386u);
        assert_eq(sched_cpu_tier(i), SCHED_CPU_TIER_LITTLE);
        assert_true(strcmp(sched_cpu_tier_name(sched_cpu_tier(i)), "little") == 0);
        struct sched_cpu_capacity_info info;
        assert_eq(sched_capacity_read_cpu(i, &info), 0);
        assert_eq(info.capacity, 386u);
        assert_eq(info.tier, (uint32_t)SCHED_CPU_TIER_LITTLE);
        assert_eq(info.arch_id, midr_a520);
    }

    /* Out-of-range read returns error. */
    struct sched_cpu_capacity_info bad;
    assert_true(sched_capacity_read_cpu(12u, &bad) < 0);
}

/* M1: Symmetric SMP (x86_64 or 4x Cortex-A76 RPi5) normalizes to 1024, asymmetric=0. */
static void test_symmetric_finalize(void)
{
    reset_cpus(4u);

    /* Case A: RPi5 4x Cortex-A76 (raw 900 -> normalized 1024) */
    const uint32_t midr_a76 = (0x41u << 24) | (0xD0Bu << 4);
    for (uint32_t i = 0u; i < 4u; i++)
        sched_cpu_capacity_set_raw(i, aarch64_midr_raw_capacity(midr_a76), midr_a76);

    sched_capacity_finalize(4u);
    assert_true(!sched_is_asymmetric());
    assert_eq(sched_capacity_max(), 1024u);
    assert_eq(sched_capacity_min(), 1024u);
    for (uint32_t i = 0u; i < 4u; i++) {
        assert_eq(sched_cpu_capacity(i), 1024u);
        assert_eq(sched_cpu_tier(i), SCHED_CPU_TIER_SYM);
        assert_true(strcmp(sched_cpu_tier_name(sched_cpu_tier(i)), "sym") == 0);
    }

    /* Case B: x86_64 never calls set_raw (all raw stay default 1024) */
    reset_cpus(4u);
    sched_capacity_finalize(4u);
    assert_true(!sched_is_asymmetric());
    assert_eq(sched_capacity_max(), 1024u);
    assert_eq(sched_capacity_min(), 1024u);
}

/* M1: 3-tier Prime/Mid/Little topology (X4 + A720 + A520) and offline CPU exclusion. */
static void test_three_tier_and_offline(void)
{
    reset_cpus(4u);
    const uint32_t midr_x4   = (0x41u << 24) | (0xD82u << 4);
    const uint32_t midr_a720 = (0x41u << 24) | (0xD81u << 4);
    const uint32_t midr_a520 = (0x41u << 24) | (0xD80u << 4);

    sched_cpu_capacity_set_raw(0u, aarch64_midr_raw_capacity(midr_x4), midr_x4);
    sched_cpu_capacity_set_raw(1u, aarch64_midr_raw_capacity(midr_a720), midr_a720);
    sched_cpu_capacity_set_raw(2u, aarch64_midr_raw_capacity(midr_a520), midr_a520);
    g_cpus[3].online = 0u;
    g_cpus[3].cpu_capacity = 0u;

    sched_capacity_finalize(4u);
    assert_true(sched_is_asymmetric());
    assert_eq(sched_cpu_capacity(0u), 1024u);
    assert_eq(sched_cpu_capacity(1u), 900u);
    assert_eq(sched_cpu_capacity(2u), 340u);
    assert_eq(sched_cpu_tier(0u), SCHED_CPU_TIER_BIG);
    assert_eq(sched_cpu_tier(1u), SCHED_CPU_TIER_BIG);
    assert_eq(sched_cpu_tier(2u), SCHED_CPU_TIER_LITTLE);

    /* Unfinalized / zero-capacity fallback clamps to SCHED_CAPACITY_SCALE. */
    g_cpus[0].cpu_capacity = 0u;
    assert_eq(sched_cpu_capacity(0u), SCHED_CAPACITY_SCALE);

    /* Partial boot: offline CPU still holding default raw 1024 must NOT skew
     * normalization of online Sky1 cores (900 -> 1024, 340 -> 386). */
    reset_cpus(3u);
    sched_cpu_capacity_set_raw(0u, aarch64_midr_raw_capacity(midr_a720), midr_a720);
    sched_cpu_capacity_set_raw(1u, aarch64_midr_raw_capacity(midr_a520), midr_a520);
    g_cpus[2].online = 0u;
    g_cpus[2].cpu_capacity = SCHED_CAPACITY_SCALE;

    sched_capacity_finalize(3u);
    assert_true(sched_is_asymmetric());
    assert_eq(sched_capacity_max(), 1024u);
    assert_eq(sched_capacity_min(), 386u);
    assert_eq(sched_cpu_capacity(0u), 1024u);
    assert_eq(sched_cpu_capacity(1u), 386u);
    assert_eq(sched_cpu_capacity(2u), SCHED_CAPACITY_SCALE);
}

/* M1/M2: Exhaustive oscillation-freedom and asymmetry checks on sched_should_pull(). */
static void test_should_pull_matrix(void)
{
    /* Symmetric (1024 vs 1024): exact legacy semantics */
    assert_true(!sched_should_pull(0u, 1024u, 0u, 1024u));
    assert_true( sched_should_pull(0u, 1024u, 1u, 1024u));
    assert_true(!sched_should_pull(1u, 1024u, 1u, 1024u));
    assert_true(!sched_should_pull(1u, 1024u, 2u, 1024u));
    assert_true( sched_should_pull(1u, 1024u, 3u, 1024u));

    /* Sky1 Big (1024) pulling from Little (386):
     * - idle big always pulls from little with >= 1 task
     * - busy big (1) does NOT steal sole task (1) from little
     * - busy big (1) DOES pull from little (2): 2/386 > 2/1024
     * - busy big (4) pulling from little (2): 2/386 (5433) > 5/1024 (5120) -> true
     * - busy big (5) pulling from little (2): 2/386 (5433) < 6/1024 (6144) -> false */
    assert_true( sched_should_pull(0u, 1024u, 1u, 386u));
    assert_true(!sched_should_pull(1u, 1024u, 1u, 386u));
    assert_true( sched_should_pull(1u, 1024u, 2u, 386u));
    assert_true( sched_should_pull(4u, 1024u, 2u, 386u));
    assert_true(!sched_should_pull(5u, 1024u, 2u, 386u));

    /* Sky1 Little (386) pulling from Big (1024):
     * - never steals sole task off a big core
     * - idle little pulls when big has >= 2
     * - busy little (1) pulling from big (5): 5/1024 (5120) < 2/386 (5433) -> false
     * - busy little (1) pulling from big (6): 6/1024 (6144) > 2/386 (5433) -> true */
    assert_true(!sched_should_pull(0u, 386u, 1u, 1024u));
    assert_true( sched_should_pull(0u, 386u, 2u, 1024u));
    assert_true(!sched_should_pull(1u, 386u, 5u, 1024u));
    assert_true( sched_should_pull(1u, 386u, 6u, 1024u));

    /* Exhaustive anti-ping-pong invariant across all pairs (a, b) in [0..16]x[0..16]
     * for (1024, 386), (1024, 600), and (1024, 1024):
     * If dst pulls 1 task from src, the reverse pull must NEVER immediately trigger. */
    const uint32_t caps[][2] = {
        { 1024u, 386u },
        { 386u, 1024u },
        { 1024u, 600u },
        { 1024u, 1024u },
    };
    for (size_t c = 0; c < sizeof(caps) / sizeof(caps[0]); c++) {
        uint32_t dc = caps[c][0];
        uint32_t sc = caps[c][1];
        for (uint32_t d = 0u; d <= 16u; d++) {
            for (uint32_t s = 1u; s <= 16u; s++) {
                /* Symmetric (d=0, s=1) is the legacy idle-steal boundary: once
                 * pulled, the sole task runs on dst and is not queued to steal back. */
                if (dc == sc && d == 0u && s == 1u)
                    continue;
                if (sched_should_pull(d, dc, s, sc)) {
                    assert_true(!sched_should_pull(s - 1u, sc, d + 1u, dc));
                }
            }
        }
    }
}

/* M1/M2: Placement picker on 8B + 4L topology (idle-big-first, saturation spillover,
 * affinity mask restriction, and RR cursor spread). */
static void test_pick_cpu_for_mask(void)
{
    reset_cpus(12u);
    for (uint32_t i = 0u; i < 8u; i++)
        g_cpus[i].cpu_capacity = 1024u;
    for (uint32_t i = 8u; i < 12u; i++)
        g_cpus[i].cpu_capacity = 386u;

    /* 1. All idle, allow_all, caller on little CPU 8 -> still picks idle big CPU 0. */
    unsigned picked = sched_pick_cpu_for_mask(12u, NULL, true, false, 8u, NULL);
    assert_eq(picked, 0u);

    /* 2. All idle, caller on big CPU 5 -> prefers caller big CPU 5 for locality. */
    picked = sched_pick_cpu_for_mask(12u, NULL, true, false, 5u, NULL);
    assert_eq(picked, 5u);

    /* 3. RR cursor spreads across all 8 idle big cores before touching little cores. */
    uint32_t rr = 0u;
    for (uint32_t k = 0u; k < 8u; k++) {
        picked = sched_pick_cpu_for_mask(12u, NULL, true, true, 0u, &rr);
        assert_eq(picked, k);
        g_cpus[picked].nr_running++;
    }
    /* 9th task: all big cores busy (nr=1), little cores idle -> picks idle little CPU 8. */
    picked = sched_pick_cpu_for_mask(12u, NULL, true, true, 0u, &rr);
    assert_eq(picked, 8u);
    g_cpus[picked].nr_running++;

    /* 4. All 12 cores have nr=1: big projected (2/1024) < little projected (2/386),
     * so next placement lands on a big core. */
    for (uint32_t i = 8u; i < 12u; i++)
        g_cpus[i].nr_running = 1u;
    picked = sched_pick_cpu_for_mask(12u, NULL, true, false, 0u, NULL);
    assert_true(picked < 8u);

    /* 5. Restricted affinity mask to little cores only (CPUs 8..11) -> respects mask. */
    uint64_t bits = 0u;
    cpumask_t little_only = make_mask(&bits, 12u, 0xF00ULL);
    g_cpus[9].nr_running = 0u;
    picked = sched_pick_cpu_for_mask(12u, &little_only, false, false, 0u, NULL);
    assert_eq(picked, 9u);

    /* 6. require_ipi_ready filters out CPUs with ipi_ready == 0. */
    g_cpus[9].ipi_ready = 0u;
    g_cpus[10].nr_running = 0u;
    picked = sched_pick_cpu_for_mask(12u, &little_only, false, true, 0u, NULL);
    assert_eq(picked, 10u);
}

#define HOSTTEST_SUITE_ID "hosttests"
HOST_CASE(HOSTTEST_SUITE_ID, midr_sky1_normalize, NULL, test_midr_sky1_normalize, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, symmetric_finalize, NULL, test_symmetric_finalize, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, three_tier_and_offline, NULL, test_three_tier_and_offline, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, should_pull_matrix, NULL, test_should_pull_matrix, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, pick_cpu_for_mask, NULL, test_pick_cpu_for_mask, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
