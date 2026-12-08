/* kernel/arch/aarch64/intr/bcm2712_mip_msi.c — RPi 5 BCM2712 MIP PCI MSI / MSI-X domain backend */
#include <arch/pci_msi.h>
#include <arch/aarch64/bcm2712_mip.h>
#include <arch/aarch64/gic.h>
#include <arch/aarch64/ipi.h>
#include <arch/aarch64/pcie.h>
#include <arch/aarch64/rp1_pcie.h>
#include <bus/pci/pci.h>
#include <errno.h>
#include <string.h>

#if defined(OS01_HOST_TEST)
static const struct aarch64_rp1_irq_platform *s_test_plat = NULL;

void bcm2712_mip_msi_set_platform_for_test(const struct aarch64_rp1_irq_platform *p)
{
    s_test_plat = p;
}

static const struct aarch64_rp1_irq_platform *mip_msi_platform(void)
{
    return s_test_plat;
}

static inline void mip_msi_publish_handlers(void)
{
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

#define MIP_MSI_LOCK_IRQ(flags)   do { (void)(flags); } while (0)
#define MIP_MSI_UNLOCK_IRQ(flags) do { (void)(flags); } while (0)
#else
#include <arch/aarch64/gic_pub.h>
#include <arch/spinlock.h>

static spinlock_T s_mip_msi_lock = { .lock = 1UL };

static const struct aarch64_rp1_irq_platform *mip_msi_platform(void)
{
    return aarch64_rp1_irq_platform_get();
}

static inline void mip_msi_publish_handlers(void)
{
    arch_publish_handler_table();
}

#define MIP_MSI_LOCK_IRQ(flags)   do { (flags) = spin_lock_irqsave(&s_mip_msi_lock); } while (0)
#define MIP_MSI_UNLOCK_IRQ(flags) spin_unlock_irqrestore(&s_mip_msi_lock, (flags))
#endif

extern int aarch64_pci_map_mmio_dev(const struct pci_device *pdev,
                                    uint64_t cpu_phys,
                                    uint64_t length,
                                    void **out_virt) __attribute__((weak));

static struct aarch64_rp1_msi_window s_mip_msi_win;
static bool s_mip_has_win = false;
static uint32_t s_mip_active_vecs = 0U;

static bool mip_msi_platform_ready(const struct aarch64_rp1_irq_platform *p,
                                   struct gic_dev **out_dev)
{
    if (!p || !p->valid || !p->desc.valid || p->desc.msi_pci_addr == 0ULL) {
        return false;
    }

    struct gic_dev *dev = gic_dev_current();
    if (!dev || dev->is_v3 || gic_target_bit_get(0U) == 0U) {
        return false;
    }

    uint32_t base_spi = p->desc.base_spi;
    uint32_t offset = p->desc.offset;
    uint32_t count = p->desc.count;
    if (count == 0U || offset >= 64U || count > 64U - offset) {
        return false;
    }

    uint32_t hw_cap = dev->nr_intids;
    if (hw_cap > GIC_HANDLER_MAX) {
        hw_cap = GIC_HANDLER_MAX;
    }
    if ((uint64_t)GIC_INTID_SPI_FIRST + base_spi + offset + count > hw_cap) {
        return false;
    }

    if (out_dev) {
        *out_dev = dev;
    }
    return true;
}

static bool bcm2712_mip_msi_supported(const struct pci_device *pdev)
{
    if (!pdev) {
        return false;
    }
    const struct aarch64_rp1_irq_platform *p = mip_msi_platform();
    return mip_msi_platform_ready(p, NULL);
}

static int bcm2712_mip_msi_alloc_vectors(const struct pci_device *pdev,
                                         uint16_t count,
                                         bool contiguous_pow2,
                                         struct pci_msi_vector *out_vecs)
{
    if (!pdev || !out_vecs || count == 0U || count > PCI_MSI_MAX_VECTORS_PER_DEV) {
        return -EINVAL;
    }
    if (contiguous_pow2 && (count & (count - 1U)) != 0U) {
        return -EINVAL;
    }

    const struct aarch64_rp1_irq_platform *p = mip_msi_platform();
    if (!mip_msi_platform_ready(p, NULL)) {
        return -ENOTSUP;
    }

    uint64_t flags = 0;
    bool claimed_here = false;

    MIP_MSI_LOCK_IRQ(flags);
    if (!s_mip_has_win) {
        int wrc = aarch64_rp1_msi_window_claim(p, &s_mip_msi_win);
        if (wrc != 0) {
            MIP_MSI_UNLOCK_IRQ(flags);
            return wrc;
        }
        s_mip_has_win = true;
        claimed_here = true;
    }

    uint32_t hw_slots[PCI_MSI_MAX_VECTORS_PER_DEV];
    uint32_t intids[PCI_MSI_MAX_VECTORS_PER_DEV];
    int rc = bcm2712_mip_alloc_slots(p, count, contiguous_pow2, hw_slots, intids);
    if (rc != 0) {
        if (claimed_here && s_mip_active_vecs == 0U) {
            (void)aarch64_rp1_msi_window_restore(p, &s_mip_msi_win);
            s_mip_has_win = false;
        }
        MIP_MSI_UNLOCK_IRQ(flags);
        return rc;
    }

    for (uint16_t i = 0U; i < count; i++) {
        out_vecs[i].arch_irq = intids[i];
        out_vecs[i].msg.address = p->desc.msi_pci_addr;
        out_vecs[i].msg.data = hw_slots[i];
    }
    s_mip_active_vecs += count;

    MIP_MSI_UNLOCK_IRQ(flags);
    return 0;
}

static void bcm2712_mip_msi_trampoline(uint32_t intid, uint64_t param, pt_regs_t *regs)
{
    struct pci_msi_vector *vec = (struct pci_msi_vector *)(uintptr_t)param;
    if (vec && vec->handler) {
        vec->handler(intid, vec->ctx, regs);
    }
}

static int bcm2712_mip_msi_unbind_handler(const struct pci_device *pdev,
                                          struct pci_msi_vector *vec)
{
    (void)pdev;
    if (!vec) {
        return -EINVAL;
    }
    struct gic_dev *dev = gic_dev_current();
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
    mip_msi_publish_handlers();
    return 0;
}

static void bcm2712_mip_msi_free_vectors(const struct pci_device *pdev,
                                         struct pci_msi_vector *vecs,
                                         uint16_t count)
{
    if (!vecs || count == 0U) {
        return;
    }
    const struct aarch64_rp1_irq_platform *p = mip_msi_platform();
    if (!p || !p->valid) {
        return;
    }

    uint64_t flags = 0;
    MIP_MSI_LOCK_IRQ(flags);

    for (uint16_t i = 0U; i < count; i++) {
        uint32_t hw_slot = vecs[i].msg.data;
        uint32_t intid = vecs[i].arch_irq;
        if (vecs[i].registered) {
            (void)bcm2712_mip_msi_unbind_handler(pdev, &vecs[i]);
            vecs[i].registered = false;
            vecs[i].handler = NULL;
            vecs[i].ctx = NULL;
        }
        if (intid >= GIC_INTID_SPI_FIRST && hw_slot < 64U) {
            (void)bcm2712_mip_free_slot(p, hw_slot, intid);
            if (s_mip_active_vecs > 0U) {
                s_mip_active_vecs--;
            }
        }
    }

    if (s_mip_active_vecs == 0U && s_mip_has_win) {
        (void)aarch64_rp1_msi_window_restore(p, &s_mip_msi_win);
        s_mip_has_win = false;
    }

    MIP_MSI_UNLOCK_IRQ(flags);
}

static int bcm2712_mip_msi_bind_handler(const struct pci_device *pdev,
                                        struct pci_msi_vector *vec,
                                        pci_irq_handler_fn handler,
                                        void *ctx,
                                        const char *name)
{
    (void)pdev;
    if (!vec || !handler) {
        return -EINVAL;
    }
    struct gic_dev *dev = gic_dev_current();
    uint8_t bsp_target = gic_target_bit_get(0U);
    if (!dev || dev->is_v3 || bsp_target == 0U) {
        return -ENOTSUP;
    }

    uint32_t spi = vec->arch_irq;
    if (spi < GIC_INTID_SPI_FIRST || spi >= GIC_HANDLER_MAX || spi >= dev->nr_intids) {
        return -EINVAL;
    }

    vec->handler = handler;
    vec->ctx = ctx;

    int rc = gic_register_handler(spi, bcm2712_mip_msi_trampoline,
                                  (uint64_t)(uintptr_t)vec,
                                  name ? name : "bcm2712-mip-msi");
    if (rc != 0) {
        vec->handler = NULL;
        vec->ctx = NULL;
        return (rc == -2) ? -EBUSY : -EINVAL;
    }

    mip_msi_publish_handlers();

    rc = gic_spi_set_edge(dev, spi, true);
    if (rc != 0) {
        goto fail;
    }

    gic_clear_pending(dev, spi);

    rc = gic_irq_config(dev, spi, true, 0xA0U, bsp_target);
    if (rc != 0) {
        goto fail;
    }

    return 0;

fail:
    (void)gic_spi_disable_sync(dev, spi);
    (void)gic_unregister_handler(spi);
    mip_msi_publish_handlers();
    vec->handler = NULL;
    vec->ctx = NULL;
    return rc;
}

static int bcm2712_mip_msi_map_table(const struct pci_device *pdev,
                                     uint64_t table_phys,
                                     uint64_t table_bytes,
                                     void **out_virt)
{
    if (!pdev || !out_virt || table_bytes == 0ULL) {
        return -EINVAL;
    }
    *out_virt = NULL;

    const struct aarch64_rp1_irq_platform *p = mip_msi_platform();
    if (p && p->valid && p->table_va && p->table_span > 0U) {
        uint64_t rp1_table_pa = p->endpoint.bar0_cpu + p->bar0.table_offset;
        if (table_phys >= rp1_table_pa &&
            table_phys - rp1_table_pa <= p->table_span &&
            table_bytes <= (uint64_t)p->table_span - (table_phys - rp1_table_pa)) {
            *out_virt = (void *)(uintptr_t)(p->table_va + (table_phys - rp1_table_pa));
            return 0;
        }
    }

    if (aarch64_pci_map_mmio_dev) {
        return aarch64_pci_map_mmio_dev(pdev, table_phys, table_bytes, out_virt);
    }

    return -ENOTSUP;
}

static void bcm2712_mip_msi_unmap_table(const struct pci_device *pdev,
                                        void *virt,
                                        uint64_t table_bytes)
{
    /* Pre-mapped Device-nGnRnE RP1 / PCI MMIO windows stay intact. */
    (void)pdev;
    (void)virt;
    (void)table_bytes;
}

static const struct pci_msi_domain_ops s_bcm2712_mip_msi_domain_ops = {
    .supported = bcm2712_mip_msi_supported,
    .alloc_vectors = bcm2712_mip_msi_alloc_vectors,
    .free_vectors = bcm2712_mip_msi_free_vectors,
    .bind_handler = bcm2712_mip_msi_bind_handler,
    .unbind_handler = bcm2712_mip_msi_unbind_handler,
    .map_msix_table = bcm2712_mip_msi_map_table,
    .unmap_msix_table = bcm2712_mip_msi_unmap_table,
};

const struct pci_msi_domain_ops *bcm2712_mip_msi_domain_ops(void)
{
    return &s_bcm2712_mip_msi_domain_ops;
}

#if defined(OS01_HOST_TEST)
void bcm2712_mip_msi_reset_for_test(void)
{
    memset(&s_mip_msi_win, 0, sizeof(s_mip_msi_win));
    s_mip_has_win = false;
    s_mip_active_vecs = 0U;
    s_test_plat = NULL;
}
#endif
