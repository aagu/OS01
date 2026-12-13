/* kernel/arch/aarch64/intr/gic_spi_msi.c — shared GICv2 SPI bind/unbind lifecycle
 * for the GICv2m and BCM2712 MIP PCI MSI backends. Backend ops wrappers
 * supply the GIC device, the target byte, and the default handler name;
 * allocation policy stays with each backend. */
#include <arch/aarch64/gic_spi_msi.h>
#include <arch/aarch64/gic.h>
#include <errno.h>

#if defined(OS01_HOST_TEST)
static inline void spi_msi_publish_handlers(void)
{
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}
#else
#include <arch/aarch64/gic_pub.h>

static inline void spi_msi_publish_handlers(void)
{
    arch_publish_handler_table();
}
#endif

static void gic_spi_msi_trampoline(uint32_t intid, uint64_t param, pt_regs_t *regs)
{
    struct pci_msi_vector *vec = (struct pci_msi_vector *)(uintptr_t)param;
    if (vec && vec->handler) {
        vec->handler(intid, vec->ctx, regs);
    }
}

int gic_spi_msi_bind_handler(struct gic_dev *dev, struct pci_msi_vector *vec,
                             pci_irq_handler_fn handler, void *ctx,
                             const char *name, uint8_t target)
{
    if (!vec || !handler) {
        return -EINVAL;
    }
    if (!dev || dev->is_v3 || target == 0U) {
        return -ENOTSUP;
    }

    uint32_t spi = vec->arch_irq;
    if (spi < GIC_INTID_SPI_FIRST || spi >= GIC_HANDLER_MAX || spi >= dev->nr_intids) {
        return -EINVAL;
    }

    /* Set handler/ctx before publishing so the trampoline observes valid
     * state immediately. */
    vec->handler = handler;
    vec->ctx = ctx;

    int rc = gic_register_handler(spi, gic_spi_msi_trampoline,
                                  (uint64_t)(uintptr_t)vec, name);
    if (rc != 0) {
        vec->handler = NULL;
        vec->ctx = NULL;
        return (rc == -2) ? -EBUSY : -EINVAL;
    }

    spi_msi_publish_handlers();

    rc = gic_spi_set_edge(dev, spi, true);
    if (rc != 0) {
        goto fail;
    }

    gic_clear_pending(dev, spi);

    rc = gic_irq_config(dev, spi, true, 0xA0U, target);
    if (rc != 0) {
        goto fail;
    }

    return 0;

fail:
    (void)gic_spi_disable_sync(dev, spi);
    (void)gic_unregister_handler(spi);
    spi_msi_publish_handlers();
    vec->handler = NULL;
    vec->ctx = NULL;
    return rc;
}

int gic_spi_msi_unbind_handler(struct gic_dev *dev, struct pci_msi_vector *vec)
{
    if (!vec) {
        return -EINVAL;
    }
    if (!dev || dev->is_v3) {
        return -ENOTSUP;
    }

    uint32_t spi = vec->arch_irq;
    if (spi < GIC_INTID_SPI_FIRST || spi >= GIC_HANDLER_MAX || spi >= dev->nr_intids) {
        return -EINVAL;
    }

    (void)gic_spi_disable_sync(dev, spi);
    gic_clear_pending(dev, spi);
    (void)gic_unregister_handler(spi);
    spi_msi_publish_handlers();
    return 0;
}
