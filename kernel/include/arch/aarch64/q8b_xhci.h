#ifndef ARCH_AARCH64_Q8B_XHCI_H
#define ARCH_AARCH64_Q8B_XHCI_H

#include <arch/aarch64/q8b_platform_res.h>
#include <arch/aarch64/q8b_usb_profile.h>
#include <arch/aarch64/xhci_dma.h>
#include <core/bootinfo.h>
#include <stdint.h>

int aarch64_q8b_xhci_prepare(const struct boot_context *boot);
int q8b_xhci_prepare_profile(const struct boot_context *boot,
                             const struct q8b_usb_profile *profile);
int q8b_xhci_validate_dma(const struct q8b_usb_profile *profile,
                          const struct q8b_smmu_io *io,
                          struct aarch64_xhci_dma_window *out);

const struct q8b_usb_profile *aarch64_q8b_xhci_prepared_profile(void);
int q8b_xhci_attach(const struct q8b_usb_profile *profile);

#endif /* ARCH_AARCH64_Q8B_XHCI_H */
