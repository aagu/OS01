/* kernel/include/arch/aarch64/gic_spi_msi.h — Shared GICv2 SPI bind/unbind for PCI MSI backends */
#ifndef OS01_AARCH64_GIC_SPI_MSI_H
#define OS01_AARCH64_GIC_SPI_MSI_H

#include <stdint.h>
#include <arch/pci_msi.h>

struct gic_dev;

/* Bind @handler to the SPI in @vec->arch_irq through the shared MSI
 * trampoline and enable it for the caller-supplied target byte. The
 * backend owns allocation policy and the default handler name; @name is
 * passed through as-is. Returns 0, -EINVAL (bad vector/handler/SPI range),
 * -ENOTSUP (no GIC device, GICv3, or zero target byte), or -EBUSY when a
 * handler is already registered on the SPI. */
int gic_spi_msi_bind_handler(struct gic_dev *dev, struct pci_msi_vector *vec,
                             pci_irq_handler_fn handler, void *ctx,
                             const char *name, uint8_t target);

/* Inverse of gic_spi_msi_bind_handler: sync-disable the SPI, clear
 * pending, unregister the shared trampoline, and publish. The vector's
 * registered/handler/ctx fields stay owned by the caller. */
int gic_spi_msi_unbind_handler(struct gic_dev *dev, struct pci_msi_vector *vec);

#endif /* OS01_AARCH64_GIC_SPI_MSI_H */
