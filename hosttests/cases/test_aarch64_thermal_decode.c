/* @os01-test
 * id: test_aarch64_thermal_decode
 * layer: host
 * subsystem: monitor
 * timing: strict
 * tier: pr
 * scenarios: [monitor.thermal.aarch64_decode]
 */
/* hosttests/cases/test_aarch64_thermal_decode.c — AArch64 SoC thermal decoder tests */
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

/* ── Test 4: Qualcomm SC8280XP TSENS v2 SROT validation ────────────────── */

static void test_qcom_tsens_v2_srot_validation(void)
{
    uint16_t active_mask = 0xFFFFU;
    /* v2.4.0: major=2, minor=4, step=0 */
    const uint32_t ver_v24 = (2U << 28) | (4U << 16);
    /* TSENS_EN=1, sensors 0..13 enabled (0x3FFF << 3) */
    const uint32_t ctrl_all14 = 1U | (0x3FFFU << 3);

    assert_eq(0, aarch64_qcom_tsens_v2_validate_srot(ver_v24, ctrl_all14,
                                                     QCOM_SC8280XP_TSENS0_CPU_MASK,
                                                     &active_mask));
    assert_eq(QCOM_SC8280XP_TSENS0_CPU_MASK, active_mask);

    /* SC8280XP Dragon Q8B hardware reports HW_VER=0x30000000, CTRL=0x9d61fff9 */
    assert_eq(0, aarch64_qcom_tsens_v2_validate_srot(0x30000000U, 0x9d61fff9U,
                                                     QCOM_SC8280XP_TSENS0_CPU_MASK,
                                                     &active_mask));
    assert_eq(QCOM_SC8280XP_TSENS0_CPU_MASK, active_mask);

    /* Partial enabled CPU sensors (only cpu0 and cpu4 -> bits 1 and 5 -> 0x0022) */
    uint32_t ctrl_partial = 1U | (0x0022U << 3);
    assert_eq(0, aarch64_qcom_tsens_v2_validate_srot(ver_v24, ctrl_partial,
                                                     QCOM_SC8280XP_TSENS0_CPU_MASK,
                                                     &active_mask));
    assert_eq(0x0022U, active_mask);

    /* Wrong major version (v1.x) -> -ENODEV */
    assert_eq(-ENODEV, aarch64_qcom_tsens_v2_validate_srot((1U << 28) | (4U << 16),
                                                           ctrl_all14,
                                                           QCOM_SC8280XP_TSENS0_CPU_MASK,
                                                           &active_mask));

    /* TSENS_EN == 0 -> -ENODEV */
    assert_eq(-ENODEV, aarch64_qcom_tsens_v2_validate_srot(ver_v24,
                                                           (0x3FFFU << 3),
                                                           QCOM_SC8280XP_TSENS0_CPU_MASK,
                                                           &active_mask));

    /* No overlap between enabled sensors and requested CPU mask -> -ENODEV */
    assert_eq(-ENODEV, aarch64_qcom_tsens_v2_validate_srot(ver_v24,
                                                           1U | (0x0001U << 3),
                                                           QCOM_SC8280XP_TSENS0_CPU_MASK,
                                                           &active_mask));

    /* Bus fault / unreadable SROT -> -EIO */
    assert_eq(-EIO, aarch64_qcom_tsens_v2_validate_srot(0xFFFFFFFFU, ctrl_all14,
                                                        QCOM_SC8280XP_TSENS0_CPU_MASK,
                                                        &active_mask));
    assert_eq(-EIO, aarch64_qcom_tsens_v2_validate_srot(0U, ctrl_all14,
                                                        QCOM_SC8280XP_TSENS0_CPU_MASK,
                                                        &active_mask));
    assert_eq(-EIO, aarch64_qcom_tsens_v2_validate_srot(ver_v24, 0xFFFFFFFFU,
                                                        QCOM_SC8280XP_TSENS0_CPU_MASK,
                                                        &active_mask));

    /* Invalid arguments -> -EINVAL */
    assert_eq(-EINVAL, aarch64_qcom_tsens_v2_validate_srot(ver_v24, ctrl_all14, 0U, &active_mask));
    assert_eq(-EINVAL, aarch64_qcom_tsens_v2_validate_srot(ver_v24, ctrl_all14,
                                                           QCOM_SC8280XP_TSENS0_CPU_MASK,
                                                           NULL));
}

/* ── Test 5: Qualcomm TSENS v2 single-status decode (12-bit signed dC) ─── */

