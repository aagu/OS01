/* kernel/arch/aarch64/intr/pci_msi_table.c — shared MSI-X table unmap for
 * the AArch64 PCI MSI backends (GICv2m, BCM2712 MIP, GICv3 ITS). Kept
 * separate from the dispatcher and the SPI lifecycle so backend mapping
 * paths can be linked and verified independently. */
#include <arch/aarch64/pci_msi.h>

void aarch64_msi_unmap_table_noop(const struct pci_device *pdev,
                                  void *virt, uint64_t table_bytes)
{
    /* MSI-X table windows are pre-mapped Device-nGnRnE PCI/RP1 MMIO and
     * stay intact across a single vector teardown. */
    (void)pdev;
    (void)virt;
    (void)table_bytes;
}
