/* @os01-test
 * id: test_aarch64_thermal_suite
 * layer: host
 * subsystem: monitor
 * timing: strict
 * tier: pr
 * link: aarch64-thermal-suite
 * scenarios: [monitor.thermal.aarch64_decode, monitor.thermal.aarch64_dtb]
 */
/* Aggregated AArch64 thermal host suite (13 cases: 6 decode + 7 dtb). */
#include "test_framework.h"
#include <arch/aarch64/thermal_dtb.h>
#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* ── Decode cases (from test_aarch64_thermal_decode.c) ── */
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


HOST_CASE(aarch64_thermal_suite, standard_rpi5_temperatures, NULL, test_standard_rpi5_temperatures, NULL);
HOST_CASE(aarch64_thermal_suite, valid_bits_and_not_ready, NULL, test_valid_bits_and_not_ready, NULL);
HOST_CASE(aarch64_thermal_suite, errors_and_overflow, NULL, test_errors_and_overflow, NULL);
HOST_CASE(aarch64_thermal_suite, qcom_tsens_v2_srot_validation, NULL, test_qcom_tsens_v2_srot_validation, NULL);
HOST_CASE(aarch64_thermal_suite, qcom_tsens_v2_decode_status, NULL, test_qcom_tsens_v2_decode_status, NULL);
HOST_CASE(aarch64_thermal_suite, qcom_tsens_v2_decode_samples, NULL, test_qcom_tsens_v2_decode_samples, NULL);

/* ── DTB parser cases (from test_aarch64_thermal_dtb.c) ── */
#define FDT_MAGIC       UINT32_C(0xd00dfeed)
#define FDT_BEGIN_NODE  1U
#define FDT_END_NODE    2U
#define FDT_PROP        3U
#define FDT_NOP         4U
#define FDT_END         9U

struct fdt_builder {
    uint8_t  dt_struct[4096];
    uint32_t s_len;
    uint8_t  dt_strings[1024];
    uint32_t str_len;
};

static void fb_init(struct fdt_builder *fb)
{
    memset(fb, 0, sizeof(*fb));
}

static void fb_u32(struct fdt_builder *fb, uint32_t v)
{
    assert_true(fb->s_len + 4U <= sizeof(fb->dt_struct));
    fb->dt_struct[fb->s_len++] = (uint8_t)(v >> 24);
    fb->dt_struct[fb->s_len++] = (uint8_t)(v >> 16);
    fb->dt_struct[fb->s_len++] = (uint8_t)(v >> 8);
    fb->dt_struct[fb->s_len++] = (uint8_t)(v);
}

static uint32_t fb_add_str(struct fdt_builder *fb, const char *s)
{
    uint32_t off = fb->str_len;
    size_t n = strlen(s) + 1U;
    assert_true(fb->str_len + n <= sizeof(fb->dt_strings));
    memcpy(fb->dt_strings + off, s, n);
    fb->str_len += (uint32_t)n;
    return off;
}

static void fb_begin(struct fdt_builder *fb, const char *name)
{
    fb_u32(fb, FDT_BEGIN_NODE);
    size_t n = strlen(name) + 1U;
    assert_true(fb->s_len + ((n + 3U) & ~3U) <= sizeof(fb->dt_struct));
    memcpy(fb->dt_struct + fb->s_len, name, n);
    fb->s_len += (uint32_t)n;
    while (fb->s_len & 3U)
        fb->dt_struct[fb->s_len++] = 0U;
}

static void fb_end(struct fdt_builder *fb)
{
    fb_u32(fb, FDT_END_NODE);
}

static void fb_prop_bytes(struct fdt_builder *fb, const char *name,
                          const void *data, uint32_t len)
{
    uint32_t soff = fb_add_str(fb, name);
    fb_u32(fb, FDT_PROP);
    fb_u32(fb, len);
    fb_u32(fb, soff);
    assert_true(fb->s_len + ((len + 3U) & ~3U) <= sizeof(fb->dt_struct));
    if (len > 0U)
        memcpy(fb->dt_struct + fb->s_len, data, len);
    fb->s_len += len;
    while (fb->s_len & 3U)
        fb->dt_struct[fb->s_len++] = 0U;
}

static void fb_prop_str(struct fdt_builder *fb, const char *name, const char *val)
{
    fb_prop_bytes(fb, name, val, (uint32_t)(strlen(val) + 1U));
}

static void fb_prop_u32(struct fdt_builder *fb, const char *name, uint32_t v)
{
    uint8_t b[4] = {
        (uint8_t)(v >> 24), (uint8_t)(v >> 16),
        (uint8_t)(v >> 8), (uint8_t)v
    };
    fb_prop_bytes(fb, name, b, 4U);
}

