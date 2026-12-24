/* kernel/driver/xhci_pci.c — PCI frontend for xHCI Host Controller Driver */
#include <driver/xhci.h>
#include <driver/xhci_hid.h>
#include <arch/cpu.h>
#include <arch/pci.h>
#include <bus/pci/pci.h>
#include <bus/pci/devres.h>
#include <bus/pci/driver.h>
#include <device/device.h>
#include <device/devres.h>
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

/* ── OSREF-4 devres cleanup actions ─────────────────────────────────── */

struct xhci_pci_devres_ctx {
    struct pci_device      *pdev;
    struct xhci_controller *ctrl;
    uint16_t                safe_restore;
    bool                    probe_committed;
    bool                    skip_cmd_restore;
};

static void xhci_pci_devres_restore_cmd(void *data)
{
    struct xhci_pci_devres_ctx *dctx = (struct xhci_pci_devres_ctx *)data;
    if (!dctx || !dctx->pdev)
        return;
    if (dctx->skip_cmd_restore ||
        __atomic_load_n(&dctx->pdev->dev.quarantined, __ATOMIC_ACQUIRE))
        return;

    if (!dctx->probe_committed) {
        xhci_pci_write_cmd16(dctx->pdev, dctx->safe_restore);
    } else {
        uint32_t cmd_sts = 0;
        if (pci_config_read32(dctx->pdev, 0x04, &cmd_sts) == 0) {
            xhci_pci_write_cmd16(dctx->pdev, (uint16_t)(cmd_sts & ~0x0006U));
        }
    }
}

/* Releases DMA rings if hardware halt is confirmed; otherwise triggers
 * device_quarantine() so the earlier devm_kzalloc(ctrl) node tagged with
 * devm_quarantine_retain_ptr() is dynamically retained by devres_release_all(). */
static void xhci_pci_devres_release_dma(void *data)
{
    struct xhci_pci_devres_ctx *dctx = (struct xhci_pci_devres_ctx *)data;
    if (!dctx || !dctx->ctrl)
        return;
    struct xhci_controller *ctrl = dctx->ctrl;
    dctx->ctrl = NULL;
    if (ctrl->dma_retained || !ctrl->halted_confirmed) {
        device_quarantine(&dctx->pdev->dev, ctrl);
        return;
    }
    xhci_free_dma(ctrl);
}

#if !defined(OS01_HOST_TEST) || defined(OS01_UDM_SANDBOX_IRQ)
static void xhci_pci_irq_cb(uint32_t irq_id, void *ctx, pt_regs_t *regs)
{
    (void)irq_id;
    (void)regs;
    struct xhci_controller *ctrl = (struct xhci_controller *)ctx;
    (void)xhci_irq_handle(ctrl);
}

static void xhci_pci_devres_disable_hw_irq(void *data)
{
    struct xhci_controller *ctrl = (struct xhci_controller *)data;
    if (!ctrl)
        return;
    xhci_irq_disable(ctrl);
    ctrl->irq_devres_handle = NULL;
    ctrl->irq_mode = XHCI_IRQ_MODE_POLL;
}

