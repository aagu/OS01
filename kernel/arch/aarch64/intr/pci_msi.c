/* kernel/arch/aarch64/intr/pci_msi.c — AArch64 PCI MSI domain dispatch */
#include <arch/aarch64/pci_msi.h>
#include <arch/aarch64/bcm2712_mip.h>
#include <arch/aarch64/gicv3_its.h>

typedef const struct pci_msi_domain_ops *(*aarch64_msi_domain_getter_fn)(void);

/* Probe order is fixed by bring-up priority: GICv3 ITS, then QEMU virt
 * GICv2m, then RPi 5 BCM2712 MIP. Every entry is a strong reference — the
 * aarch64 intr/ wildcard links all three backends alongside this table. */
static const aarch64_msi_domain_getter_fn s_msi_domain_getters[] = {
    gicv3_its_msi_domain_ops,
    gicv2m_msi_domain_ops,
    bcm2712_mip_msi_domain_ops,
};

const struct pci_msi_domain_ops *arch_pci_msi_domain(const struct pci_device *pdev)
{
    for (size_t i = 0U; i < sizeof(s_msi_domain_getters) / sizeof(s_msi_domain_getters[0]); i++) {
        const struct pci_msi_domain_ops *ops = s_msi_domain_getters[i]();
        if (ops && ops->supported && ops->supported(pdev)) {
            return ops;
        }
    }
    return gicv2m_msi_domain_ops();
}
