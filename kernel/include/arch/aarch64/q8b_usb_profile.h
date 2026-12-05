#ifndef ARCH_AARCH64_Q8B_USB_PROFILE_H
#define ARCH_AARCH64_Q8B_USB_PROFILE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define Q8B_USB_MAX_HUB_PORTS 4u

struct boot_device_info;
struct uefi_boot_devpath_view;

struct q8b_usb_profile {
    uint32_t profile_id;
    const char *bios_vendor;
    const char *bios_version;
    const char *sys_manufacturer;
    const char *sys_product;
    const char *board_product;
    const char *board_version;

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

/* Read-only qualification table lookup. Returns NULL for ID 0 or unknown ID.
 * Production entries remain disabled/absent until Task 1 hardware forensics
 * are recorded and verified. */
static inline const struct q8b_usb_profile *q8b_usb_profile_lookup(uint32_t profile_id)
{
    (void)profile_id;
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
