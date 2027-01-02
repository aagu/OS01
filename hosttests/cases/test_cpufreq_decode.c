/* @os01-test
 * id: test_cpufreq_decode
 * layer: host
 * subsystem: monitor
 * timing: strict
 * tier: pr
 * link: cpufreq-decode
 * framework: none
 * scenarios: [monitor.cpufreq.decode]
 */
/*
 * test_cpufreq_decode.c — pure-function unit tests for CPUFREQ-S0 decoders:
 *   - cpufreq_decode_aperf_mperf()
 *   - cpufreq_decode_cppc_meta()
 *   - cpufreq_decode_gas_space()
 */

#include "test_framework.h"

#define HOSTTEST_SUITE_ID "hosttests"

#include <errno.h>
#include <stdint.h>
#include <string.h>

#include <arch/cpufreq.h>

/* ── APERF/MPERF decoder ──────────────────────────────────────── */

static void case_aperf_normal_and_boost(void)
{
    uint32_t khz = 0;

    /* 1:1 ratio -> base frequency */
    assert_eq(cpufreq_decode_aperf_mperf(1000, 2000, 2000, 3000, 3000000u, &khz), 0);
    assert_eq(khz, 3000000u);

    /* 1.5x boost -> 4500000 kHz */
    assert_eq(cpufreq_decode_aperf_mperf(1000, 2000, 2500, 3000, 3000000u, &khz), 0);
    assert_eq(khz, 4500000u);

    /* 0.5x throttle -> 1500000 kHz */
    assert_eq(cpufreq_decode_aperf_mperf(1000, 2000, 1500, 3000, 3000000u, &khz), 0);
    assert_eq(khz, 1500000u);

    /* Large 64-bit deltas that would overflow uint64_t without __uint128_t */
    uint64_t d = UINT64_C(0x1000000000000000);
    assert_eq(cpufreq_decode_aperf_mperf(100, 200, 100 + d, 200 + d, 3600000u, &khz), 0);
    assert_eq(khz, 3600000u);
}

static void case_aperf_idle_and_errors(void)
{
    uint32_t khz = 12345u;

    /* Null out pointer or invalid base_khz */
    assert_eq(cpufreq_decode_aperf_mperf(0, 0, 100, 100, 3000000u, NULL), -EINVAL);
    assert_eq(cpufreq_decode_aperf_mperf(0, 0, 100, 100, 0u, &khz), -EINVAL);
    assert_eq(cpufreq_decode_aperf_mperf(0, 0, 100, 100, CPUFREQ_MAX_SANE_KHZ + 1u, &khz), -EINVAL);

    /* Deep C-state idle: cur == prev on both counters -> -ENODATA */
    assert_eq(cpufreq_decode_aperf_mperf(500, 900, 500, 900, 3000000u, &khz), -ENODATA);

    /* Wrap / reset: cur < prev -> -EAGAIN */
    assert_eq(cpufreq_decode_aperf_mperf(500, 900, 499, 1000, 3000000u, &khz), -EAGAIN);
    assert_eq(cpufreq_decode_aperf_mperf(500, 900, 600, 899, 3000000u, &khz), -EAGAIN);

    /* Zero d_mperf with non-zero d_aperf -> -EAGAIN */
    assert_eq(cpufreq_decode_aperf_mperf(500, 900, 600, 900, 3000000u, &khz), -EAGAIN);

    /* Zero d_aperf with positive d_mperf -> 0 kHz -> -ERANGE */
    assert_eq(cpufreq_decode_aperf_mperf(500, 900, 500, 1900, 3000000u, &khz), -ERANGE);

    /* Out of sanity range (> 20 GHz) -> -ERANGE */
    assert_eq(cpufreq_decode_aperf_mperf(0, 0, 100, 1, 3000000u, &khz), -ERANGE);

    /* Exact boundary: 20 GHz allowed, 20 GHz + 1 rejected */
    assert_eq(cpufreq_decode_aperf_mperf(0, 0, 20000000ULL, 1000000ULL, 1000000u, &khz), 0);
    assert_eq(khz, CPUFREQ_MAX_SANE_KHZ);
    assert_eq(cpufreq_decode_aperf_mperf(0, 0, 20000001ULL, 1000000ULL, 1000000u, &khz), -ERANGE);
}