static void test_qcom_tsens_v2_decode_status(void)
{
    int32_t temp_mc = 777;
    const uint32_t valid = QCOM_TSENS_V2_STATUS_VALID_BIT;

    /* 45.8 C -> 458 dC -> 45800 mC */
    assert_eq(0, aarch64_qcom_tsens_v2_decode_status(valid | 458U, &temp_mc));
    assert_eq(45800, temp_mc);

    /* 0.0 C -> 0 mC */
    assert_eq(0, aarch64_qcom_tsens_v2_decode_status(valid | 0U, &temp_mc));
    assert_eq(0, temp_mc);

    /* Max positive 12-bit signed: 0x7FF (+2047 dC = +204700 mC) */
    assert_eq(0, aarch64_qcom_tsens_v2_decode_status(valid | 0x7FFU, &temp_mc));
    assert_eq(204700, temp_mc);

    /* Negative: -0.1 C -> 0xFFF (-1 dC = -100 mC) */
    assert_eq(0, aarch64_qcom_tsens_v2_decode_status(valid | 0xFFFU, &temp_mc));
    assert_eq(-100, temp_mc);

    /* Negative: -12.5 C -> -125 dC = 0xF83 -> -12500 mC */
    assert_eq(0, aarch64_qcom_tsens_v2_decode_status(valid | 0xF83U, &temp_mc));
    assert_eq(-12500, temp_mc);

    /* Min negative 12-bit signed: 0x800 (-2048 dC = -204800 mC) */
    assert_eq(0, aarch64_qcom_tsens_v2_decode_status(valid | 0x800U, &temp_mc));
    assert_eq(-204800, temp_mc);

    /* Unrelated status/threshold bits ignored when VALID=1 */
    assert_eq(0, aarch64_qcom_tsens_v2_decode_status(0xFFC00000U | valid | 512U, &temp_mc));
    assert_eq(51200, temp_mc);

    /* VALID=0 -> -EAGAIN, temp_mc untouched */
    temp_mc = 777;
    assert_eq(-EAGAIN, aarch64_qcom_tsens_v2_decode_status(458U, &temp_mc));
    assert_eq(777, temp_mc);

    /* Bus fault 0xFFFFFFFF -> -EIO */
    assert_eq(-EIO, aarch64_qcom_tsens_v2_decode_status(0xFFFFFFFFU, &temp_mc));
    assert_eq(777, temp_mc);

    /* NULL -> -EINVAL */
    assert_eq(-EINVAL, aarch64_qcom_tsens_v2_decode_status(valid | 458U, NULL));
}

/* ── Test 6: Qualcomm TSENS v2 3-sample retry & stable fallback ────────── */

static void test_qcom_tsens_v2_decode_samples(void)
{
    int32_t temp_mc = 555;
    const uint32_t valid = QCOM_TSENS_V2_STATUS_VALID_BIT;

    /* VALID on second sample */
    uint32_t s_valid_mid[3] = { 410U, valid | 425U, 430U };
    assert_eq(0, aarch64_qcom_tsens_v2_decode_samples(s_valid_mid, &temp_mc));
    assert_eq(42500, temp_mc);

    /* No VALID bit, first two readings match -> accept sample[1] */
    uint32_t s_pair01[3] = { 0x00010000U | 480U, 480U, 490U };
    assert_eq(0, aarch64_qcom_tsens_v2_decode_samples(s_pair01, &temp_mc));
    assert_eq(48000, temp_mc);

    /* No VALID bit, second and third readings match -> accept sample[2] */
    uint32_t s_pair12[3] = { 470U, 485U, 0x00020000U | 485U };
    assert_eq(0, aarch64_qcom_tsens_v2_decode_samples(s_pair12, &temp_mc));
    assert_eq(48500, temp_mc);

    /* No VALID bit and all 3 readings differ -> -EAGAIN */
    temp_mc = 555;
    uint32_t s_diff[3] = { 410U, 420U, 430U };
    assert_eq(-EAGAIN, aarch64_qcom_tsens_v2_decode_samples(s_diff, &temp_mc));
    assert_eq(555, temp_mc);

    /* Any sample == 0xFFFFFFFF -> -EIO */
    uint32_t s_eio[3] = { 410U, 0xFFFFFFFFU, valid | 430U };
    assert_eq(-EIO, aarch64_qcom_tsens_v2_decode_samples(s_eio, &temp_mc));
    assert_eq(555, temp_mc);

    /* NULL arguments -> -EINVAL */
    assert_eq(-EINVAL, aarch64_qcom_tsens_v2_decode_samples(NULL, &temp_mc));
    assert_eq(-EINVAL, aarch64_qcom_tsens_v2_decode_samples(s_valid_mid, NULL));
}

TEST_LIST_BEGIN
    TEST_ENTRY(test_standard_rpi5_temperatures),
    TEST_ENTRY(test_valid_bits_and_not_ready),
    TEST_ENTRY(test_errors_and_overflow),
    TEST_ENTRY(test_qcom_tsens_v2_srot_validation),
    TEST_ENTRY(test_qcom_tsens_v2_decode_status),
    TEST_ENTRY(test_qcom_tsens_v2_decode_samples),
TEST_LIST_END

int main(void)
{
    RUN_ALL_TESTS();
    return __test_stats.failed > 0 ? 1 : 0;
}
