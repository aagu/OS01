/* kernel/driver/xhci_platform.c — shared DWC3 probe & platform xHCI attach helpers
 *
 * Frontend shared by the RP1 and Dragon Q8B board providers: DWC3 host-mode
 * validation, controller preparation, the attach/rollback sequence and
 * single-device platform registration.  Board code keeps firmware discovery,
 * resource preparation, DMA policy and boot routing; this file owns nothing
 * board-specific beyond the location string handed in by the caller.
 */
#include <device/boot.h>
#include <driver/xhci_platform.h>
#include <device/devres.h>
#include <errno.h>
#include <log/log.h>
#include <memory/slab.h>
#include <stdio.h>
#include <string.h>

#define DWC3_GCTL_OFF       0x10U
#define DWC3_GSNPSID_OFF    0x20U
#define DWC3_GHWPARAMS0_OFF 0x40U
#define DWC3_GLOBAL_TAIL    (DWC3_GHWPARAMS0_OFF + (uint32_t)sizeof(uint32_t))
#define DWC3_SNPS_ID_5533   0x5533U
#define DWC3_SNPS_ID_3331   0x3331U
#define DWC3_MODE_HOST      0x0U
#define DWC3_GCTL_PRTCAP_HOST 0x1U

int xhci_dwc3_check_host(volatile uint8_t *base, uint64_t span,
                         uint32_t globals_offset)
{
    if (!base)
        return -EINVAL;
    /* Declared aperture must cover the read window before touching MMIO;
     * subtraction-based bounds keep the check overflow-free. */
    if ((uint64_t)globals_offset > span)
        return -EINVAL;
    if (span - (uint64_t)globals_offset < (uint64_t)DWC3_GLOBAL_TAIL)
        return -EINVAL;
    if ((uintptr_t)base > UINTPTR_MAX - (uintptr_t)globals_offset)
        return -EINVAL;

    volatile uint8_t *globals = base + globals_offset;
    uint32_t id = xhci_read32(globals + DWC3_GSNPSID_OFF);
    uint32_t core = (id >> 16) & 0xFFFFU;
    if (core != DWC3_SNPS_ID_5533 && core != DWC3_SNPS_ID_3331)
        return -ENODEV;

    uint32_t hw0 = xhci_read32(globals + DWC3_GHWPARAMS0_OFF);
    if ((hw0 & 0x7U) == DWC3_MODE_HOST)
        return 0;

    uint32_t gctl = xhci_read32(globals + DWC3_GCTL_OFF);
    uint32_t prtcap = (gctl >> 12) & 0x3U;
    if (prtcap == DWC3_GCTL_PRTCAP_HOST)
        return 0;
    return -ENODEV;
}

static void xhci_platform_devres_release_dma(void *data)
{
    struct xhci_controller *ctrl = (struct xhci_controller *)data;
    if (!ctrl)
        return;
    if (ctrl->dma_retained || !ctrl->halted_confirmed)
        return;
    xhci_free_dma(ctrl);
}

int xhci_platform_prepare(volatile uint8_t *mmio, uint64_t phys, uint64_t len,
                          struct device *parent, const char *loc,
                          struct xhci_controller **out)
{
    if (out)
        *out = NULL;
    if (!mmio || !out || !loc || len == 0U)
        return -EINVAL;

    struct xhci_controller *ctrl = parent
        ? (struct xhci_controller *)devm_kzalloc(parent, sizeof(*ctrl))
        : (struct xhci_controller *)kmalloc(sizeof(*ctrl));
    if (!ctrl)
        return -ENOMEM;
    if (!parent)
        memset(ctrl, 0, sizeof(*ctrl));
    mutex_init(&ctrl->io_lock);
    ctrl->io_lock_init = true;
    xhci_psc_queue_init(ctrl);
    ctrl->mmio_phys = phys;
    ctrl->mmio_len = len;
    ctrl->mmio_virt = mmio;
    ctrl->udm_parent = parent;
    snprintf(ctrl->loc_desc, sizeof(ctrl->loc_desc), "%s", loc);

    int rc = xhci_parse_capabilities(ctrl);
    if (rc != 0) {
        if (parent)
            devm_kfree(parent, ctrl);
        else
            kfree(ctrl);
        return rc;
    }
    if (parent) {
        (void)devm_quarantine_retain_ptr(parent, ctrl);
        rc = devm_add_action_or_reset(parent, xhci_platform_devres_release_dma, ctrl);
        if (rc != 0) {
            devm_kfree(parent, ctrl);
            return rc;
        }
        (void)devm_quarantine_retain_action(parent, xhci_platform_devres_release_dma, ctrl);
    }
    *out = ctrl;
    return 0;
}

/* Fatal paths keep the board identity (location string) and the failing
 * stage in the diagnostic. */
static void xhci_platform_fail_unsafe(struct xhci_controller *ctrl,
                                      const char *stage)
{
    char reason[64];
    snprintf(reason, sizeof(reason), "%s: %s", xhci_ctrl_loc(ctrl), stage);
    device_fail_unsafe(NULL, reason);
}

