/* kernel/include/arch/pci_msi.h — Architecture-specific PCI MSI/MSI-X domain interface */
#ifndef _ARCH_PCI_MSI_H
#define _ARCH_PCI_MSI_H

#include <stdint.h>
#include <stdbool.h>
#include <bus/pci/msi.h>

struct pci_device;

struct pci_msi_domain_ops {
    /* Probe whether an active MSI domain is available for @pdev. */
    bool (*supported)(const struct pci_device *pdev);

    /* Allocate @count interrupt resources and populate out_vecs[0..count-1].arch_irq & msg.
     * When @contiguous_pow2 is true (multi-vector MSI), @count must be a power of 2,
     * data[i] == data[0] + i, (data[0] & (count - 1)) == 0, and all addresses match. */
    int  (*alloc_vectors)(const struct pci_device *pdev,
                          uint16_t count,
                          bool contiguous_pow2,
                          struct pci_msi_vector *out_vecs);

    /* Release resources allocated by alloc_vectors (idempotent; auto-unbinds if needed). */
    void (*free_vectors)(const struct pci_device *pdev,
                         struct pci_msi_vector *vecs,
                         uint16_t count);

    /* Bind handler to @vec->arch_irq, publish handler table, and enable on controller. */
    int  (*bind_handler)(const struct pci_device *pdev,
                         struct pci_msi_vector *vec,
                         pci_irq_handler_fn handler,
                         void *ctx,
                         const char *name);

    /* Mask controller line and unbind handler from @vec->arch_irq. */
    int  (*unbind_handler)(const struct pci_device *pdev,
                           struct pci_msi_vector *vec);

    /* Map / unmap MSI-X Table of @table_bytes as UC / Device-nGnRnE. */
    int  (*map_msix_table)(const struct pci_device *pdev,
                           uint64_t table_phys,
                           uint64_t table_bytes,
                           void **out_virt);
    void (*unmap_msix_table)(const struct pci_device *pdev,
                             void *virt,
                             uint64_t table_bytes);
};

/* Weak default returns NULL (defined in kernel/bus/pci/platform.c). */
const struct pci_msi_domain_ops *arch_pci_msi_domain(const struct pci_device *pdev);

#endif /* _ARCH_PCI_MSI_H */