static void fb_prop_u32s(struct fdt_builder *fb, const char *name,
                         const uint32_t *vals, uint32_t count)
{
    uint8_t b[64];
    assert_true(count * 4U <= sizeof(b));
    for (uint32_t i = 0; i < count; i++) {
        b[i * 4U + 0U] = (uint8_t)(vals[i] >> 24);
        b[i * 4U + 1U] = (uint8_t)(vals[i] >> 16);
        b[i * 4U + 2U] = (uint8_t)(vals[i] >> 8);
        b[i * 4U + 3U] = (uint8_t)(vals[i]);
    }
    fb_prop_bytes(fb, name, b, count * 4U);
}

static void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)(v);
}

static uint32_t fb_finish(struct fdt_builder *fb, uint8_t *out, uint32_t cap)
{
    fb_u32(fb, FDT_END);
    uint32_t off_struct = 40U;
    uint32_t off_strings = off_struct + fb->s_len;
    uint32_t totalsize = off_strings + fb->str_len;
    assert_true(totalsize <= cap);
    memset(out, 0, totalsize);
    put_be32(out + 0U, FDT_MAGIC);
    put_be32(out + 4U, totalsize);
    put_be32(out + 8U, off_struct);
    put_be32(out + 12U, off_strings);
    put_be32(out + 16U, 40U); /* off_mem_rsvmap */
    put_be32(out + 20U, 17U); /* version */
    put_be32(out + 24U, 16U); /* last_comp_version */
    put_be32(out + 28U, 0U);  /* boot_cpuid_phys */
    put_be32(out + 32U, fb->str_len);
    put_be32(out + 36U, fb->s_len);
    memcpy(out + off_struct, fb->dt_struct, fb->s_len);
    memcpy(out + off_strings, fb->dt_strings, fb->str_len);
    return totalsize;
}

struct rpi5_dtb_opts {
    bool     add_deep_unrelated;
    bool     use_linux_phandle;
    const char *soc_status;
    const char *avs_status;
    const char *thermal_status;
    const char *tz_root_status;
    const char *cpu_tz_status;
    int      sensor_cells_mode;   /* 0=normal(0), 1=missing, 2=value 1 */
    bool     sensor_ref_8bytes;
    int      coeff_mode;          /* 0=normal(-550,450000), 1=missing, 2=4bytes, 3=12bytes, 4=slope0 */
    uint32_t reg_addr;
    uint32_t reg_size;
    uint32_t range_parent_hi;
};

static void default_opts(struct rpi5_dtb_opts *o)
{
    memset(o, 0, sizeof(*o));
    o->reg_addr = 0x7d542000U;
    o->reg_size = 0xf00U;
    o->range_parent_hi = 0x10U;
}

static uint32_t build_rpi5_dtb(const struct rpi5_dtb_opts *o, uint8_t *buf, uint32_t cap)
{
    struct fdt_builder fb;
    fb_init(&fb);

    fb_begin(&fb, "");
    fb_prop_u32(&fb, "#address-cells", 2U);
    fb_prop_u32(&fb, "#size-cells", 1U);

    if (o->add_deep_unrelated) {
        for (int i = 0; i < 15; i++)
            fb_begin(&fb, "deep-node");
        fb_prop_str(&fb, "compatible", "vendor,deep-leaf");
        for (int i = 0; i < 15; i++)
            fb_end(&fb);
    }

    fb_begin(&fb, "soc@107c000000");
    fb_prop_u32(&fb, "#address-cells", 1U);
    fb_prop_u32(&fb, "#size-cells", 1U);
    if (o->soc_status)
        fb_prop_str(&fb, "status", o->soc_status);
    /* ranges: child=0x7c000000 -> parent=(range_parent_hi<<32)|0x7c000000, size=0x04000000 */
    uint32_t ranges[4] = { 0x7c000000U, o->range_parent_hi, 0x7c000000U, 0x04000000U };
    fb_prop_u32s(&fb, "ranges", ranges, 4U);

    fb_begin(&fb, "avs-monitor@7d542000");
    static const char avs_compat[] = "brcm,bcm2711-avs-monitor\0syscon\0simple-mfd";
    fb_prop_bytes(&fb, "compatible", avs_compat, sizeof(avs_compat));
    if (o->avs_status)
        fb_prop_str(&fb, "status", o->avs_status);
    uint32_t reg[2] = { o->reg_addr, o->reg_size };
    fb_prop_u32s(&fb, "reg", reg, 2U);

    fb_begin(&fb, "thermal");
    fb_prop_str(&fb, "compatible", "brcm,bcm2711-thermal");
    if (o->thermal_status)
        fb_prop_str(&fb, "status", o->thermal_status);
    if (o->sensor_cells_mode == 0)
        fb_prop_u32(&fb, "#thermal-sensor-cells", 0U);
    else if (o->sensor_cells_mode == 2)
        fb_prop_u32(&fb, "#thermal-sensor-cells", 1U);
    if (o->use_linux_phandle)
        fb_prop_u32(&fb, "linux,phandle", 0x42U);
    else
        fb_prop_u32(&fb, "phandle", 0x42U);
    fb_end(&fb); /* thermal */

    fb_end(&fb); /* avs-monitor */
    fb_end(&fb); /* soc */

    fb_begin(&fb, "thermal-zones");
    if (o->tz_root_status)
        fb_prop_str(&fb, "status", o->tz_root_status);

    fb_begin(&fb, "cpu-thermal");
    if (o->cpu_tz_status)
        fb_prop_str(&fb, "status", o->cpu_tz_status);
    if (o->sensor_ref_8bytes) {
        uint32_t sref[2] = { 0x42U, 0U };
        fb_prop_u32s(&fb, "thermal-sensors", sref, 2U);
    } else {
        fb_prop_u32(&fb, "thermal-sensors", 0x42U);
    }
    if (o->coeff_mode == 0) {
        uint32_t coeff[2] = { (uint32_t)(int32_t)-550, 450000U };
        fb_prop_u32s(&fb, "coefficients", coeff, 2U);
    } else if (o->coeff_mode == 2) {
        fb_prop_u32(&fb, "coefficients", (uint32_t)(int32_t)-550);
    } else if (o->coeff_mode == 3) {
        uint32_t coeff[3] = { (uint32_t)(int32_t)-550, 450000U, 0U };
        fb_prop_u32s(&fb, "coefficients", coeff, 3U);
    } else if (o->coeff_mode == 4) {
        uint32_t coeff[2] = { 0U, 450000U };
        fb_prop_u32s(&fb, "coefficients", coeff, 2U);
    }
    fb_end(&fb); /* cpu-thermal */

    fb_end(&fb); /* thermal-zones */
    fb_end(&fb); /* root */

    return fb_finish(&fb, buf, cap);
}

