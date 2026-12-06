/* kernel/arch/aarch64/driver/q8b_xhci.c — Dragon Q8B ACPI/platform xHCI provider */
#include <arch/aarch64/boot_direct_map.h>
#include <arch/mmu.h>
#include <arch/aarch64/q8b_xhci.h>
#include <arch/aarch64/xhci_dma.h>
#include <bus/platform/platform.h>
#include <device/boot.h>
#include <device/device.h>
#include <driver/xhci.h>
#include <errno.h>
#include <log/log.h>
#include <memory/slab.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <subsys/subsys.h>

#define Q8B_DWC3_GCTL       0xC110U
#define Q8B_DWC3_GSNPSID    0xC120U
#define Q8B_DWC3_GHWPARAMS0 0xC140U

static struct aarch64_xhci_dma_window s_q8b_dma_window;

#ifdef OS01_HOST_TEST
static bool s_test_prepared_override = false;
static const struct q8b_usb_profile *s_test_prepared_profile = NULL;

void q8b_xhci__test_set_prepared(const struct q8b_usb_profile *profile)
{
    s_test_prepared_override = true;
    s_test_prepared_profile = profile;
}

void q8b_xhci__test_reset_state(void)
{
    s_test_prepared_override = false;
    s_test_prepared_profile = NULL;
    memset(&s_q8b_dma_window, 0, sizeof(s_q8b_dma_window));
}
#endif

static inline uint32_t q8b_mmio_read32(volatile uint8_t *base, uint32_t offset)
{
    uint32_t val = 0U;
#if defined(__aarch64__) && !defined(OS01_HOST_TEST)
    __asm__ __volatile__("ldr %w0, [%1]\n\tdsb ld"
                         : "=r"(val) : "r"((uintptr_t)base + offset) : "memory");
#else
    val = *(const volatile uint32_t *)((uintptr_t)base + offset);
#endif
    return val;
}

static int q8b_smmu_mmio_read32(void *ctx, uint32_t offset, uint32_t *out)
{
    volatile uint8_t *smmu = (volatile uint8_t *)ctx;
    if (!smmu || !out)
        return -EINVAL;
    *out = q8b_mmio_read32(smmu, offset);
    return 0;
}

static bool q8b_dwc3_is_host(volatile uint8_t *dwc3_mmio, uint32_t base_off)
{
    uint32_t id = xhci_read32(dwc3_mmio + base_off + 0x20U);
    uint32_t core = (id >> 16) & 0xFFFFU;
    if (core != 0x5533U && core != 0x3331U)
        return false;

    uint32_t hw0 = xhci_read32(dwc3_mmio + base_off + 0x40U);
    if ((hw0 & 0x7U) == 0U)
        return true;

    uint32_t gctl = xhci_read32(dwc3_mmio + base_off + 0x10U);
    uint32_t prtcap = (gctl >> 12) & 0x3U;
    return prtcap == 1U;
}

static int q8b_xhci_attach_with_parent(const struct q8b_usb_profile *profile,
                                       struct device *udm_parent)
{
    if (!profile || profile->profile_id == 0U ||
        profile->xhci_mmio_size < 0x8000ULL || profile->dwc3_mmio_size == 0ULL) {
        return -EINVAL;
    }

    volatile uint8_t *xhci_mmio =
        (volatile uint8_t *)(uintptr_t)(ARCH_PAGE_OFFSET + profile->xhci_mmio_base);
    volatile uint8_t *dwc3_mmio =
        (volatile uint8_t *)(uintptr_t)(ARCH_PAGE_OFFSET + profile->dwc3_mmio_base);
    uint32_t dwc3_base_off =
        (profile->dwc3_mmio_base == profile->xhci_mmio_base) ? 0xC100U : 0U;

    if (!q8b_dwc3_is_host(dwc3_mmio, dwc3_base_off)) {
        log_warn("[q8b-xhci] @ %lx: DWC3 ID/host check failed\n",
                 (unsigned long)profile->xhci_mmio_base);
        return -ENODEV;
    }