static void xhci_pci_setup_irq(struct pci_device *pdev, struct xhci_controller *ctrl)
{
    if (!pdev || !ctrl)
        return;

    struct devm_pci_irq_info info;
    int rc = devm_pci_request_irq(pdev,
                                  PCI_IRQ_FLAG_MSIX | PCI_IRQ_FLAG_MSI | PCI_IRQ_FLAG_INTX,
                                  xhci_pci_irq_cb, ctrl, "xhci", &info);
    if (rc != 0) {
        ctrl->irq_mode = XHCI_IRQ_MODE_POLL;
        log_info("[xhci] %s IRQ unavailable; staying in polling mode\n",
                 xhci_ctrl_loc(ctrl));
        return;
    }

    /* Register hardware IRQ disable AFTER devm_pci_request_irq() succeeds so
     * LIFO teardown always silences controller interrupts BEFORE freeing ISR. */
    if (devm_add_action_or_reset(&pdev->dev, xhci_pci_devres_disable_hw_irq, ctrl) != 0) {
        devm_pci_free_irq(pdev, info.handle);
        ctrl->irq_mode = XHCI_IRQ_MODE_POLL;
        return;
    }

    ctrl->irq_devres_handle = info.handle;
    ctrl->irq_vector = info.irq_id;
    if (info.mode == PCI_IRQ_MODE_MSIX) {
        ctrl->irq_mode = XHCI_IRQ_MODE_MSIX;
    } else if (info.mode == PCI_IRQ_MODE_MSI) {
        ctrl->irq_mode = XHCI_IRQ_MODE_MSI;
    } else {
        ctrl->irq_mode = XHCI_IRQ_MODE_INTX;
    }

    (void)xhci_irq_enable(ctrl);
    log_info("[xhci] %s IRQ enabled (%s, %s=%u)\n",
             xhci_ctrl_loc(ctrl), xhci_irq_mode_name(ctrl->irq_mode),
             ctrl->irq_mode == XHCI_IRQ_MODE_INTX ? "gsi" : "vec",
             ctrl->irq_vector);
}