/* ── ACPI CPPC metadata decoder ───────────────────────────────── */

static void case_cppc_meta_v3_and_v2(void)
{
    uint32_t min_k = 1, base_k = 1, max_k = 1;

    /* CPPC v3 with nominal_mhz and lowest_mhz */
    struct cpufreq_cppc_raw v3 = {
        .num_entries = 23,
        .revision = 3,
        .highest_perf = 260,
        .nominal_perf = 200,
        .lowest_nonlinear_perf = 80,
        .lowest_perf = 40,
        .lowest_mhz = 800,
        .nominal_mhz = 2000,
    };
    assert_eq(cpufreq_decode_cppc_meta(&v3, &min_k, &base_k, &max_k), 0);
    assert_eq(min_k, 800000u);
    assert_eq(base_k, 2000000u);
    assert_eq(max_k, 2600000u);

    /* CPPC v3 with lowest_mhz == 0: derive min from lowest_perf / nominal_perf */
    v3.lowest_mhz = 0;
    assert_eq(cpufreq_decode_cppc_meta(&v3, &min_k, &base_k, &max_k), 0);
    assert_eq(min_k, 400000u);
    assert_eq(base_k, 2000000u);
    assert_eq(max_k, 2600000u);

    /* CPPC v2 (num_entries == 21): valid, kHz all 0 */
    struct cpufreq_cppc_raw v2 = {
        .num_entries = 21,
        .revision = 2,
        .highest_perf = 100,
        .nominal_perf = 80,
        .lowest_nonlinear_perf = 30,
        .lowest_perf = 10,
        .lowest_mhz = 0,
        .nominal_mhz = 0,
    };
    min_k = base_k = max_k = 99u;
    assert_eq(cpufreq_decode_cppc_meta(&v2, &min_k, &base_k, &max_k), 0);
    assert_eq(min_k, 0u);
    assert_eq(base_k, 0u);
    assert_eq(max_k, 0u);
}

static void case_cppc_meta_validation(void)
{
    uint32_t min_k = 0, base_k = 0, max_k = 0;
    struct cpufreq_cppc_raw raw = {
        .num_entries = 20, /* below v2 minimum of 21 */
        .revision = 2,
        .highest_perf = 100,
        .nominal_perf = 80,
        .lowest_perf = 10,
    };
    assert_eq(cpufreq_decode_cppc_meta(&raw, &min_k, &base_k, &max_k), -EINVAL);

    /* Revision < 2 rejected */
    raw.num_entries = 21;
    raw.revision = 1;
    assert_eq(cpufreq_decode_cppc_meta(&raw, &min_k, &base_k, &max_k), -EINVAL);

    /* v3 with highest_perf == 0 or nominal_perf == 0 or highest < nominal:
     * base_khz still derived from nominal_mhz; max_khz safely stays 0. */
    raw.num_entries = 23;
    raw.revision = 3;
    raw.nominal_mhz = 2000;
    raw.highest_perf = 0;
    raw.nominal_perf = 80;
    assert_eq(cpufreq_decode_cppc_meta(&raw, &min_k, &base_k, &max_k), 0);
    assert_eq(base_k, 2000000u);
    assert_eq(max_k, 0u);

    raw.highest_perf = 100;
    raw.nominal_perf = 0;
    assert_eq(cpufreq_decode_cppc_meta(&raw, &min_k, &base_k, &max_k), 0);
    assert_eq(base_k, 2000000u);
    assert_eq(max_k, 0u);

    raw.highest_perf = 70;
    raw.nominal_perf = 80;
    assert_eq(cpufreq_decode_cppc_meta(&raw, &min_k, &base_k, &max_k), 0);
    assert_eq(base_k, 2000000u);
    assert_eq(max_k, 0u);

    /* Scaled max_khz > CPUFREQ_MAX_SANE_KHZ -> -ERANGE */
    raw.highest_perf = 10000;
    raw.nominal_perf = 1;
    assert_eq(cpufreq_decode_cppc_meta(&raw, &min_k, &base_k, &max_k), -ERANGE);

    /* Null pointer rejected */
    assert_eq(cpufreq_decode_cppc_meta(NULL, &min_k, &base_k, &max_k), -EINVAL);
    assert_eq(cpufreq_decode_cppc_meta(&raw, NULL, &base_k, &max_k), -EINVAL);

    /* Out-of-range nominal_mhz (> 20000 MHz) rejected */
    raw.num_entries = 23;
    raw.revision = 3;
    raw.highest_perf = 100;
    raw.nominal_perf = 100;
    raw.nominal_mhz = 25000;
    assert_eq(cpufreq_decode_cppc_meta(&raw, &min_k, &base_k, &max_k), -ERANGE);
}

