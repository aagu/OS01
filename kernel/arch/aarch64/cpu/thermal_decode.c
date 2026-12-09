/* kernel/arch/aarch64/cpu/thermal_decode.c — BCM2712 AVS RO thermal register decoder */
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
