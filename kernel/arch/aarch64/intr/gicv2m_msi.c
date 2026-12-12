/* kernel/arch/aarch64/intr/gicv2m_msi.c — AArch64 QEMU virt GICv2m PCI MSI / MSI-X backend */
#include <arch/pci_msi.h>
#include <bus/pci/pci.h>
#include <arch/aarch64/pcie.h>
#include <arch/aarch64/gic.h>
#include <errno.h>
#include <string.h>

#if defined(OS01_HOST_TEST)
static struct gic_dev *s_test_gic_dev = NULL;

void gicv2m_msi_set_gic_dev_for_test(struct gic_dev *dev)
{
    s_test_gic_dev = dev;
}

static struct gic_dev *v2m_gic_dev(void)
{
    return s_test_gic_dev;
}

static inline void v2m_publish_handlers(void)
{
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

#define V2M_LOCK_IRQ(flags)   do { (void)(flags); } while (0)
#define V2M_UNLOCK_IRQ(flags) do { (void)(flags); } while (0)
#else
#include <arch/aarch64/gic_pub.h>
#include <arch/spinlock.h>

static spinlock_T s_v2m_lock = { .lock = 1UL };

static struct gic_dev *v2m_gic_dev(void)
{
    return gic_dev_current();
}

static inline void v2m_publish_handlers(void)
{
    arch_publish_handler_table();
}

#define V2M_LOCK_IRQ(flags)   do { (flags) = spin_lock_irqsave(&s_v2m_lock); } while (0)
#define V2M_UNLOCK_IRQ(flags) spin_unlock_irqrestore(&s_v2m_lock, (flags))
#endif

/* Bitmap covering INTIDs 0..1023 (valid SPIs are 32..1019). */
static uint64_t s_v2m_alloc_bitmap[16];

static inline bool v2m_bit_get(uint32_t spi)
{
    return (s_v2m_alloc_bitmap[spi >> 6] & (1ULL << (spi & 63U))) != 0;
}

static inline void v2m_bit_set(uint32_t spi)
{
    s_v2m_alloc_bitmap[spi >> 6] |= (1ULL << (spi & 63U));
}

static inline void v2m_bit_clear(uint32_t spi)
{
    s_v2m_alloc_bitmap[spi >> 6] &= ~(1ULL << (spi & 63U));
}

static bool v2m_effective_range(const struct pci_device *pdev,
                                struct gic_dev **out_dev,
                                uint64_t *out_doorbell,
                                uint32_t *out_base,
                                uint32_t *out_end)
{
    struct gic_dev *dev = v2m_gic_dev();
    if (!dev || dev->is_v3) {
        return false;
    }

    uint64_t doorbell = 0;
    uint32_t base_spi = 0;
    uint32_t num_spis = 0;
    if (!aarch64_v2m_query(pdev, &doorbell, &base_spi, &num_spis)) {
        return false;
    }
    if (num_spis == 0 || base_spi < GIC_INTID_SPI_FIRST) {
        return false;
    }

    uint32_t hw_cap = dev->nr_intids;
    if (hw_cap > GIC_HANDLER_MAX) {
        hw_cap = GIC_HANDLER_MAX;
    }
    uint32_t end_spi = base_spi + num_spis;
    if (end_spi < base_spi || end_spi > hw_cap) {
        end_spi = hw_cap;
    }
    if (base_spi >= end_spi) {
        return false;
    }

    if (out_dev) *out_dev = dev;
    if (out_doorbell) *out_doorbell = doorbell;
    if (out_base) *out_base = base_spi;
    if (out_end) *out_end = end_spi;
    return true;
}

static bool gicv2m_msi_supported(const struct pci_device *pdev)
{
    return v2m_effective_range(pdev, NULL, NULL, NULL, NULL);
}

static int gicv2m_msi_alloc_vectors(const struct pci_device *pdev,
                                    uint16_t count,
                                    bool contiguous_pow2,
                                    struct pci_msi_vector *out_vecs)
{
    if (!pdev || !out_vecs || count == 0 || count > PCI_MSI_MAX_VECTORS_PER_DEV) {
        return -EINVAL;
    }
    if (contiguous_pow2 && (count & (count - 1U)) != 0) {
        return -EINVAL;
    }

    uint64_t doorbell = 0;
    uint32_t base_spi = 0;
    uint32_t end_spi = 0;
    if (!v2m_effective_range(pdev, NULL, &doorbell, &base_spi, &end_spi)) {
        return -ENOTSUP;
    }
    if ((uint32_t)count > end_spi - base_spi) {
        return -ENOSPC;
    }

    uint64_t flags = 0;
    V2M_LOCK_IRQ(flags);

    if (contiguous_pow2) {
        bool found = false;
        uint32_t chosen = 0;
        for (uint32_t spi = base_spi; spi + count <= end_spi; spi++) {
            if ((spi & ((uint32_t)count - 1U)) != 0) {
                continue;
            }
            bool ok = true;
            for (uint16_t i = 0; i < count; i++) {
                uint32_t cand = spi + i;
                if (v2m_bit_get(cand) || gic_get_handler(cand, NULL) != NULL) {
                    ok = false;
                    break;
                }
            }
            if (ok) {
                chosen = spi;
                found = true;
                break;
            }
        }
        if (!found) {
            V2M_UNLOCK_IRQ(flags);
            return -ENOSPC;
        }
        for (uint16_t i = 0; i < count; i++) {
            uint32_t spi = chosen + i;
            v2m_bit_set(spi);
            out_vecs[i].arch_irq = spi;
            out_vecs[i].msg.address = doorbell;
            out_vecs[i].msg.data = spi;
        }
        V2M_UNLOCK_IRQ(flags);
        return 0;
    }

    /* Non-contiguous allocation (MSI-X or single-vector MSI). */
    uint16_t done = 0;
    for (uint32_t spi = base_spi; spi < end_spi && done < count; spi++) {
        if (!v2m_bit_get(spi) && gic_get_handler(spi, NULL) == NULL) {
            v2m_bit_set(spi);
            out_vecs[done].arch_irq = spi;
            out_vecs[done].msg.address = doorbell;
            out_vecs[done].msg.data = spi;
            done++;
        }
    }

    if (done < count) {
        for (uint16_t j = 0; j < done; j++) {
            v2m_bit_clear(out_vecs[j].arch_irq);
            out_vecs[j].arch_irq = 0;
        }
        V2M_UNLOCK_IRQ(flags);
        return -ENOSPC;
    }

    V2M_UNLOCK_IRQ(flags);
    return 0;
}

static void gicv2m_msi_free_vectors(const struct pci_device *pdev,
                                    struct pci_msi_vector *vecs,
                                    uint16_t count)
{
    (void)pdev;
    if (!vecs || count == 0) {
        return;
    }

    uint64_t flags = 0;
    V2M_LOCK_IRQ(flags);
    for (uint16_t i = 0; i < count; i++) {
        uint32_t spi = vecs[i].arch_irq;
        if (spi >= GIC_INTID_SPI_FIRST && spi < GIC_HANDLER_MAX) {
            v2m_bit_clear(spi);
        }
    }
    V2M_UNLOCK_IRQ(flags);
}

static void gicv2m_msi_trampoline(uint32_t intid, uint64_t param, pt_regs_t *regs)
{
    struct pci_msi_vector *vec = (struct pci_msi_vector *)(uintptr_t)param;
    if (vec && vec->handler) {
        vec->handler(intid, vec->ctx, regs);
    }
}

static int gicv2m_msi_bind_handler(const struct pci_device *pdev,
                                   struct pci_msi_vector *vec,
                                   pci_irq_handler_fn handler,
                                   void *ctx,
                                   const char *name)
{
    (void)pdev;
    if (!vec || !handler) {
        return -EINVAL;
    }
    struct gic_dev *dev = v2m_gic_dev();
    if (!dev || dev->is_v3) {
        return -ENOTSUP;
    }

    uint32_t spi = vec->arch_irq;
    if (spi < GIC_INTID_SPI_FIRST || spi >= GIC_HANDLER_MAX || spi >= dev->nr_intids) {
        return -EINVAL;
    }

    /* Set handler/ctx before publishing so trampoline observes valid state immediately. */
    vec->handler = handler;
    vec->ctx = ctx;

    int rc = gic_register_handler(spi, gicv2m_msi_trampoline,
                                  (uint64_t)(uintptr_t)vec,
                                  name ? name : "pci-msi");
    if (rc != 0) {
        vec->handler = NULL;
        vec->ctx = NULL;
        return (rc == -2) ? -EBUSY : -EINVAL;
    }

    v2m_publish_handlers();

    rc = gic_spi_set_edge(dev, spi, true);
    if (rc != 0) {
        goto fail;
    }

    gic_clear_pending(dev, spi);

    rc = gic_irq_config_cpu(dev, spi, true, 0xA0U, 0U);
    if (rc != 0) {
        goto fail;
    }

    return 0;

fail:
    (void)gic_spi_disable_sync(dev, spi);
    (void)gic_unregister_handler(spi);
    v2m_publish_handlers();
    vec->handler = NULL;
    vec->ctx = NULL;
    return rc;
}

static int gicv2m_msi_unbind_handler(const struct pci_device *pdev,
                                     struct pci_msi_vector *vec)
{
    (void)pdev;
    if (!vec) {
        return -EINVAL;
    }
    struct gic_dev *dev = v2m_gic_dev();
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
    v2m_publish_handlers();
    return 0;
}

static int gicv2m_msi_map_table(const struct pci_device *pdev,
                                uint64_t table_phys,
                                uint64_t table_bytes,
                                void **out_virt)
{
    if (!aarch64_v2m_query(pdev, NULL, NULL, NULL)) {
        if (out_virt) {
            *out_virt = NULL;
        }
        return -ENOTSUP;
    }
    return aarch64_pci_map_mmio_dev(pdev, table_phys, table_bytes, out_virt);
}

static void gicv2m_msi_unmap_table(const struct pci_device *pdev,
                                   void *virt,
                                   uint64_t table_bytes)
{
    /* Pre-mapped Device-nGnRnE PCI MMIO windows stay intact. */
    (void)pdev;
    (void)virt;
    (void)table_bytes;
}

static const struct pci_msi_domain_ops s_gicv2m_msi_domain_ops = {
    .supported = gicv2m_msi_supported,
    .alloc_vectors = gicv2m_msi_alloc_vectors,
    .free_vectors = gicv2m_msi_free_vectors,
    .bind_handler = gicv2m_msi_bind_handler,
    .unbind_handler = gicv2m_msi_unbind_handler,
    .map_msix_table = gicv2m_msi_map_table,
    .unmap_msix_table = gicv2m_msi_unmap_table,
};

extern const struct pci_msi_domain_ops *gicv3_its_msi_domain_ops(void) __attribute__((weak));
extern const struct pci_msi_domain_ops *bcm2712_mip_msi_domain_ops(void) __attribute__((weak));

const struct pci_msi_domain_ops *arch_pci_msi_domain(const struct pci_device *pdev)
{
    if (gicv3_its_msi_domain_ops) {
        const struct pci_msi_domain_ops *its = gicv3_its_msi_domain_ops();
        if (its && its->supported && its->supported(pdev)) {
            return its;
        }
    }
    if (gicv2m_msi_supported(pdev)) {
        return &s_gicv2m_msi_domain_ops;
    }
    if (bcm2712_mip_msi_domain_ops) {
        const struct pci_msi_domain_ops *mip = bcm2712_mip_msi_domain_ops();
        if (mip && mip->supported && mip->supported(pdev)) {
            return mip;
        }
    }
    return &s_gicv2m_msi_domain_ops;
}

#if defined(OS01_HOST_TEST)
void gicv2m_msi_reset_for_test(void)
{
    memset(s_v2m_alloc_bitmap, 0, sizeof(s_v2m_alloc_bitmap));
    s_test_gic_dev = NULL;
}
#endif
