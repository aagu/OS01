/* kernel/include/arch/aarch64/pci_msi.h — AArch64 PCI MSI domain dispatch interface */
#ifndef OS01_AARCH64_PCI_MSI_H
#define OS01_AARCH64_PCI_MSI_H

#include <arch/pci_msi.h>

struct pci_device;

/* GICv2m (QEMU virt MSI/MSI-X frame) domain backend ops. */
const struct pci_msi_domain_ops *gicv2m_msi_domain_ops(void);

/* Ordered probe GICv3 ITS → GICv2m → BCM2712 MIP; a total mismatch (or
 * NULL pdev) falls back to the GICv2m getter. Strong definition lives in
 * kernel/arch/aarch64/intr/pci_msi.c. */
const struct pci_msi_domain_ops *arch_pci_msi_domain(const struct pci_device *pdev);

#endif /* OS01_AARCH64_PCI_MSI_H */
