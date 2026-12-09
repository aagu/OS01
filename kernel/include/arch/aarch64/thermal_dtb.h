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

int aarch64_dtb_parse_bcm2712_thermal(const void *dtb, uint32_t dtb_size,
                                      struct aarch64_bcm2712_thermal_desc *out);

const struct aarch64_bcm2712_thermal_desc *aarch64_bcm2712_thermal_desc_get(void);

int aarch64_thermal_prepare(const struct boot_context *ctx);

int aarch64_bcm2712_thermal_decode(uint32_t reg_val,
                                   int32_t slope,
                                   int32_t offset,
                                   int32_t *temp_mc);

#endif /* _ARCH_AARCH64_THERMAL_DTB_H */
