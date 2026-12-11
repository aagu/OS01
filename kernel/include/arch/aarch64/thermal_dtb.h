#ifndef _ARCH_AARCH64_THERMAL_DTB_H
#define _ARCH_AARCH64_THERMAL_DTB_H

#include <stdbool.h>
#include <stdint.h>

struct boot_context;

#define BCM2712_AVS_RO_TEMP_STATUS  0x200U
#define BCM2712_AVS_MIN_MMIO_SIZE   0x204ULL

struct aarch64_bcm2712_thermal_desc {
    bool     valid;
    uint64_t mmio_pa;
    uint64_t mmio_size;
    uint32_t status_offset;
    int32_t  slope;
    int32_t  offset;
};

/* Qualcomm SC8280XP (Radxa Dragon Q8B) TSENS v2 — RO MMIO pre-initialized by
 * firmware/TZ (sc8280xp.dtsi: tsens0 TM @ 0x0c263000, SROT @ 0x0c222000). */
#define QCOM_SC8280XP_TSENS0_TM_PA        UINT64_C(0x0c263000)
#define QCOM_SC8280XP_TSENS0_SROT_PA      UINT64_C(0x0c222000)
#define QCOM_SC8280XP_TSENS_MMIO_SIZE     UINT64_C(0x1000)
#define QCOM_TSENS_V2_SROT_HW_VER_OFF     0x0000U
#define QCOM_TSENS_V2_SROT_CTRL_OFF       0x0004U
#define QCOM_TSENS_V2_TM_SN_STATUS_OFF    0x00a0U
#define QCOM_TSENS_V2_TM_MIN_MMIO_SIZE    0x00e0ULL
#define QCOM_TSENS_V2_SROT_MIN_MMIO_SIZE  0x0008ULL
#define QCOM_TSENS_V2_MAX_SENSORS         16U
#define QCOM_TSENS_V2_MAX_READ_RETRY      3U
#define QCOM_TSENS_V2_STATUS_VALID_BIT    (1U << 21)
#define QCOM_TSENS_V2_STATUS_TEMP_MSK     0xFFFU
/* tsens0 sensors 1..8 correspond to cpu0-0-thermal .. cpu7-0-thermal. */
#define QCOM_SC8280XP_TSENS0_CPU_MASK     0x01FEU

struct aarch64_qcom_tsens_desc {
    bool     valid;
    uint64_t tm_pa;
    uint64_t tm_size;
    uint64_t srot_pa;
    uint64_t srot_size;
    uint16_t sensor_mask;
};

int aarch64_dtb_parse_bcm2712_thermal(const void *dtb, uint32_t dtb_size,
                                      struct aarch64_bcm2712_thermal_desc *out);

const struct aarch64_bcm2712_thermal_desc *aarch64_bcm2712_thermal_desc_get(void);
const struct aarch64_qcom_tsens_desc *aarch64_qcom_tsens_desc_get(void);

int aarch64_thermal_prepare(const struct boot_context *ctx);

int aarch64_bcm2712_thermal_decode(uint32_t reg_val,
                                   int32_t slope,
                                   int32_t offset,
                                   int32_t *temp_mc);

int aarch64_qcom_tsens_v2_validate_srot(uint32_t hw_ver,
                                        uint32_t ctrl,
                                        uint16_t requested_mask,
                                        uint16_t *active_mask_out);

int aarch64_qcom_tsens_v2_decode_status(uint32_t status, int32_t *temp_mc);

int aarch64_qcom_tsens_v2_decode_samples(
    const uint32_t samples[QCOM_TSENS_V2_MAX_READ_RETRY],
    int32_t *temp_mc);

#endif /* _ARCH_AARCH64_THERMAL_DTB_H */