static void test_valid_rpi5_dtb(void)
{
    uint8_t blob[4096];
    struct rpi5_dtb_opts o;
    default_opts(&o);
    uint32_t sz = build_rpi5_dtb(&o, blob, sizeof(blob));

    struct aarch64_bcm2712_thermal_desc d;
    assert_eq(aarch64_dtb_parse_bcm2712_thermal(blob, sz, &d), 0);
    assert_true(d.valid);
    assert_eq(d.mmio_pa, UINT64_C(0x107d542000));
    assert_eq(d.mmio_size, UINT64_C(0xf00));
    assert_eq(d.status_offset, BCM2712_AVS_RO_TEMP_STATUS);
    assert_eq(d.slope, -550);
    assert_eq(d.offset, 450000);
}

static void test_deep_unrelated_subtree_and_linux_phandle(void)
{
    uint8_t blob[4096];
    struct rpi5_dtb_opts o;
    default_opts(&o);
    o.add_deep_unrelated = true;
    o.use_linux_phandle = true;
    uint32_t sz = build_rpi5_dtb(&o, blob, sizeof(blob));

    struct aarch64_bcm2712_thermal_desc d;
    assert_eq(aarch64_dtb_parse_bcm2712_thermal(blob, sz, &d), 0);
    assert_true(d.valid);
    assert_eq(d.mmio_pa, UINT64_C(0x107d542000));
    assert_eq(d.slope, -550);
    assert_eq(d.offset, 450000);
}

static void test_disabled_any_level_rejected(void)
{
    uint8_t blob[4096];
    struct aarch64_bcm2712_thermal_desc d;
    for (int which = 0; which < 5; which++) {
        struct rpi5_dtb_opts o;
        default_opts(&o);
        if (which == 0) o.soc_status = "disabled";
        if (which == 1) o.avs_status = "disabled";
        if (which == 2) o.thermal_status = "disabled";
        if (which == 3) o.tz_root_status = "disabled";
        if (which == 4) o.cpu_tz_status = "disabled";
        uint32_t sz = build_rpi5_dtb(&o, blob, sizeof(blob));
        assert_true(aarch64_dtb_parse_bcm2712_thermal(blob, sz, &d) < 0);
        assert_false(d.valid);
    }
}

