/* kernel/driver/xhci_pci.c — PCI frontend for xHCI Host Controller Driver */
#include <driver/xhci.h>
#include <driver/xhci_hid.h>
#include <arch/cpu.h>
#include <arch/pci.h>
#include <bus/pci/pci.h>
#include <bus/pci/driver.h>
#ifndef OS01_HOST_TEST
#include <bus/pci/msi.h>
#include <arch/irq.h>
#include <device/device.h>
#include <device/resource.h>
#endif
#include <device/device.h>
#include <errno.h>
#include <log/log.h>
#include <memory/memory.h>
#include <memory/slab.h>
#include <stdio.h>
#include <string.h>

#ifdef OS01_HOST_TEST
__attribute__((weak)) void xhci_hid_detach_controller(struct xhci_controller *ctrl)
{
    (void)ctrl;
}
#endif

static void xhci_pci_write_cmd16(struct pci_device *pdev, uint16_t cmd16)
{
    /* Write 16-bit PCI Command with upper 16-bit Status W1C bits zeroed. */
    (void)pci_config_write32(pdev, 0x04, (uint32_t)cmd16 & 0xFFFFU);
}

static void xhci_pci_disable_bme_confirm(struct pci_device *pdev, uint16_t cmd_no_bme)
{
    uint32_t rb = 0;
    xhci_pci_write_cmd16(pdev, (uint16_t)(cmd_no_bme & ~0x0004U));
    (void)pci_config_read32(pdev, 0x04, &rb);
}

#ifndef OS01_HOST_TEST
static void xhci_pci_irq_cb(uint32_t irq_id, void *ctx, pt_regs_t *regs)
{
    (void)irq_id;
    (void)regs;
    struct xhci_controller *ctrl = (struct xhci_controller *)ctx;
    (void)xhci_irq_handle(ctrl);
}

static void xhci_pci_setup_irq(struct pci_device *pdev, struct xhci_controller *ctrl)
{
    if (!pdev || !ctrl)
        return;

    /* Tier 1: MSI-X / MSI */
    int nvec = pci_alloc_irq_vectors(pdev, 1U, 1U,
                                     PCI_IRQ_FLAG_MSIX | PCI_IRQ_FLAG_MSI);
    if (nvec >= 1) {
        ctrl->irq_pci_msi_allocated = true;
        if (pci_irq_request(pdev, 0U, xhci_pci_irq_cb, ctrl, "xhci") == 0) {
            ctrl->irq_pci_msi_requested = true;
            uint32_t arch_irq = 0;
            (void)pci_irq_vector_info(pdev, 0U, &arch_irq, NULL);
            bool is_msix = (pdev->msi.mode == PCI_IRQ_MODE_MSIX);
            ctrl->irq_mode = is_msix ? XHCI_IRQ_MODE_MSIX : XHCI_IRQ_MODE_MSI;
            ctrl->irq_vector = arch_irq;
            if (pdev->dev.registered) {
                struct resource r = {
                    .type  = RESOURCE_IRQ,
                    .start = arch_irq,
                    .end   = arch_irq,
                    .flags = is_msix ? 0x2U : 0x1U,
                    .name  = is_msix ? "xhci-msix" : "xhci-msi",
                };
                (void)device_add_resource(&pdev->dev, &r);
            }
            (void)xhci_irq_enable(ctrl);
            log_info("[xhci] %s IRQ enabled (%s, vec=%u)\n",
                     xhci_ctrl_loc(ctrl), xhci_irq_mode_name(ctrl->irq_mode),
                     ctrl->irq_vector);
            return;
        }
        pci_free_irq_vectors(pdev);
        ctrl->irq_pci_msi_allocated = false;
    }

    /* Tier 2: INTx via GSI */
    uint32_t gsi = 0;
    if (pci_route_gsi(pdev, &gsi) == 0 &&
        arch_irq_register_gsi(gsi, xhci_pci_irq_cb, ctrl, "xhci") == 0) {
        if (pci_set_intx(pdev, true) == 0) {
            ctrl->irq_pci_intx_registered = true;
            ctrl->irq_mode = XHCI_IRQ_MODE_INTX;
            ctrl->irq_vector = gsi;
            if (pdev->dev.registered) {
                struct resource r = {
                    .type  = RESOURCE_IRQ,
                    .start = gsi,
                    .end   = gsi,
                    .flags = 0x0U,
                    .name  = "xhci-intx",
                };
                (void)device_add_resource(&pdev->dev, &r);
            }
            (void)xhci_irq_enable(ctrl);
            log_info("[xhci] %s IRQ enabled (intx, gsi=%u)\n",
                     xhci_ctrl_loc(ctrl), gsi);
            return;
        }
        (void)arch_irq_unregister_gsi(gsi);
    }

    /* Tier 3: Poll fallback */
    ctrl->irq_mode = XHCI_IRQ_MODE_POLL;
    log_info("[xhci] %s IRQ unavailable; staying in polling mode\n",
             xhci_ctrl_loc(ctrl));
}