int xhci_platform_start(struct xhci_controller *ctrl)
{
    if (!ctrl || !ctrl->mmio_virt || !ctrl->op_regs)
        return -EINVAL;

    /* The firmware's initial USBCMD/USBSTS only decide takeover; they must
     * not be recorded as halt evidence. */
    uint32_t usbcmd = xhci_read32(ctrl->op_regs + XHCI_OP_USBCMD);
    uint32_t usbsts = xhci_read32(ctrl->op_regs + XHCI_OP_USBSTS);
    if ((usbcmd & XHCI_CMD_RS) != 0U || (usbsts & XHCI_STS_HCH) == 0U) {
        log_err("[xhci-platform] %s firmware controller still running (cmd=0x%x sts=0x%x)\n",
                xhci_ctrl_loc(ctrl), usbcmd, usbsts);
        (void)xhci_stop(ctrl);
        /* Build the diagnostic while the object is still owned: the board
         * location must not be read from released memory. */
        xhci_platform_fail_unsafe(ctrl, "firmware controller still running");
        if (ctrl->halted_confirmed) {
            if (!ctrl->udm_parent)
                kfree(ctrl);
        } else {
            ctrl->poisoned = true;
            ctrl->dma_retained = true;
            if (ctrl->udm_parent)
                device_quarantine(ctrl->udm_parent, ctrl);
        }
        return DEVICE_UNSAFE;
    }

    int rc = xhci_reset(ctrl);
    if (rc != 0) {
        /* Only a halt confirmed by the reset path itself may release. */
        if (!ctrl->halted_confirmed) {
            ctrl->poisoned = true;
            ctrl->dma_retained = true;
            if (ctrl->udm_parent)
                device_quarantine(ctrl->udm_parent, ctrl);
            xhci_platform_fail_unsafe(ctrl, "controller reset unsafe");
            return DEVICE_UNSAFE;
        }
        if (!ctrl->udm_parent)
            kfree(ctrl);
        return rc;
    }

    rc = xhci_alloc_dma(ctrl);
    if (rc != 0) {
        ctrl->halted_confirmed = true;
        if (!ctrl->udm_parent) {
            xhci_free_dma(ctrl);
            kfree(ctrl);
        }
        return rc;
    }

    rc = xhci_program_rings(ctrl);
    if (rc != 0) {
        /* xhci_program_rings() fails only before its first register write,
         * and reset already succeeded: record the halt and roll back. */
        ctrl->halted_confirmed = true;
        if (!ctrl->udm_parent) {
            xhci_free_dma(ctrl);
            kfree(ctrl);
        }
        return rc;
    }

    rc = xhci_run(ctrl);
    if (rc != 0) {
        /* Cleanup follows the halt evidence left by xhci_run() itself. */
        if (!ctrl->halted_confirmed || ctrl->dma_retained) {
            if (ctrl->udm_parent)
                device_quarantine(ctrl->udm_parent, ctrl);
            xhci_platform_fail_unsafe(ctrl, "controller start unsafe");
            return DEVICE_UNSAFE;
        }
        if (!ctrl->udm_parent) {
            xhci_free_dma(ctrl);
            kfree(ctrl);
        }
        return rc;
    }

    rc = xhci_publish_controller(ctrl);
    if (rc != 0) {
        /* An unpublished controller must not keep running after return:
         * stop it and roll back on confirmed halt, retain on unknown halt. */
        (void)xhci_stop(ctrl);
        if (!ctrl->halted_confirmed) {
            ctrl->poisoned = true;
            ctrl->dma_retained = true;
            if (ctrl->udm_parent)
                device_quarantine(ctrl->udm_parent, ctrl);
            xhci_platform_fail_unsafe(ctrl, "unpublished controller stop unsafe");
            return DEVICE_UNSAFE;
        }
        if (!ctrl->udm_parent) {
            xhci_free_dma(ctrl);
            kfree(ctrl);
        }
        return rc;
    }

    xhci_probe_ports(ctrl);
    if (ctrl->poisoned) {
        if (ctrl->udm_parent)
            device_quarantine(ctrl->udm_parent, ctrl);
        xhci_platform_fail_unsafe(ctrl, "controller poisoned during port probe");
        return DEVICE_UNSAFE;
    }
    return 0;
}

int xhci_platform_register_bind(struct platform_device *pdev,
                                const char *name, const char *compatible,
                                uint64_t phys, uint64_t span, void *probe_data)
{
    if (!pdev || !name || !compatible)
        return -EINVAL;
    memset(pdev, 0, sizeof(*pdev));
    device_init(&pdev->dev, name, NULL);
    strncpy(pdev->compatible, compatible, sizeof(pdev->compatible) - 1);
    pdev->compatible[sizeof(pdev->compatible) - 1] = '\0';
    struct resource r_mem = resource_mmio(phys, span, 0, "regs");
    int rc = device_add_resource(&pdev->dev, &r_mem);
    if (rc != 0)
        return rc;
    pdev->dev.driver_data = probe_data;
    rc = platform_device_register(pdev);
    if (rc != 0)
        return rc;
    return bus_bind_device(&pdev->dev);
}