/* ── ACPI Generic Register Descriptor (GAS 0x82) decoder ──────── */

static void case_gas_space_decode(void)
{
    /* Valid 17-byte Generic Register Descriptor: tag=0x82, len=12 (0x0C, 0x00),
     * space_id=buf[3], bit_width=buf[4], ..., end_tag=0x79, 0x00 */
    uint8_t gas[17];
    memset(gas, 0, sizeof(gas));
    gas[0] = 0x82;
    gas[1] = 12;
    gas[2] = 0;
    gas[4] = 32; /* bit_width = 32 */
    gas[15] = 0x79;

    gas[3] = 0x00;
    assert_eq(cpufreq_decode_gas_space(gas, sizeof(gas)), CPUFREQ_CPC_SPACE_SYSMEM);

    gas[3] = 0x0A;
    assert_eq(cpufreq_decode_gas_space(gas, sizeof(gas)), CPUFREQ_CPC_SPACE_PCC);

    gas[3] = 0x7F;
    assert_eq(cpufreq_decode_gas_space(gas, sizeof(gas)), CPUFREQ_CPC_SPACE_FFH);

    gas[3] = 0x01; /* System I/O */
    assert_eq(cpufreq_decode_gas_space(gas, sizeof(gas)), CPUFREQ_CPC_SPACE_OTHER);

    /* bit_width == 0 -> unsupported/absent register -> NONE */
    gas[3] = 0x0A;
    gas[4] = 0;
    assert_eq(cpufreq_decode_gas_space(gas, sizeof(gas)), CPUFREQ_CPC_SPACE_NONE);

    /* Truncated / bad tag / bad length / NULL -> NONE */
    gas[4] = 32;
    assert_eq(cpufreq_decode_gas_space(gas, 14), CPUFREQ_CPC_SPACE_NONE);
    assert_eq(cpufreq_decode_gas_space(NULL, 17), CPUFREQ_CPC_SPACE_NONE);
    gas[0] = 0x81;
    assert_eq(cpufreq_decode_gas_space(gas, sizeof(gas)), CPUFREQ_CPC_SPACE_NONE);
    gas[0] = 0x82;
    gas[1] = 11;
    assert_eq(cpufreq_decode_gas_space(gas, sizeof(gas)), CPUFREQ_CPC_SPACE_NONE);
}

HOST_CASE(HOSTTEST_SUITE_ID, cpufreq_aperf_normal_and_boost, NULL, case_aperf_normal_and_boost, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, cpufreq_aperf_idle_and_errors, NULL, case_aperf_idle_and_errors, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, cpufreq_cppc_meta_v3_and_v2, NULL, case_cppc_meta_v3_and_v2, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, cpufreq_cppc_meta_validation, NULL, case_cppc_meta_validation, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, cpufreq_gas_space_decode, NULL, case_gas_space_decode, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