    volatile uint8_t *smmu_mmio =
        (volatile uint8_t *)(uintptr_t)(ARCH_PAGE_OFFSET + profile->smmu_base);
    struct q8b_smmu_io smmu_io = {
        .ctx = (void *)(uintptr_t)smmu_mmio,
        .read32 = q8b_smmu_mmio_read32,
    };
    struct aarch64_xhci_dma_window validated_win;
    int rc = q8b_xhci_validate_dma(profile, &smmu_io, &validated_win);
    if (rc != 0) {
        log_warn("[q8b-xhci] SMMU/DMA validation rejected (%d)\n", rc);
        return rc;
    }

    struct xhci_controller *ctrl = (struct xhci_controller *)kmalloc(sizeof(*ctrl));
    if (!ctrl)
        return -ENOMEM;
    memset(ctrl, 0, sizeof(*ctrl));
    mutex_init(&ctrl->io_lock);
    ctrl->io_lock_init = true;
    ctrl->mmio_phys = profile->xhci_mmio_base;
    ctrl->mmio_len = profile->xhci_mmio_size;
    ctrl->mmio_virt = xhci_mmio;

    rc = xhci_parse_capabilities(ctrl);
    if (rc != 0) {
        kfree(ctrl);
        return rc;
    }

    if (!profile->ac64_allowed || !ctrl->ac64) {
        if (validated_win.limit_pa > UINT64_C(0x100000000))
            validated_win.limit_pa = UINT64_C(0x100000000);
    }
    if (validated_win.min_pa >= validated_win.limit_pa) {
        kfree(ctrl);
        return -EINVAL;
    }
    s_q8b_dma_window = validated_win;
    ctrl->dma_ops = aarch64_xhci_noncoherent_dma_ops();
    ctrl->dma_ctx = &s_q8b_dma_window;
    ctrl->boot_route.profile_id = profile->profile_id;
    ctrl->boot_route.root_port = profile->root_port;
    ctrl->boot_route.depth = profile->depth;
    ctrl->boot_route.route = profile->route;
    ctrl->udm_parent = udm_parent;
    snprintf(ctrl->loc_desc, sizeof(ctrl->loc_desc), "q8b-usb0");

    uint32_t usbcmd = xhci_read32(ctrl->op_regs + XHCI_OP_USBCMD);
    uint32_t usbsts = xhci_read32(ctrl->op_regs + XHCI_OP_USBSTS);
    if ((usbcmd & XHCI_CMD_RS) != 0U || (usbsts & XHCI_STS_HCH) == 0U) {
        log_err("[q8b-xhci] %s firmware controller still running (cmd=0x%x sts=0x%x)\n",
                xhci_ctrl_loc(ctrl), usbcmd, usbsts);
        (void)xhci_stop(ctrl);
        if (!ctrl->halted_confirmed) {
            ctrl->poisoned = true;
            ctrl->dma_retained = true;
        } else {
            kfree(ctrl);
        }
        device_fail_unsafe(NULL, "q8b-xhci: firmware controller still running");
        return DEVICE_UNSAFE;
    }

    rc = xhci_reset(ctrl);
    if (rc != 0) {
        if (!ctrl->halted_confirmed) {
            ctrl->poisoned = true;
            ctrl->dma_retained = true;
            device_fail_unsafe(NULL, "q8b-xhci: controller reset unsafe");
            return DEVICE_UNSAFE;
        }
        kfree(ctrl);
        return rc;
    }

    rc = xhci_alloc_dma(ctrl);
    if (rc != 0) {
        xhci_free_dma(ctrl);
        kfree(ctrl);
        return rc;
    }

    rc = xhci_program_rings(ctrl);
    if (rc != 0) {
        ctrl->halted_confirmed = true;
        xhci_free_dma(ctrl);
        kfree(ctrl);
        return rc;
    }

    rc = xhci_run(ctrl);
    if (rc != 0) {
        if (!ctrl->halted_confirmed || ctrl->dma_retained) {
            device_fail_unsafe(NULL, "q8b-xhci: controller start unsafe");
            return DEVICE_UNSAFE;
        }
        xhci_free_dma(ctrl);
        kfree(ctrl);
        return rc;
    }

