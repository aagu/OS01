#ifndef _ARCH_AARCH64_THERMAL_DTB_H
#define _ARCH_AARCH64_THERMAL_DTB_H

/*
 * arch/aarch64/thermal_dtb.h — BCM2712 AVS RO thermal DTB discovery contract
 *
 * Pure data descriptor populated by dtb_parse_thermal.c during dtb_init()
 * and queried by the AArch64 thermal backend during arch_boot_controllers().
 */

#include <stdbool.h>
#include <stdint.h>

#define BCM2712_AVS_RO_TEMP_STATUS  UINT32_C(0x200)
#define BCM2712_AVS_MIN_MMIO_SIZE   UINT64_C(0x204)

struct aarch64_bcm2712_thermal_desc {
    bool     valid;
    uint64_t mmio_pa;
    uint64_t mmio_size;
    uint32_t status_offset;
    int32_t  slope;
    int32_t  offset;
};

int aarch64_dtb_parse_bcm2712_thermal(const void *blob, uint32_t size,
                                      struct aarch64_bcm2712_thermal_desc *out);

const struct aarch64_bcm2712_thermal_desc *aarch64_bcm2712_thermal_desc_get(void);

#endif /* _ARCH_AARCH64_THERMAL_DTB_H */
