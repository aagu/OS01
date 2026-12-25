/* kernel/arch/aarch64/driver/q8b_xhci.c — Dragon Q8B ACPI/platform xHCI provider */
#include <arch/aarch64/boot_direct_map.h>
#include <arch/mmu.h>
#include <arch/aarch64/q8b_xhci.h>
#include <arch/aarch64/xhci_dma.h>
#include <bus/platform/platform.h>
#include <device/boot.h>
#include <device/device.h>
#include <device/devres.h>
#include <driver/xhci.h>
#include <driver/xhci_platform.h>
#include <errno.h>
#include <log/log.h>
#include <memory/slab.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <subsys/subsys.h>

#define Q8B_DWC3_COLOCATED_GLOBALS_OFFSET 0xC100U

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

static struct xhci_controller *s_q8b_ctrl;

static void q8b_xhci_devres_cleanup(void *data)
{
    struct xhci_controller *ctrl = (struct xhci_controller *)data;
    if (!ctrl || s_q8b_ctrl != ctrl)
        return;
    xhci_unpublish_controller(ctrl);
    s_q8b_ctrl = NULL;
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
    /* Co-located cores share the xHCI window: the mapped aperture is the
     * union of the two declared windows, so the longer one is used.  A
     * dedicated DWC3 window is validated on its own declared span. */
    uint32_t dwc3_base_off;
    uint64_t dwc3_span;
    if (profile->dwc3_mmio_base == profile->xhci_mmio_base) {
        dwc3_base_off = Q8B_DWC3_COLOCATED_GLOBALS_OFFSET;
        dwc3_span = (profile->xhci_mmio_size > profile->dwc3_mmio_size)
                        ? profile->xhci_mmio_size : profile->dwc3_mmio_size;
    } else {
        dwc3_base_off = 0U;
        dwc3_span = profile->dwc3_mmio_size;
    }

    int rc = xhci_dwc3_check_host(dwc3_mmio, dwc3_span, dwc3_base_off);
    if (rc != 0) {
        log_warn("[q8b-xhci] @ %lx: DWC3 ID/host check failed (%d)\n",
                 (unsigned long)profile->xhci_mmio_base, rc);
        return rc;
    }

    /* DWC3 validation precedes the SMMU screening; capability parsing only
     * happens after both board checks accept the device. */
    volatile uint8_t *smmu_mmio =
        (volatile uint8_t *)(uintptr_t)(ARCH_PAGE_OFFSET + profile->smmu_base);
    struct q8b_smmu_io smmu_io = {
        .ctx = (void *)(uintptr_t)smmu_mmio,
        .read32 = q8b_smmu_mmio_read32,
    };
    struct aarch64_xhci_dma_window validated_win;
    rc = q8b_xhci_validate_dma(profile, &smmu_io, &validated_win);
    if (rc != 0) {
        log_warn("[q8b-xhci] SMMU/DMA validation rejected (%d)\n", rc);
        return rc;
    }

    struct xhci_controller *ctrl = NULL;
    rc = xhci_platform_prepare(xhci_mmio, profile->xhci_mmio_base,
                               profile->xhci_mmio_size, udm_parent,
                               "q8b-usb0", &ctrl);
    if (rc != 0)
        return rc;

    /* Board DMA policy: AC64 trim before route wiring; the controller has
     * not started yet, so policy failures release it directly. */
    if (!profile->ac64_allowed || !ctrl->ac64) {
        if (validated_win.limit_pa > UINT64_C(0x100000000))
            validated_win.limit_pa = UINT64_C(0x100000000);
    }
    if (validated_win.min_pa >= validated_win.limit_pa) {
        ctrl->halted_confirmed = true;
        if (!ctrl->udm_parent)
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

    rc = xhci_platform_start(ctrl);
    if (rc != 0)
        return rc;

    s_q8b_ctrl = ctrl;
    if (udm_parent) {
        rc = devm_add_action_or_reset(udm_parent, q8b_xhci_devres_cleanup, ctrl);
        if (rc != 0)
            return rc;
    }

    log_info("[q8b-xhci] %s running @ %lx dma=[%lx,%lx) (slots=%u, ports=%u)\n",
             xhci_ctrl_loc(ctrl), (unsigned long)profile->xhci_mmio_base,
             (unsigned long)s_q8b_dma_window.min_pa,
             (unsigned long)s_q8b_dma_window.limit_pa,
             ctrl->max_slots, ctrl->max_ports);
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

static void q8b_xhci_platform_shutdown(struct platform_device *pdev)
{
    (void)pdev;
    if (s_q8b_ctrl) {
        xhci_unpublish_controller(s_q8b_ctrl);
        s_q8b_ctrl = NULL;
    }
}

static struct platform_driver s_q8b_xhci_pdrv = {
    .driver = {
        .name = "q8b-xhci",
    },
    .compat_table = s_q8b_xhci_compat,
    .probe        = q8b_xhci_platform_probe,
    .shutdown     = q8b_xhci_platform_shutdown,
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

    int bind_rc = xhci_platform_register_bind(&s_q8b_pdev, "q8b-xhci-0",
                                              "os01,q8b-xhci",
                                              profile->xhci_mmio_base,
                                              profile->xhci_mmio_size,
                                              (void *)profile);
    if (bind_rc == DEVICE_UNSAFE)
        return DEVICE_UNSAFE;
    /* single device: normal bind errors are already recorded on it */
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
