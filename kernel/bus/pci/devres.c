/* kernel/bus/pci/devres.c — PCI managed device resources (OSREF-4 Phase 2)
 *
 * Layered strictly on top of kernel/device/devres.c so bus-neutral device
 * code and non-PCI hosttests carry zero PCI dependencies.
 */
#include <bus/pci/devres.h>
#include <arch/pci.h>
#include <device/device.h>
#include <device/devres.h>
#include <device/resource.h>
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* ── Managed PCI BAR MMIO mapping ───────────────────────────────────── */

struct devm_pci_mmio_state {
    uint16_t domain;
    void    *virt;
    uint64_t length;
};

static void devm_pci_mmio_release(void *data)
{
    struct devm_pci_mmio_state *st = (struct devm_pci_mmio_state *)data;
    if (!st || !st->virt || st->length == 0ULL) {
        return;
    }
    const struct pci_backend *backend = arch_pci_backend();
    if (backend && backend->unmap_mmio) {
        backend->unmap_mmio(st->domain, st->virt, st->length);
    }
    st->virt = NULL;
    st->length = 0ULL;
}

int devm_pci_iomap_range(struct pci_device *pdev, unsigned int bar_index,
                         uint64_t offset, uint64_t length, void **out_virt)
{
    if (!out_virt) {
        return -EINVAL;
    }
    *out_virt = NULL;
    if (!pdev || length == 0ULL) {
        return -EINVAL;
    }

    struct devm_pci_mmio_state *st =
        (struct devm_pci_mmio_state *)devm_kzalloc(&pdev->dev, sizeof(*st));
    if (!st) {
        return -ENOMEM;
    }

    void *va = NULL;
    int rc = pci_iomap_range(pdev, bar_index, offset, length, &va);
    if (rc != 0 || !va) {
        devm_kfree(&pdev->dev, st);
        return rc != 0 ? rc : -EIO;
    }

    st->domain = pdev->domain;
    st->virt = va;
    st->length = length;

    rc = devm_add_action_or_reset(&pdev->dev, devm_pci_mmio_release, st);
    if (rc != 0) {
        devm_kfree(&pdev->dev, st);
        return rc;
    }

    *out_virt = va;
    return 0;
}

int devm_pci_map_bar_mmio(struct pci_device *pdev, unsigned int bar_index,
                          uint64_t min_size, uint64_t *phys_out,
                          void **virt_out, uint64_t *len_out)
{
    if (!virt_out) {
        return -EINVAL;
    }
    *virt_out = NULL;
    if (phys_out) {
        *phys_out = 0ULL;
    }
    if (len_out) {
        *len_out = 0ULL;
    }
    if (!pdev || min_size == 0ULL) {
        return -EINVAL;
    }

    struct devm_pci_mmio_state *st =
        (struct devm_pci_mmio_state *)devm_kzalloc(&pdev->dev, sizeof(*st));
    if (!st) {
        return -ENOMEM;
    }

    uint64_t phys = 0ULL;
    void *va = NULL;
    uint64_t mapped_len = 0ULL;
    int rc = pci_map_bar_mmio(pdev, bar_index, min_size, &phys, &va, &mapped_len);
    if (rc != 0 || !va) {
        devm_kfree(&pdev->dev, st);
        return rc != 0 ? rc : -EIO;
    }

    st->domain = pdev->domain;
    st->virt = va;
    st->length = mapped_len ? mapped_len : min_size;

    rc = devm_add_action_or_reset(&pdev->dev, devm_pci_mmio_release, st);
    if (rc != 0) {
        devm_kfree(&pdev->dev, st);
        return rc;
    }

    if (phys_out) {
        *phys_out = phys;
    }
    *virt_out = va;
    if (len_out) {
        *len_out = mapped_len;
    }
    return 0;
}

/* ── Managed PCI IRQ acquisition (MSI-X -> MSI -> INTx) ─────────────── */

#if !defined(OS01_HOST_TEST) || defined(OS01_UDM_SANDBOX_IRQ)

struct devm_pci_irq_state {
    struct pci_device *pdev;
    enum pci_irq_mode  mode;
    uint32_t           irq_id;
    void              *ctx;
    bool               msi_allocated;
    bool               msi_requested;
    bool               intx_enabled;
    bool               gsi_registered;
};

static void devm_pci_irq_release(void *data)
{
    struct devm_pci_irq_state *st = (struct devm_pci_irq_state *)data;
    if (!st || !st->pdev) {
        return;
    }
    if (st->msi_requested) {
        (void)pci_irq_free(st->pdev, 0U);
        st->msi_requested = false;
    }
    if (st->msi_allocated) {
        pci_free_irq_vectors(st->pdev);
        st->msi_allocated = false;
    }
    if (st->intx_enabled) {
        (void)pci_set_intx(st->pdev, false);
        st->intx_enabled = false;
    }
    if (st->gsi_registered) {
        (void)arch_irq_unregister_gsi(st->irq_id);
        st->gsi_registered = false;
    }
    st->mode = PCI_IRQ_MODE_NONE;
}