static void xhci_pci_teardown_irq(struct pci_device *pdev, struct xhci_controller *ctrl)
{
    if (!pdev || !ctrl)
        return;
    xhci_irq_disable(ctrl);
    if (ctrl->irq_pci_msi_requested) {
        (void)pci_irq_free(pdev, 0U);
        ctrl->irq_pci_msi_requested = false;
    }
    if (ctrl->irq_pci_msi_allocated) {
        pci_free_irq_vectors(pdev);
        ctrl->irq_pci_msi_allocated = false;
    }
    if (ctrl->irq_pci_intx_registered) {
        (void)pci_set_intx(pdev, false);
        (void)arch_irq_unregister_gsi(ctrl->irq_vector);
        ctrl->irq_pci_intx_registered = false;
    }
    ctrl->irq_mode = XHCI_IRQ_MODE_POLL;
}
#else
static inline void xhci_pci_setup_irq(struct pci_device *pdev, struct xhci_controller *ctrl)
{ (void)pdev; (void)ctrl; }
static inline void xhci_pci_teardown_irq(struct pci_device *pdev, struct xhci_controller *ctrl)
{ (void)pdev; (void)ctrl; }
#endif

int xhci_probe(struct pci_device *pdev, const struct pci_device_id *id)
{
    (void)id;
    if (!pdev)
        return -EINVAL;

    if (!arch_pci_device_ready(pdev)) {
        log_warn("[xhci] PCI BAR0 not pre-authorized for %02x:%02x.%u\n",
                 pdev->bus, pdev->slot, pdev->fn);
        return -ENODEV;
    }

    uint32_t orig_cmd_sts = 0;
    int rc = pci_config_read32(pdev, 0x04, &orig_cmd_sts);
    if (rc != 0)
        return rc;
    uint16_t orig_cmd = (uint16_t)(orig_cmd_sts & 0xFFFFU);
    uint16_t cmd_mem = (uint16_t)((orig_cmd & ~0x0004U) | 0x0002U);
    uint16_t safe_restore = (uint16_t)(orig_cmd & ~0x0004U);

    /* 1. Disable Bus Master, enable Memory Space decode. */
    xhci_pci_write_cmd16(pdev, cmd_mem);

    /* 2. Map BAR0 MMIO window via the arch-neutral PCI helper. */
    uint64_t mmio_phys = 0;
    void *mmio_virt = NULL;
    uint64_t mmio_len = 0;
    rc = pci_map_bar_mmio(pdev, 0, 0x4000ULL, &mmio_phys, &mmio_virt, &mmio_len);
    if (rc != 0 || !mmio_virt) {
        log_err("[xhci] BAR0 MMIO map failed (%d)\n", rc);
        xhci_pci_write_cmd16(pdev, safe_restore);
        return rc != 0 ? rc : -EIO;
    }

    struct xhci_controller *ctrl = (struct xhci_controller *)kmalloc(sizeof(*ctrl));
    if (!ctrl) {
        xhci_pci_write_cmd16(pdev, safe_restore);
        return -ENOMEM;
    }
    memset(ctrl, 0, sizeof(*ctrl));
    mutex_init(&ctrl->io_lock);
    ctrl->io_lock_init = true;
    xhci_psc_queue_init(ctrl);
    ctrl->pdev = pdev;
    ctrl->mmio_phys = mmio_phys;
    ctrl->mmio_len = mmio_len;
    ctrl->mmio_virt = (volatile uint8_t *)mmio_virt;
    snprintf(ctrl->loc_desc, sizeof(ctrl->loc_desc), "bdf=%02x:%02x.%u",
             pdev->bus, pdev->slot, pdev->fn);

    /* 3. Parse and validate capabilities & aperture spans. */
    rc = xhci_parse_capabilities(ctrl);
    if (rc != 0) {
        kfree(ctrl);
        xhci_pci_write_cmd16(pdev, safe_restore);
        return rc;
    }

    /* 3b. Claim BIOS/OS legacy ownership before HCRST (no-op when xECP == 0). */
    rc = xhci_claim_legacy(ctrl);
    if (rc != 0) {
        kfree(ctrl);
        xhci_pci_write_cmd16(pdev, safe_restore);
        return rc;
    }

    /* 4. Confirm firmware controller is halted before reset. */
    uint32_t usbcmd = xhci_read32(ctrl->op_regs + XHCI_OP_USBCMD);
    uint32_t usbsts = xhci_read32(ctrl->op_regs + XHCI_OP_USBSTS);
    if ((usbcmd & XHCI_CMD_RS) != 0U || (usbsts & XHCI_STS_HCH) == 0U) {
        log_err("[xhci] %s firmware controller still running (cmd=0x%x sts=0x%x)\n",
                xhci_ctrl_loc(ctrl), usbcmd, usbsts);
        (void)xhci_stop(ctrl);
        xhci_pci_disable_bme_confirm(pdev, cmd_mem);
        if (!ctrl->halted_confirmed) {
            ctrl->poisoned = true;
            ctrl->dma_retained = true;
            return DEVICE_UNSAFE;
        }
        kfree(ctrl);
        return DEVICE_UNSAFE;
    }

    /* 5. Reset controller (checks CNR=0). */
    rc = xhci_reset(ctrl);
    if (rc != 0) {
        xhci_pci_disable_bme_confirm(pdev, cmd_mem);
        if (!ctrl->halted_confirmed) {
            ctrl->poisoned = true;
            ctrl->dma_retained = true;
            return DEVICE_UNSAFE;
        }
        kfree(ctrl);
        xhci_pci_write_cmd16(pdev, safe_restore);
        return rc;
    }

    /* 6. Allocate DMA rings, enable BME (RS is still 0), and program registers. */
    rc = xhci_alloc_dma(ctrl);
    if (rc != 0) {
        xhci_free_dma(ctrl);
        kfree(ctrl);
        xhci_pci_write_cmd16(pdev, safe_restore);
        return rc;
    }

    xhci_pci_write_cmd16(pdev, (uint16_t)(cmd_mem | 0x0004U));
    rc = xhci_program_rings(ctrl);
    if (rc != 0) {
        xhci_pci_disable_bme_confirm(pdev, cmd_mem);
        ctrl->halted_confirmed = true;
        xhci_free_dma(ctrl);
        kfree(ctrl);
        xhci_pci_write_cmd16(pdev, safe_restore);
        return rc;
    }

    /* 7. Set USBCMD.RS=1. */
    rc = xhci_run(ctrl);
    if (rc != 0) {
        xhci_pci_disable_bme_confirm(pdev, cmd_mem);
        if (!ctrl->halted_confirmed || ctrl->dma_retained) {
            return DEVICE_UNSAFE;
        }
        xhci_free_dma(ctrl);
        kfree(ctrl);
        return rc;
    }

    pdev->driver_data = ctrl;
    if (pdev->dev.registered)
        ctrl->udm_parent = &pdev->dev;
    if (xhci_publish_controller(ctrl) != 0) {
        log_warn("[xhci] controller limit reached\n");
    }
    log_info("[xhci] controller %s initialized and running (slots=%u, ports=%u, csz=%u)\n",
             xhci_ctrl_loc(ctrl), ctrl->max_slots, ctrl->max_ports, (unsigned)ctrl->csz);

    xhci_probe_ports(ctrl);
    if (ctrl->poisoned) {
        xhci_pci_disable_bme_confirm(pdev, cmd_mem);
        return DEVICE_UNSAFE;
    }

    xhci_pci_setup_irq(pdev, ctrl);
    return 0;
}

