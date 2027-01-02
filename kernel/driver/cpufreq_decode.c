/*
 * kernel/driver/cpufreq_decode.c — pure-function CPU frequency decoders
 *
 * Standalone, lock-free, allocation-free, zero arch headers so hosttests
 * compile this translation unit directly without kernel mocks.
 */

#include <arch/cpufreq.h>
#include <errno.h>
#include <stddef.h>
#include <stdint.h>

#ifndef ENODATA
#define ENODATA 61
#endif

#define CPPC_V2_MIN_ENTRIES  21u
#define CPPC_V3_FREQ_ENTRIES 23u

int cpufreq_decode_aperf_mperf(uint64_t prev_aperf, uint64_t prev_mperf,
                               uint64_t cur_aperf, uint64_t cur_mperf,
                               uint32_t base_khz, uint32_t *out_cur_khz)
{
    if (base_khz == 0u || base_khz > CPUFREQ_MAX_SANE_KHZ || !out_cur_khz)
        return -EINVAL;

    /* Normal C-state idle: neither APERF nor MPERF ticks outside C0. */
    if (cur_aperf == prev_aperf && cur_mperf == prev_mperf)
        return -ENODATA;

    /* Counter overflow/reset (hardware resets both MSRs to 0 on overflow of
     * either) or pathological zero MPERF delta with non-zero APERF delta. */
    if (cur_aperf < prev_aperf || cur_mperf <= prev_mperf)
        return -EAGAIN;

    uint64_t d_aperf = cur_aperf - prev_aperf;
    uint64_t d_mperf = cur_mperf - prev_mperf;

    __uint128_t num = (__uint128_t)base_khz * (__uint128_t)d_aperf;
    __uint128_t khz = num / (__uint128_t)d_mperf;

    if (khz == 0u || khz > (__uint128_t)CPUFREQ_MAX_SANE_KHZ)
        return -ERANGE;

    *out_cur_khz = (uint32_t)khz;
    return 0;
}

int cpufreq_decode_cppc_meta(const struct cpufreq_cppc_raw *raw,
                             uint32_t *out_min_khz,
                             uint32_t *out_base_khz,
                             uint32_t *out_max_khz)
{
    if (!raw || !out_min_khz || !out_base_khz || !out_max_khz)
        return -EINVAL;

    *out_min_khz  = 0u;
    *out_base_khz = 0u;
    *out_max_khz  = 0u;

    if (raw->revision < 2u || raw->num_entries < CPPC_V2_MIN_ENTRIES)
        return -EINVAL;

    /* CPPC v2 (or v3 omitting MHz fields): valid metadata with 0 kHz. */
    if (raw->num_entries < CPPC_V3_FREQ_ENTRIES || raw->nominal_mhz == 0u)
        return 0;

    if (raw->nominal_mhz > CPUFREQ_MAX_SANE_KHZ / 1000u)
        return -ERANGE;

    uint32_t base_khz = raw->nominal_mhz * 1000u;
    uint32_t min_khz  = 0u;
    uint32_t max_khz  = 0u;

    if (raw->lowest_mhz > 0u && raw->lowest_mhz <= raw->nominal_mhz)
        min_khz = raw->lowest_mhz * 1000u;

    if (raw->highest_perf > 0u && raw->nominal_perf > 0u &&
        raw->highest_perf >= raw->nominal_perf) {
        __uint128_t scaled =
            ((__uint128_t)base_khz * (__uint128_t)raw->highest_perf) /
            (__uint128_t)raw->nominal_perf;
        if (scaled == 0u || scaled > (__uint128_t)CPUFREQ_MAX_SANE_KHZ)
            return -ERANGE;
        max_khz = (uint32_t)scaled;
    }

    if (min_khz == 0u && raw->lowest_perf > 0u && raw->nominal_perf > 0u &&
        raw->lowest_perf <= raw->nominal_perf) {
        __uint128_t scaled =
            ((__uint128_t)base_khz * (__uint128_t)raw->lowest_perf) /
            (__uint128_t)raw->nominal_perf;
        if (scaled > 0u && scaled <= (__uint128_t)base_khz)
            min_khz = (uint32_t)scaled;
    }

    *out_min_khz  = min_khz;
    *out_base_khz = base_khz;
    *out_max_khz  = max_khz;
    return 0;
}

enum cpufreq_cpc_space cpufreq_decode_gas_space(const uint8_t *buf, size_t len)
{
    /* ACPI Generic Register Descriptor (Large Resource Data Type 0x82):
     *   byte 0    : 0x82
     *   bytes 1..2: LE16 length == 12 (0x000C)
     *   byte 3    : AddressSpaceId (0x00=SysMem, 0x0A=PCC, 0x7F=FFH)
     *   byte 4    : RegisterBitWidth (0 => unimplemented/null descriptor)
     *   bytes 5..14: BitOffset, AccessSize, Address[8] */
    if (!buf || len < 15u)
        return CPUFREQ_CPC_SPACE_NONE;

    if (buf[0] != 0x82u)
        return CPUFREQ_CPC_SPACE_NONE;

    uint16_t desc_len = (uint16_t)((uint16_t)buf[1] | ((uint16_t)buf[2] << 8));
    if (desc_len != 12u)
        return CPUFREQ_CPC_SPACE_NONE;

    /* Unimplemented register descriptor */
    if (buf[4] == 0u)
        return CPUFREQ_CPC_SPACE_NONE;

    switch (buf[3]) {
    case 0x00u: return CPUFREQ_CPC_SPACE_SYSMEM;
    case 0x0Au: return CPUFREQ_CPC_SPACE_PCC;
    case 0x7Fu: return CPUFREQ_CPC_SPACE_FFH;
    default:    return CPUFREQ_CPC_SPACE_OTHER;
    }
}
