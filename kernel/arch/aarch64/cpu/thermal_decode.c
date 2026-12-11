/* kernel/arch/aarch64/cpu/thermal_decode.c — AArch64 SoC thermal register decoders */
#include <arch/aarch64/thermal_dtb.h>

#include <errno.h>
#include <limits.h>
#include <stddef.h>
#include <stdint.h>

#define BCM2712_AVS_RO_TEMP_STATUS_VALID_MSK  ((1U << 16) | (1U << 10))
#define BCM2712_AVS_RO_TEMP_STATUS_DATA_MSK   0x3FFU

int aarch64_bcm2712_thermal_decode(uint32_t reg_val,
                                   int32_t slope,
                                   int32_t offset,
                                   int32_t *temp_mc)
{
    if (!temp_mc || slope == 0)
        return -EINVAL;
    if (reg_val == 0xFFFFFFFFU)
        return -EIO;
    if ((reg_val & BCM2712_AVS_RO_TEMP_STATUS_VALID_MSK) == 0U)
        return -EAGAIN;

    uint32_t raw = reg_val & BCM2712_AVS_RO_TEMP_STATUS_DATA_MSK;
    int64_t mc = (int64_t)slope * (int64_t)raw + (int64_t)offset;
    if (mc < (int64_t)INT32_MIN || mc > (int64_t)INT32_MAX)
        return -ERANGE;

    *temp_mc = (int32_t)mc;
    return 0;
}

static int32_t qcom_tsens_v2_raw_to_mc(uint32_t raw)
{
    uint32_t masked = raw & QCOM_TSENS_V2_STATUS_TEMP_MSK;
    int32_t deci_c = (masked & 0x800U) != 0U
        ? (int32_t)(masked | 0xFFFFF000U)
        : (int32_t)masked;
    return deci_c * 100;
}

int aarch64_qcom_tsens_v2_validate_srot(uint32_t hw_ver,
                                        uint32_t ctrl,
                                        uint16_t requested_mask,
                                        uint16_t *active_mask_out)
{
    if (!active_mask_out || requested_mask == 0U)
        return -EINVAL;
    if (hw_ver == 0xFFFFFFFFU || hw_ver == 0U || ctrl == 0xFFFFFFFFU)
        return -EIO;

    uint32_t ver_major = (hw_ver >> 28) & 0xFU;
    /* SC8280XP TSENS v2 hardware reports major version 2 or 3 (0x30000000)
     * with the same SROT/TM register layout. */
    if (ver_major != 2U && ver_major != 3U)
        return -ENODEV;
    if ((ctrl & 1U) == 0U)
        return -ENODEV;

    uint16_t sensor_en = (uint16_t)((ctrl >> 3) & 0xFFFFU);
    uint16_t active = (uint16_t)(sensor_en & requested_mask);
    if (active == 0U)
        return -ENODEV;

    *active_mask_out = active;
    return 0;
}

int aarch64_qcom_tsens_v2_decode_status(uint32_t status, int32_t *temp_mc)
{
    if (!temp_mc)
        return -EINVAL;
    if (status == 0xFFFFFFFFU)
        return -EIO;
    if ((status & QCOM_TSENS_V2_STATUS_VALID_BIT) == 0U)
        return -EAGAIN;

    *temp_mc = qcom_tsens_v2_raw_to_mc(status);
    return 0;
}

int aarch64_qcom_tsens_v2_decode_samples(
    const uint32_t samples[QCOM_TSENS_V2_MAX_READ_RETRY],
    int32_t *temp_mc)
{
    if (!samples || !temp_mc)
        return -EINVAL;

    for (unsigned i = 0; i < QCOM_TSENS_V2_MAX_READ_RETRY; ++i) {
        if (samples[i] == 0xFFFFFFFFU)
            return -EIO;
        if ((samples[i] & QCOM_TSENS_V2_STATUS_VALID_BIT) != 0U) {
            *temp_mc = qcom_tsens_v2_raw_to_mc(samples[i]);
            return 0;
        }
    }

    /* Hardware guideline fallback (Linux drivers/thermal/qcom/tsens.c):
     * if none of the 3 reads observed VALID=1, accept a consecutive pair
     * with matching 12-bit LAST_TEMP readings. */
    uint32_t r0 = samples[0] & QCOM_TSENS_V2_STATUS_TEMP_MSK;
    uint32_t r1 = samples[1] & QCOM_TSENS_V2_STATUS_TEMP_MSK;
    uint32_t r2 = samples[2] & QCOM_TSENS_V2_STATUS_TEMP_MSK;
    if (r0 == r1) {
        *temp_mc = qcom_tsens_v2_raw_to_mc(r1);
        return 0;
    }
    if (r1 == r2) {
        *temp_mc = qcom_tsens_v2_raw_to_mc(r2);
        return 0;
    }

    return -EAGAIN;
}
