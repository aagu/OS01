/* kernel/include/bus/pci/devres.h — PCI managed device resources (OSREF-4 Phase 2) */
#ifndef _KERNEL_BUS_PCI_DEVRES_H
#define _KERNEL_BUS_PCI_DEVRES_H

#include <bus/pci/pci.h>
#include <bus/pci/msi.h>
#include <stdint.h>

struct devm_pci_irq_info {
    enum pci_irq_mode mode;    /* PCI_IRQ_MODE_MSIX / MSI / INTX / NONE */
    uint32_t          irq_id;  /* arch IRQ vector (MSI/MSI-X) or GSI (INTx) */
    void             *handle;  /* opaque handle for optional devm_pci_free_irq() */
};

/* Managed PCI BAR MMIO mappings (unmap via pci_backend->unmap_mmio if provided) */
int  devm_pci_iomap_range(struct pci_device *pdev, unsigned int bar_index,
                          uint64_t offset, uint64_t length, void **out_virt);
int  devm_pci_map_bar_mmio(struct pci_device *pdev, unsigned int bar_index,
                           uint64_t min_size, uint64_t *phys_out,
                           void **virt_out, uint64_t *len_out);

/* Managed PCI IRQ acquisition with MSI-X -> MSI -> INTx fallback.
 * If flags == 0, defaults to PCI_IRQ_FLAG_MSIX | PCI_IRQ_FLAG_MSI | PCI_IRQ_FLAG_INTX.
 * Returns 0 on success (filling out_info if non-NULL), -ENODEV if no tier succeeded,
 * or negative errno on invalid arguments / OOM. */
int  devm_pci_request_irq(struct pci_device *pdev, uint32_t flags,
                          pci_irq_handler_fn handler, void *ctx,
                          const char *name, struct devm_pci_irq_info *out_info);

/* Optional early release of an IRQ acquired via devm_pci_request_irq(). */
void devm_pci_free_irq(struct pci_device *pdev, void *handle);

#endif /* _KERNEL_BUS_PCI_DEVRES_H */