    rc = xhci_publish_controller(ctrl);
    if (rc != 0) {
        (void)xhci_stop(ctrl);
        if (!ctrl->halted_confirmed) {
            ctrl->poisoned = true;
            ctrl->dma_retained = true;
            device_fail_unsafe(NULL, "q8b-xhci: unpublished controller stop unsafe");
            return DEVICE_UNSAFE;
        }
        xhci_free_dma(ctrl);
        kfree(ctrl);
        return rc;
    }

    log_info("[q8b-xhci] %s running @ %lx dma=[%lx,%lx) (slots=%u, ports=%u)\n",
             xhci_ctrl_loc(ctrl), (unsigned long)profile->xhci_mmio_base,
             (unsigned long)s_q8b_dma_window.min_pa,
             (unsigned long)s_q8b_dma_window.limit_pa,
             ctrl->max_slots, ctrl->max_ports);

    xhci_probe_ports(ctrl);
    if (ctrl->poisoned) {
        device_fail_unsafe(NULL, "q8b-xhci: controller poisoned during port probe");
        return DEVICE_UNSAFE;
    }
    return 0;
}

int q8b_xhci_attach(const struct q8b_usb_profile *profile)
{
    return q8b_xhci_attach_with_parent(profile, NULL);
}

static struct platform_device s_q8b_pdev;

static int q8b_xhci_platform_probe(struct platform_device *pdev)
{
    if (!pdev || !pdev->dev.driver_data)
        return -EINVAL;
    const struct q8b_usb_profile *profile =
        (const struct q8b_usb_profile *)pdev->dev.driver_data;
    return q8b_xhci_attach_with_parent(profile, &pdev->dev);
}

static const char *const s_q8b_xhci_compat[] = {
    "os01,q8b-xhci",
    NULL,
};

static struct platform_driver s_q8b_xhci_pdrv = {
    .driver = {
        .name = "q8b-xhci",
    },
    .compat_table = s_q8b_xhci_compat,
    .probe        = q8b_xhci_platform_probe,
};

static int q8b_xhci_init(void)
{
    const struct q8b_usb_profile *profile =
#ifdef OS01_HOST_TEST
        s_test_prepared_override ? s_test_prepared_profile
                                 : aarch64_q8b_xhci_prepared_profile();
#else
        aarch64_q8b_xhci_prepared_profile();
#endif
    if (!profile) {
        log_info("[q8b-xhci] no Q8B USB host configured\n");
        return 0;
    }

    int drv_rc = platform_driver_register(&s_q8b_xhci_pdrv);
    if (drv_rc != 0 && drv_rc != -EEXIST)
        return drv_rc;

    memset(&s_q8b_pdev, 0, sizeof(s_q8b_pdev));
    device_init(&s_q8b_pdev.dev, "q8b-xhci-0", NULL);
    strncpy(s_q8b_pdev.compatible, "os01,q8b-xhci",
            sizeof(s_q8b_pdev.compatible) - 1);
    struct resource r_mem = resource_mmio(profile->xhci_mmio_base,
                                          profile->xhci_mmio_size, 0, "regs");
    (void)device_add_resource(&s_q8b_pdev.dev, &r_mem);
    s_q8b_pdev.dev.driver_data = (void *)profile;

    int reg_rc = platform_device_register(&s_q8b_pdev);
    if (reg_rc == 0) {
        int bind_rc = bus_bind_device(&s_q8b_pdev.dev);
        if (bind_rc == DEVICE_UNSAFE)
            return DEVICE_UNSAFE;
    }
    return 0;
}

static const char *const q8b_xhci_requires[] = { "device-boot" };

static int q8b_xhci_register(void)
{
    return register_subsys_deps("q8b-xhci", q8b_xhci_init,
                                SUBSYS_PHASE_STORAGE, SUBSYS_FLAG_OPTIONAL,
                                q8b_xhci_requires, 1);
}

#ifdef OS01_HOST_TEST
int q8b_xhci__test_register(void)
{
    return q8b_xhci_register();
}
#else
SUBSYS_INITCALL(q8b_xhci_register);
#endif
