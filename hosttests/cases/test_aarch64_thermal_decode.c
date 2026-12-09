/* @os01-test
 * id: test_aarch64_thermal_decode
 * layer: host
 * subsystem: monitor
 * timing: strict
 * tier: pr
 * scenarios: [monitor.thermal.aarch64_decode]
 */
/* hosttests/cases/test_aarch64_thermal_decode.c — BCM2712 AVS_RO_TEMP_STATUS decoder tests */
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stddef.h>
#include "test_framework.h"
#include <arch/aarch64/thermal_dtb.h>

#define VALID_BIT10 (1U << 10)
#define VALID_BIT16 (1U << 16)
#define VALID_BOTH  (VALID_BIT10 | VALID_BIT16)

/* ── Test 1: Standard RPi5 coefficients (slope=-550, offset=450000) ─────── */

static void test_standard_rpi5_temperatures(void)
{
    int32_t temp_mc = 0;

    /* raw=727 -> -550 * 727 + 450000 = 50150 mC (50.15 C) */
    assert_eq(0, aarch64_bcm2712_thermal_decode(VALID_BIT10 | 727U, -550, 450000, &temp_mc));
    assert_eq(50150, temp_mc);

    /* raw=818 -> -550 * 818 + 450000 = 100 mC (0.1 C) */
    assert_eq(0, aarch64_bcm2712_thermal_decode(VALID_BIT16 | 818U, -550, 450000, &temp_mc));
    assert_eq(100, temp_mc);

    /* raw=819 -> -550 * 819 + 450000 = -450 mC (-0.45 C) */
    assert_eq(0, aarch64_bcm2712_thermal_decode(VALID_BOTH | 819U, -550, 450000, &temp_mc));
    assert_eq(-450, temp_mc);

    /* raw=663 -> -550 * 663 + 450000 = 85350 mC (85.35 C) */
    assert_eq(0, aarch64_bcm2712_thermal_decode(VALID_BIT10 | 663U, -550, 450000, &temp_mc));
    assert_eq(85350, temp_mc);

    /* Boundary raw=0 -> 450000 mC */
    assert_eq(0, aarch64_bcm2712_thermal_decode(VALID_BIT10 | 0U, -550, 450000, &temp_mc));
    assert_eq(450000, temp_mc);

    /* Boundary raw=1023 -> -550 * 1023 + 450000 = -112650 mC */
    assert_eq(0, aarch64_bcm2712_thermal_decode(VALID_BIT10 | 1023U, -550, 450000, &temp_mc));
    assert_eq(-112650, temp_mc);

    /* Upper unrelated bits are ignored when computing raw (masked to 0x3FF) */
    assert_eq(0, aarch64_bcm2712_thermal_decode(0xFFFE0000U | VALID_BIT10 | 727U, -550, 450000, &temp_mc));
    assert_eq(50150, temp_mc);
}

/* ── Test 2: Valid bit combinations & NOT_READY (-EAGAIN) ──────────────── */

static void test_valid_bits_and_not_ready(void)
{
    int32_t temp_mc = 12345;

    /* Neither bit 10 nor bit 16 set -> -EAGAIN, temp_mc untouched */
    assert_eq(-EAGAIN, aarch64_bcm2712_thermal_decode(727U, -550, 450000, &temp_mc));
    assert_eq(12345, temp_mc);

    /* Other upper bits set, but neither bit 10 nor bit 16 -> -EAGAIN */
    assert_eq(-EAGAIN, aarch64_bcm2712_thermal_decode(0xFFFEFBFFU, -550, 450000, &temp_mc));
    assert_eq(12345, temp_mc);

    /* Only bit 10 set -> OK */
    assert_eq(0, aarch64_bcm2712_thermal_decode(VALID_BIT10 | 727U, -550, 450000, &temp_mc));
    assert_eq(50150, temp_mc);

    /* Only bit 16 set -> OK */
    assert_eq(0, aarch64_bcm2712_thermal_decode(VALID_BIT16 | 727U, -550, 450000, &temp_mc));
    assert_eq(50150, temp_mc);

    /* Both bit 10 and bit 16 set -> OK */
    assert_eq(0, aarch64_bcm2712_thermal_decode(VALID_BOTH | 727U, -550, 450000, &temp_mc));
    assert_eq(50150, temp_mc);
}

/* ── Test 3: Bus fault (0xFFFFFFFF), overflow (-ERANGE), invalid args ──── */

static void test_errors_and_overflow(void)
{
    int32_t temp_mc = 999;

    /* Bus fault / all-ones read -> -EIO */
    assert_eq(-EIO, aarch64_bcm2712_thermal_decode(0xFFFFFFFFU, -550, 450000, &temp_mc));
    assert_eq(999, temp_mc);

    /* Positive int32 overflow -> -ERANGE */
    assert_eq(-ERANGE, aarch64_bcm2712_thermal_decode(VALID_BIT10 | 1023U, 3000000, 0, &temp_mc));
    assert_eq(999, temp_mc);

    /* Negative int32 overflow -> -ERANGE */
    assert_eq(-ERANGE, aarch64_bcm2712_thermal_decode(VALID_BIT10 | 1023U, -3000000, 0, &temp_mc));
    assert_eq(999, temp_mc);

    /* Exact INT32_MAX / INT32_MIN boundaries succeed */
    assert_eq(0, aarch64_bcm2712_thermal_decode(VALID_BIT10 | 1U, 1, INT32_MAX - 1, &temp_mc));
    assert_eq(INT32_MAX, temp_mc);
    assert_eq(0, aarch64_bcm2712_thermal_decode(VALID_BIT10 | 1U, -1, INT32_MIN + 1, &temp_mc));
    assert_eq(INT32_MIN, temp_mc);

    /* Invalid arguments -> -EINVAL */
    assert_eq(-EINVAL, aarch64_bcm2712_thermal_decode(VALID_BIT10 | 727U, 0, 450000, &temp_mc));
    assert_eq(-EINVAL, aarch64_bcm2712_thermal_decode(VALID_BIT10 | 727U, -550, 450000, NULL));
}

TEST_LIST_BEGIN
    TEST_ENTRY(test_standard_rpi5_temperatures),
    TEST_ENTRY(test_valid_bits_and_not_ready),
    TEST_ENTRY(test_errors_and_overflow),
TEST_LIST_END

int main(void)
{
    RUN_ALL_TESTS();
    return __test_stats.failed > 0 ? 1 : 0;
}