int devm_pci_request_irq(struct pci_device *pdev, uint32_t flags,
                         pci_irq_handler_fn handler, void *ctx,
                         const char *name, struct devm_pci_irq_info *out_info)
{
    if (out_info) {
        out_info->mode = PCI_IRQ_MODE_NONE;
        out_info->irq_id = 0U;
        out_info->handle = NULL;
    }
    if (!pdev || !handler) {
        return -EINVAL;
    }
    if (flags == 0U) {
        flags = PCI_IRQ_FLAG_MSIX | PCI_IRQ_FLAG_MSI | PCI_IRQ_FLAG_INTX;
    }

    struct devm_pci_irq_state *st =
        (struct devm_pci_irq_state *)devm_kzalloc(&pdev->dev, sizeof(*st));
    if (!st) {
        return -ENOMEM;
    }
    st->pdev = pdev;
    st->ctx = ctx;

    /* Tier 1: MSI-X / MSI */
    uint32_t msi_flags = flags & (PCI_IRQ_FLAG_MSIX | PCI_IRQ_FLAG_MSI);
    if (msi_flags != 0U) {
        int nvec = pci_alloc_irq_vectors(pdev, 1U, 1U, msi_flags);
        if (nvec >= 1) {
            st->msi_allocated = true;
            if (pci_irq_request(pdev, 0U, handler, ctx, name) == 0) {
                st->msi_requested = true;
                int rc = devm_add_action_or_reset(&pdev->dev, devm_pci_irq_release, st);
                if (rc != 0) {
                    /* devm_add_action_or_reset already invoked devm_pci_irq_release(st) */
                    devm_kfree(&pdev->dev, st);
                    return rc;
                }
                uint32_t arch_irq = 0U;
                (void)pci_irq_vector_info(pdev, 0U, &arch_irq, NULL);
                bool is_msix = (pdev->msi.mode == PCI_IRQ_MODE_MSIX);
                st->mode = is_msix ? PCI_IRQ_MODE_MSIX : PCI_IRQ_MODE_MSI;
                st->irq_id = arch_irq;
                if (pdev->dev.registered) {
                    struct resource r = {
                        .type  = RESOURCE_IRQ,
                        .start = arch_irq,
                        .end   = arch_irq,
                        .flags = is_msix ? 0x2U : 0x1U,
                        .name  = name ? name : (is_msix ? "pci-msix" : "pci-msi"),
                    };
                    (void)device_add_resource(&pdev->dev, &r);
                }
                if (out_info) {
                    out_info->mode = st->mode;
                    out_info->irq_id = st->irq_id;
                    out_info->handle = st;
                }
                return 0;
            }
            /* pci_irq_request failed: roll back vectors and fall through to INTx */
            pci_free_irq_vectors(pdev);
            st->msi_allocated = false;
        }
    }

    /* Tier 2: INTx via GSI */
    if ((flags & PCI_IRQ_FLAG_INTX) != 0U) {
        uint32_t gsi = 0U;
        if (pci_route_gsi(pdev, &gsi) == 0 &&
            arch_irq_register_gsi(gsi, (arch_gsi_handler_fn)handler, ctx, name) == 0) {
            st->irq_id = gsi;
            st->gsi_registered = true;
            if (pci_set_intx(pdev, true) == 0) {
                st->intx_enabled = true;
                st->mode = PCI_IRQ_MODE_INTX;
                int rc = devm_add_action_or_reset(&pdev->dev, devm_pci_irq_release, st);
                if (rc != 0) {
                    /* devm_add_action_or_reset already invoked devm_pci_irq_release(st) */
                    devm_kfree(&pdev->dev, st);
                    return rc;
                }
                if (pdev->dev.registered) {
                    struct resource r = {
                        .type  = RESOURCE_IRQ,
                        .start = gsi,
                        .end   = gsi,
                        .flags = 0x0U,
                        .name  = name ? name : "pci-intx",
                    };
                    (void)device_add_resource(&pdev->dev, &r);
                }
                if (out_info) {
                    out_info->mode = PCI_IRQ_MODE_INTX;
                    out_info->irq_id = gsi;
                    out_info->handle = st;
                }
                return 0;
            }
            /* pci_set_intx(true) failed: roll back GSI before giving up */
            (void)arch_irq_unregister_gsi(gsi);
            st->gsi_registered = false;
        }
    }

    devm_kfree(&pdev->dev, st);
    return -ENODEV;
}

void devm_pci_free_irq(struct pci_device *pdev, void *handle)
{
    if (!pdev || !handle) {
        return;
    }
    if (devm_remove_action(&pdev->dev, devm_pci_irq_release, handle) == 0) {
        devm_pci_irq_release(handle);
        devm_kfree(&pdev->dev, handle);
    }
}

#else

int devm_pci_request_irq(struct pci_device *pdev, uint32_t flags,
                         pci_irq_handler_fn handler, void *ctx,
                         const char *name, struct devm_pci_irq_info *out_info)
{
    (void)pdev;
    (void)flags;
    (void)handler;
    (void)ctx;
    (void)name;
    if (out_info) {
        out_info->mode = PCI_IRQ_MODE_NONE;
        out_info->irq_id = 0U;
        out_info->handle = NULL;
    }
    return -ENOSYS;
}

void devm_pci_free_irq(struct pci_device *pdev, void *handle)
{
    (void)pdev;
    (void)handle;
}

#endif
