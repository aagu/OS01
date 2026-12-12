/* kernel/bus/pci/platform.c — Weak platform backend provider for PCI subsystem */
#include <arch/pci.h>
#include <arch/pci_msi.h>
#include <bus/pci/msi.h>
#include <stddef.h>

__attribute__((weak)) const struct pci_backend *arch_pci_backend(void)
{
    return NULL;
}

__attribute__((weak)) const struct pci_msi_domain_ops *arch_pci_msi_domain(const struct pci_device *pdev)
{
    (void)pdev;
    return NULL;
}

__attribute__((weak)) void pci_free_irq_vectors(struct pci_device *pdev)
{
    (void)pdev;
}