static void xhci_pci_teardown_irq(struct pci_device *pdev, struct xhci_controller *ctrl)
{
    if (!pdev || !ctrl)
        return;
    xhci_irq_disable(ctrl);
    if (ctrl->irq_devres_handle) {
        void *handle = ctrl->irq_devres_handle;
        ctrl->irq_devres_handle = NULL;
        (void)devm_remove_action(&pdev->dev, xhci_pci_devres_disable_hw_irq, ctrl);
        devm_pci_free_irq(pdev, handle);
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

    struct xhci_pci_devres_ctx *dctx =
        (struct xhci_pci_devres_ctx *)devm_kzalloc(&pdev->dev, sizeof(*dctx));
    if (!dctx) {
        xhci_pci_write_cmd16(pdev, safe_restore);
        return -ENOMEM;
    }
    dctx->pdev = pdev;
    dctx->safe_restore = safe_restore;
    rc = devm_add_action_or_reset(&pdev->dev, xhci_pci_devres_restore_cmd, dctx);
    if (rc != 0) {
        devres_release_all(&pdev->dev);
        return rc;
    }

    /* 2. Map BAR0 MMIO window via managed PCI devres helper. */
    uint64_t mmio_phys = 0;
    void *mmio_virt = NULL;
    uint64_t mmio_len = 0;
    rc = devm_pci_map_bar_mmio(pdev, 0, 0x4000ULL, &mmio_phys, &mmio_virt, &mmio_len);
    if (rc != 0 || !mmio_virt) {
        log_err("[xhci] BAR0 MMIO map failed (%d)\n", rc);
        devres_release_all(&pdev->dev);
        return rc != 0 ? rc : -EIO;
    }

    struct xhci_controller *ctrl =
        (struct xhci_controller *)devm_kzalloc(&pdev->dev, sizeof(*ctrl));
    if (!ctrl) {
        devres_release_all(&pdev->dev);
        return -ENOMEM;
    }
    /* Tag ctrl for automatic retention if device_quarantine() fires on DEVICE_UNSAFE. */
    (void)devm_quarantine_retain_ptr(&pdev->dev, ctrl);

    mutex_init(&ctrl->io_lock);
    ctrl->io_lock_init = true;
    xhci_psc_queue_init(ctrl);
    ctrl->pdev = pdev;
    ctrl->mmio_phys = mmio_phys;
    ctrl->mmio_len = mmio_len;
    ctrl->mmio_virt = (volatile uint8_t *)mmio_virt;
    ctrl->halted_confirmed = true; /* pre-takeover clean rollback allowed */
    snprintf(ctrl->loc_desc, sizeof(ctrl->loc_desc), "bdf=%02x:%02x.%u",
             pdev->bus, pdev->slot, pdev->fn);

    dctx->ctrl = ctrl;
    rc = devm_add_action_or_reset(&pdev->dev, xhci_pci_devres_release_dma, dctx);
    if (rc != 0) {
        devres_release_all(&pdev->dev);
        return rc;
    }

    /* 3. Parse and validate capabilities & aperture spans. */
    rc = xhci_parse_capabilities(ctrl);
    if (rc != 0) {
        devres_release_all(&pdev->dev);
        return rc;
    }

    /* 3b. Claim BIOS/OS legacy ownership before HCRST (no-op when xECP == 0). */
    rc = xhci_claim_legacy(ctrl);
    if (rc != 0) {
        devres_release_all(&pdev->dev);
        return rc;
    }

    /* From step 4 onward, only explicit hardware halt confirmation may allow release. */
    ctrl->halted_confirmed = false;

    /* 4. Confirm firmware controller is halted before reset. */
    uint32_t usbcmd = xhci_read32(ctrl->op_regs + XHCI_OP_USBCMD);
    uint32_t usbsts = xhci_read32(ctrl->op_regs + XHCI_OP_USBSTS);
    if ((usbcmd & XHCI_CMD_RS) != 0U || (usbsts & XHCI_STS_HCH) == 0U) {
        log_err("[xhci] %s firmware controller still running (cmd=0x%x sts=0x%x)\n",
                xhci_ctrl_loc(ctrl), usbcmd, usbsts);
        (void)xhci_stop(ctrl);
        xhci_pci_disable_bme_confirm(pdev, cmd_mem);
        dctx->skip_cmd_restore = true;
        if (!ctrl->halted_confirmed) {
            ctrl->poisoned = true;
            ctrl->dma_retained = true;
        }
        devres_release_all(&pdev->dev);
        return DEVICE_UNSAFE;
    }

    /* 5. Reset controller (checks CNR=0). */
    rc = xhci_reset(ctrl);
    if (rc != 0) {
        xhci_pci_disable_bme_confirm(pdev, cmd_mem);
        if (!ctrl->halted_confirmed) {
            ctrl->poisoned = true;
            ctrl->dma_retained = true;
            dctx->skip_cmd_restore = true;
            devres_release_all(&pdev->dev);
            return DEVICE_UNSAFE;
        }
        devres_release_all(&pdev->dev);
        return rc;
    }

    /* 6. Allocate DMA rings, enable BME (RS is still 0), and program registers. */
    rc = xhci_alloc_dma(ctrl);
    if (rc != 0) {
        ctrl->halted_confirmed = true;
        devres_release_all(&pdev->dev);
        return rc;
    }

    xhci_pci_write_cmd16(pdev, (uint16_t)(cmd_mem | 0x0004U));
    rc = xhci_program_rings(ctrl);
    if (rc != 0) {
        xhci_pci_disable_bme_confirm(pdev, cmd_mem);
        ctrl->halted_confirmed = true;
        devres_release_all(&pdev->dev);
        return rc;
    }

    /* 7. Set USBCMD.RS=1. */
    rc = xhci_run(ctrl);
    if (rc != 0) {
        xhci_pci_disable_bme_confirm(pdev, cmd_mem);
        dctx->skip_cmd_restore = true;
        if (!ctrl->halted_confirmed || ctrl->dma_retained) {
            devres_release_all(&pdev->dev);
            return DEVICE_UNSAFE;
        }
        devres_release_all(&pdev->dev);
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
        dctx->skip_cmd_restore = true;
        ctrl->dma_retained = true;
        devres_release_all(&pdev->dev);
        return DEVICE_UNSAFE;
    }

    xhci_pci_setup_irq(pdev, ctrl);
    dctx->probe_committed = true;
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
    xhci_irq_disable(ctrl);

    /* Tear down any enumerated device slots */
    for (uint8_t s = 1; s <= XHCI_MAX_MANAGED_SLOTS; s++) {
        xhci_free_slot(ctrl, s);
    }

    pdev->driver_data = NULL;

    /* LIFO devres teardown: hw IRQ disable -> PCI IRQ (MSI/INTx) -> DMA +
     * quarantine-aware ctrl release -> BAR0 MMIO unmap -> PCI command clear. */
    devres_release_all(&pdev->dev);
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
