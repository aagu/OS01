#ifndef ARCH_AARCH64_Q8B_USB_PROFILE_H
#define ARCH_AARCH64_Q8B_USB_PROFILE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define Q8B_USB_MAX_HUB_PORTS 4u

struct boot_device_info;
struct uefi_boot_devpath_view;

struct q8b_smbios_id {
    const char *bios_vendor;
    const char *bios_version;
    const char *sys_manufacturer;
    const char *sys_product;
    const char *board_product;
    const char *board_version;
};

#define Q8B_DRAGON_SMBIOS_ID_INIT { \
    .bios_vendor = "Qualcomm Technologies, Inc.", \
    .bios_version = "6.0.261015.BOOT.MXF.1.1.c1-00167-MAKENA-1", \
    .sys_manufacturer = "Radxa Computer Co., Ltd.", \
    .sys_product = "Radxa Dragon Q8B", \
    .board_product = "RS782-D4S32W0X31", \
    .board_version = "V1.306", \
}

struct q8b_usb_profile {
    uint32_t profile_id;
    struct q8b_smbios_id smbios;

    /* Expected UEFI DevicePath controller prefix and ordered USB port chain */
    const uint8_t *uefi_prefix;
    size_t uefi_prefix_len;
    uint8_t usb_port_count;
    uint8_t usb_ports[Q8B_USB_MAX_HUB_PORTS];

    /* Kernel-side xHCI topology target */
    uint8_t root_port;
    uint8_t depth;
    uint32_t route;

    /* Verified MMIO & SMMU resources */
    uint64_t xhci_mmio_base;
    uint64_t xhci_mmio_size;
    uint64_t dwc3_mmio_base;
    uint64_t dwc3_mmio_size;
    uint64_t smmu_base;
    uint64_t smmu_size;
    uint16_t smmu_sid;
    uint16_t smmu_sid_mask;
    uint16_t smmu_max_readable_smrg;

    /* Verified DMA aperture and access contract */
    uint64_t dma_min_pa;
    uint64_t dma_limit_pa;
    bool ac64_allowed;
    bool split_mmio_64;
};

/* Read-only qualification table lookup. Returns NULL for ID 0 or unknown ID. */
static inline const struct q8b_usb_profile *q8b_usb_profile_lookup(uint32_t profile_id)
{
    static const uint8_t k_q8b_v1_prefix[6] = {
        0x01u, 0x01u, 0x06u, 0x00u, 0x00u, 0x82u
    };
    static const struct q8b_usb_profile k_q8b_v1_profile = {
        .profile_id = 1u,
        .smbios = Q8B_DRAGON_SMBIOS_ID_INIT,
        .uefi_prefix = k_q8b_v1_prefix,
        .uefi_prefix_len = sizeof(k_q8b_v1_prefix),
        .usb_port_count = 1u,
        .usb_ports = { 0x00u },
        .root_port = 1u,
        .depth = 0u,
        .route = 0u,
        .xhci_mmio_base = UINT64_C(0x0a400000),
        .xhci_mmio_size = UINT64_C(0x10000),
        .dwc3_mmio_base = UINT64_C(0x0a400000),
        .dwc3_mmio_size = UINT64_C(0x10000),
        .smmu_base = UINT64_C(0x15000000),
        .smmu_size = UINT64_C(0x100000),
        .smmu_sid = 0x0800u,
        .smmu_sid_mask = 0x0000u,
        .smmu_max_readable_smrg = 162u,
        .dma_min_pa = UINT64_C(0x80000000),
        .dma_limit_pa = UINT64_C(0xc80000000),
        .ac64_allowed = true,
        .split_mmio_64 = false,
    };

    if (profile_id == 1u)
        return &k_q8b_v1_profile;
    return (const struct q8b_usb_profile *)0;
}

/* Match a bounded single-instance UEFI DevicePath against a Q8B profile's
 * controller prefix, ordered USB nodes, and valid GPT Hard Drive node.
 * Returns:
 *   0       : qualified match with valid GPT HD node written to *hd_out
 *  -19 (-ENODEV): non-matching prefix, USB route, or malformed/multi-instance path
 *  -22 (-EINVAL): target USB route matched, but GPT HD node missing/invalid (blocks EBS) */
int q8b_usb_match_devpath(const struct q8b_usb_profile *profile,
                          const struct uefi_boot_devpath_view *view,
                          struct boot_device_info *hd_out);

#endif /* ARCH_AARCH64_Q8B_USB_PROFILE_H */