static void test_sensor_cells_and_ref_validation(void)
{
    uint8_t blob[4096];
    struct aarch64_bcm2712_thermal_desc d;

    struct rpi5_dtb_opts o;
    default_opts(&o);
    o.sensor_cells_mode = 1; /* missing */
    uint32_t sz = build_rpi5_dtb(&o, blob, sizeof(blob));
    assert_true(aarch64_dtb_parse_bcm2712_thermal(blob, sz, &d) < 0);
    assert_false(d.valid);

    default_opts(&o);
    o.sensor_cells_mode = 2; /* <1> */
    sz = build_rpi5_dtb(&o, blob, sizeof(blob));
    assert_true(aarch64_dtb_parse_bcm2712_thermal(blob, sz, &d) < 0);
    assert_false(d.valid);

    default_opts(&o);
    o.sensor_ref_8bytes = true;
    sz = build_rpi5_dtb(&o, blob, sizeof(blob));
    assert_true(aarch64_dtb_parse_bcm2712_thermal(blob, sz, &d) < 0);
    assert_false(d.valid);
}

static void test_coefficients_validation(void)
{
    uint8_t blob[4096];
    struct aarch64_bcm2712_thermal_desc d;
    for (int mode = 1; mode <= 4; mode++) {
        struct rpi5_dtb_opts o;
        default_opts(&o);
        o.coeff_mode = mode;
        uint32_t sz = build_rpi5_dtb(&o, blob, sizeof(blob));
        assert_true(aarch64_dtb_parse_bcm2712_thermal(blob, sz, &d) < 0);
        assert_false(d.valid);
    }
}

static void test_reg_bounds_alignment_and_pa_limit(void)
{
    uint8_t blob[4096];
    struct aarch64_bcm2712_thermal_desc d;

    /* size < 0x204 */
    struct rpi5_dtb_opts o;
    default_opts(&o);
    o.reg_size = 0x200U;
    uint32_t sz = build_rpi5_dtb(&o, blob, sizeof(blob));
    assert_true(aarch64_dtb_parse_bcm2712_thermal(blob, sz, &d) < 0);
    assert_false(d.valid);

    /* unaligned PA */
    default_opts(&o);
    o.reg_addr = 0x7d542002U;
    sz = build_rpi5_dtb(&o, blob, sizeof(blob));
    assert_true(aarch64_dtb_parse_bcm2712_thermal(blob, sz, &d) < 0);
    assert_false(d.valid);

    /* PA above 1 TiB AARCH64_PT_PA_LIMIT */
    default_opts(&o);
    o.range_parent_hi = 0x100U; /* 0x100_7d542000 > 0x100_00000000 */
    sz = build_rpi5_dtb(&o, blob, sizeof(blob));
    assert_true(aarch64_dtb_parse_bcm2712_thermal(blob, sz, &d) < 0);
    assert_false(d.valid);
}

static void test_malformed_and_qemu_virt_dtb(void)
{
    struct aarch64_bcm2712_thermal_desc d;
    uint8_t blob[4096];

    /* NULL / tiny / truncated */
    assert_eq(aarch64_dtb_parse_bcm2712_thermal(NULL, 100U, &d), -EINVAL);
    assert_false(d.valid);

    struct rpi5_dtb_opts o;
    default_opts(&o);
    uint32_t sz = build_rpi5_dtb(&o, blob, sizeof(blob));
    assert_true(aarch64_dtb_parse_bcm2712_thermal(blob, sz / 2U, &d) < 0);
    assert_false(d.valid);

    /* QEMU virt style DTB (no AVS monitor) */
    struct fdt_builder fb;
    fb_init(&fb);
    fb_begin(&fb, "");
    fb_prop_str(&fb, "compatible", "linux,dummy-virt");
    fb_begin(&fb, "pl011@9000000");
    fb_prop_str(&fb, "compatible", "arm,pl011");
    fb_end(&fb);
    fb_end(&fb);
    sz = fb_finish(&fb, blob, sizeof(blob));
    assert_eq(aarch64_dtb_parse_bcm2712_thermal(blob, sz, &d), -ENODEV);
    assert_false(d.valid);
}


HOST_CASE(aarch64_thermal_suite, valid_rpi5_dtb, NULL, test_valid_rpi5_dtb, NULL);
HOST_CASE(aarch64_thermal_suite, deep_unrelated_subtree_and_linux_phandle, NULL, test_deep_unrelated_subtree_and_linux_phandle, NULL);
HOST_CASE(aarch64_thermal_suite, disabled_any_level_rejected, NULL, test_disabled_any_level_rejected, NULL);
HOST_CASE(aarch64_thermal_suite, sensor_cells_and_ref_validation, NULL, test_sensor_cells_and_ref_validation, NULL);
HOST_CASE(aarch64_thermal_suite, coefficients_validation, NULL, test_coefficients_validation, NULL);
HOST_CASE(aarch64_thermal_suite, reg_bounds_alignment_and_pa_limit, NULL, test_reg_bounds_alignment_and_pa_limit, NULL);
HOST_CASE(aarch64_thermal_suite, malformed_and_qemu_virt_dtb, NULL, test_malformed_and_qemu_virt_dtb, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