void xhci_remove(struct pci_device *pdev)
{
    if (!pdev || !pdev->driver_data)
        return;

    struct xhci_controller *ctrl = (struct xhci_controller *)pdev->driver_data;

    /* Detach any bound USB HID service state before halting/freeing controller. */
    xhci_hid_detach_controller(ctrl);

    /* Safely stop controller and unregister from global tracking */
    xhci_unpublish_controller(ctrl);
    xhci_pci_teardown_irq(pdev, ctrl);

    /* Tear down any enumerated device slots */
    for (uint8_t s = 1; s <= XHCI_MAX_MANAGED_SLOTS; s++) {
        xhci_free_slot(ctrl, s);
    }

    /* Free all DMA buffers (no-op if halt_ok is false and dma_retained is true) */
    xhci_free_dma(ctrl);

    /* Restore PCI configuration */
    {
        uint32_t cmd_sts = 0;
        if (pci_config_read32(pdev, 0x04, &cmd_sts) == 0) {
            xhci_pci_write_cmd16(pdev, (uint16_t)(cmd_sts & ~0x0006U));
        }
    }

    if (ctrl->halted_confirmed) {
        kfree(ctrl);
    }
    pdev->driver_data = NULL;
}

static const struct pci_device_id xhci_ids[] = {
    {
        .vendor = PCI_ID_ANY,
        .device = PCI_ID_ANY,
        .subvendor = PCI_ID_ANY,
        .subdevice = PCI_ID_ANY,
        .class_value = (0x0C << 16) | (0x03 << 8) | 0x30,
        .class_mask  = 0xFFFFFF,
    },
};

static void xhci_shutdown(struct pci_device *pdev)
{
    if (!pdev || !pdev->driver_data)
        return;

    struct xhci_controller *ctrl = (struct xhci_controller *)pdev->driver_data;
    xhci_unpublish_controller(ctrl);
    xhci_pci_teardown_irq(pdev, ctrl);

    uint32_t cmd_sts = 0;
    if (pci_config_read32(pdev, 0x04, &cmd_sts) == 0) {
        xhci_pci_write_cmd16(pdev, (uint16_t)(cmd_sts & ~0x0006U));
    }
}

const struct pci_driver xhci_pci_driver = {
    .name     = "xhci",
    .id_table = xhci_ids,
    .id_count = sizeof(xhci_ids) / sizeof(xhci_ids[0]),
    .probe    = xhci_probe,
    .remove   = xhci_remove,
    .shutdown = xhci_shutdown,
};

PCI_DRIVER_DECLARE(xhci_pci_driver);
