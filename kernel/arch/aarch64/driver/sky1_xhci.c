/* kernel/arch/aarch64/driver/sky1_xhci.c — Orange Pi 6 Plus (CIX P1 / Sky1) xHCI provider
 *
 * Exposes the 10 onboard ACPI PNP0D10 DWC3/xHCI controllers on Orange Pi 6 Plus
 * (CIX P1 CD8160 / Sky1) through OS01's shared xhci_platform frontend:
 *   - DSDT0000.dsl verified resources: XHC0..XHC5 + USB0..USB3, Memory32Fixed
 *     0x8000 apertures in [0x09018000, 0x09300000), GICv4 level-triggered
 *     active-high SPIs (GSIV 272..312), and _CCA = 0 (non-coherent DMA).
 *   - Uses aarch64_xhci_noncoherent_dma_ops() for explicit D-cache maintenance
 *     and clamps each controller's DMA window to 4 GiB when AC64 == 0.
 *   - Wires GIC SPI interrupts via arch_irq_register_gsi() with graceful
 *     fallback to XHCI_IRQ_MODE_POLL if IRQ registration or enablement fails.
 */
#include <arch/aarch64/boot_layout.h>
#include <arch/aarch64/boot_mmio.h>
#include <arch/aarch64/ram.h>
#include <arch/aarch64/sky1_xhci.h>
#include <arch/aarch64/xhci_dma.h>
#include <arch/irq.h>
#include <arch/mmu.h>
#include <bus/platform/platform.h>
#include <device/boot.h>
#include <device/device.h>
#include <device/devres.h>
#include <device/resource.h>
#include <driver/xhci.h>
#include <driver/xhci_platform.h>
#include <errno.h>
#include <log/log.h>
#include <memory/slab.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <subsys/subsys.h>

#define SKY1_GIC_SPI_FIRST 32U

/* Verified from Orange Pi 6 Plus DSDT0000.dsl (2026-12-30, _HID="PNP0D10",
 * _CCA=0, Memory32Fixed 0x8000, Interrupt Level/ActiveHigh/Exclusive). */
static const struct sky1_xhci_desc s_sky1_xhci_table[AARCH64_SKY1_MAX_XHCI] = {
    { "XHC0", 0U, 0x09018000ULL, AARCH64_SKY1_XHCI_MMIO_LEN, 294U, false },
    { "XHC1", 1U, 0x09088000ULL, AARCH64_SKY1_XHCI_MMIO_LEN, 300U, false },
    { "XHC2", 2U, 0x090F8000ULL, AARCH64_SKY1_XHCI_MMIO_LEN, 306U, false },
    { "XHC3", 3U, 0x09168000ULL, AARCH64_SKY1_XHCI_MMIO_LEN, 312U, false },
    { "XHC4", 4U, 0x091D8000ULL, AARCH64_SKY1_XHCI_MMIO_LEN, 284U, false },
    { "XHC5", 5U, 0x091E8000ULL, AARCH64_SKY1_XHCI_MMIO_LEN, 289U, false },
    { "USB0", 6U, 0x09268000ULL, AARCH64_SKY1_XHCI_MMIO_LEN, 272U, false },
    { "USB1", 7U, 0x09298000ULL, AARCH64_SKY1_XHCI_MMIO_LEN, 275U, false },
    { "USB2", 8U, 0x092C8000ULL, AARCH64_SKY1_XHCI_MMIO_LEN, 278U, false },
    { "USB3", 9U, 0x092F8000ULL, AARCH64_SKY1_XHCI_MMIO_LEN, 281U, false },
};

struct sky1_prepared_slot {
    bool                 valid;
    struct sky1_xhci_desc desc;
    volatile uint8_t    *mmio_va;
};

struct sky1_xhci_plat_ctx {
    uint32_t             index;
    struct sky1_xhci_desc desc;
    volatile uint8_t    *mmio_va;
};

static struct sky1_prepared_slot      s_sky1_prepared[AARCH64_SKY1_MAX_XHCI];
static uint32_t                       s_sky1_prepared_count = 0U;
static struct aarch64_xhci_dma_window s_sky1_dma_windows[AARCH64_SKY1_MAX_XHCI];
static struct xhci_controller        *s_sky1_ctrls[AARCH64_SKY1_MAX_XHCI];
static uint32_t                       s_sky1_irq_gsiv[AARCH64_SKY1_MAX_XHCI];
static char                           s_sky1_irq_names[AARCH64_SKY1_MAX_XHCI][16];
static struct platform_device         s_sky1_pdevs[AARCH64_SKY1_MAX_XHCI];
static struct sky1_xhci_plat_ctx      s_sky1_plat_ctx[AARCH64_SKY1_MAX_XHCI];

#ifdef OS01_HOST_TEST
static bool     s_test_dma_override = false;
static uint64_t s_test_dma_min_pa = 0ULL;
static uint64_t s_test_dma_limit_pa = 0ULL;
#endif

const struct sky1_xhci_desc *sky1_xhci_default_table(uint32_t *out_count)
{
    if (out_count)
        *out_count = AARCH64_SKY1_MAX_XHCI;
    return s_sky1_xhci_table;
}

uint32_t sky1_xhci_prepared_count(void)
{
    return s_sky1_prepared_count;
}

int sky1_xhci_prepare_table(const struct boot_context *boot,
                            const struct sky1_xhci_desc *table,
                            uint32_t count)
{
    s_sky1_prepared_count = 0U;
    memset(s_sky1_prepared, 0, sizeof(s_sky1_prepared));

    if (!boot || (!table && count > 0U))
        return -EINVAL;
    if (count == 0U)
        return 0;

    struct aarch64_boot_mmio_ctx mmio_ctx;
    int rc = aarch64_boot_mmio_ctx_init(boot, &mmio_ctx);
    if (rc != 0) {
        log_warn("[sky1-xhci] invalid boot memory map (%d), skipping\n", rc);
        return rc;
    }

    for (uint32_t i = 0U; i < count && s_sky1_prepared_count < AARCH64_SKY1_MAX_XHCI; i++) {
        const struct sky1_xhci_desc *d = &table[i];
        if (d->mmio_base == 0ULL || d->mmio_size < AARCH64_SKY1_XHCI_MMIO_LEN) {
            log_warn("[sky1-xhci] entry[%u] invalid MMIO base=%lx size=%lx, skipping\n",
                     i, (unsigned long)d->mmio_base, (unsigned long)d->mmio_size);
            continue;
        }
        rc = aarch64_boot_mmio_map(&mmio_ctx, d->mmio_base, d->mmio_size);
        if (rc != 0) {
            log_warn("[sky1-xhci] failed to map %s @ %lx (%d)\n",
                     d->acpi_name ? d->acpi_name : "xhci",
                     (unsigned long)d->mmio_base, rc);
            continue;
        }
        uint32_t slot = s_sky1_prepared_count++;
        s_sky1_prepared[slot].valid = true;
        s_sky1_prepared[slot].desc = *d;
        s_sky1_prepared[slot].mmio_va =
            (volatile uint8_t *)(uintptr_t)(ARCH_PAGE_OFFSET + d->mmio_base);
    }

    return 0;
}

int aarch64_sky1_xhci_prepare(const struct boot_context *boot)
{
    s_sky1_prepared_count = 0U;
    memset(s_sky1_prepared, 0, sizeof(s_sky1_prepared));

#if defined(AARCH64_PLATFORM_ID) && (AARCH64_PLATFORM_ID == AARCH64_PLATFORM_ID_OPI6PLUS)
    if (!boot || !boot_context_valid(boot) ||
        (boot->flags & BOOT_CONTEXT_HAS_ACPI) == 0u) {
        return 0;
    }
    return sky1_xhci_prepare_table(boot, s_sky1_xhci_table, AARCH64_SKY1_MAX_XHCI);
#else
    (void)boot;
    return 0;
#endif
}

static void sky1_xhci_irq_cb(uint32_t gsi, void *ctx, pt_regs_t *regs)
{
    (void)gsi;
    (void)regs;
    struct xhci_controller *ctrl = (struct xhci_controller *)ctx;
    (void)xhci_irq_handle(ctrl);
}

static int sky1_xhci_compute_dma_window(bool ac64,
                                        struct aarch64_xhci_dma_window *out)
{
    if (!out)
        return -EINVAL;

    uint64_t min_pa = AARCH64_SKY1_DMA_MIN_PA;
    uint64_t limit_pa = UINT64_C(0x100000000);

#ifdef OS01_HOST_TEST
    if (s_test_dma_override) {
        min_pa = s_test_dma_min_pa;
        limit_pa = s_test_dma_limit_pa;
    } else
#endif
    {
        const struct aarch64_ram_map *rm = aarch64_ram_map_get();
        if (rm && rm->count > 0U) {
            uint64_t lo = UINT64_MAX;
            uint64_t hi = 0ULL;
            for (uint32_t i = 0U; i < rm->count && i < AARCH64_RAM_MAX_RANGES; i++) {
                if (rm->ranges[i].start < rm->ranges[i].end) {
                    if (rm->ranges[i].start < lo)
                        lo = rm->ranges[i].start;
                    if (rm->ranges[i].end > hi)
                        hi = rm->ranges[i].end;
                }
            }
            if (lo < hi) {
                min_pa = lo;
                limit_pa = hi;
            }
        }
    }

    if (!ac64 && limit_pa > UINT64_C(0x100000000))
        limit_pa = UINT64_C(0x100000000);
    if (min_pa >= limit_pa)
        return -EINVAL;

    out->min_pa = min_pa;
    out->limit_pa = limit_pa;
    return 0;
}

static void sky1_xhci_teardown_slot(uint32_t index)
{
    if (index >= AARCH64_SKY1_MAX_XHCI)
        return;
    struct xhci_controller *ctrl = s_sky1_ctrls[index];
    if (ctrl) {
        xhci_irq_disable(ctrl);
        if (s_sky1_irq_gsiv[index] != 0U) {
            (void)arch_irq_unregister_gsi(s_sky1_irq_gsiv[index]);
            s_sky1_irq_gsiv[index] = 0U;
        }
        xhci_unpublish_controller(ctrl);
        s_sky1_ctrls[index] = NULL;
    }
}

static void sky1_xhci_devres_cleanup(void *data)
{
    uint32_t index = (uint32_t)(uintptr_t)data;
    sky1_xhci_teardown_slot(index);
}

static int sky1_xhci_attach_mmio_with_parent(uint32_t index,
                                             const struct sky1_xhci_desc *desc,
                                             volatile uint8_t *mmio,
                                             struct device *udm_parent)
{
    if (index >= AARCH64_SKY1_MAX_XHCI || !desc || !mmio ||
        desc->mmio_size < AARCH64_SKY1_XHCI_MMIO_LEN) {
        return -EINVAL;
    }

    const char *acpi_name = desc->acpi_name ? desc->acpi_name : "xhci";
    (void)acpi_name;

    /* Reject unpowered or unimplemented slots cleanly before capability parsing. */
    uint32_t cap0 = xhci_read32(mmio + XHCI_CAP_CAPLENGTH);
    if (cap0 == 0x00000000U || cap0 == 0xFFFFFFFFU) {
        log_info("[sky1-xhci] %s @ %lx absent/powered-off (cap0=0x%x), skipping\n",
                 acpi_name, (unsigned long)desc->mmio_base, cap0);
        return -ENODEV;
    }

    char loc[16];
    snprintf(loc, sizeof(loc), "sky1-usb%u", index);
    struct xhci_controller *ctrl = NULL;
    int rc = xhci_platform_prepare(mmio, desc->mmio_base, desc->mmio_size,
                                   udm_parent, loc, &ctrl);
    if (rc != 0)
        return rc;

    struct aarch64_xhci_dma_window dma_win;
    rc = sky1_xhci_compute_dma_window(ctrl->ac64, &dma_win);
    if (rc != 0) {
        ctrl->halted_confirmed = true;
        if (!ctrl->udm_parent)
            kfree(ctrl);
        return rc;
    }

    s_sky1_dma_windows[index] = dma_win;
    /* All 10 Sky1 xHCI controllers advertise _CCA=0 (non-coherent DMA). */
    ctrl->dma_ops = aarch64_xhci_noncoherent_dma_ops();
    ctrl->dma_ctx = &s_sky1_dma_windows[index];

    rc = xhci_platform_start(ctrl);
    if (rc != 0)
        return rc;

    s_sky1_ctrls[index] = ctrl;

    if (desc->gsiv >= SKY1_GIC_SPI_FIRST) {
        snprintf(s_sky1_irq_names[index], sizeof(s_sky1_irq_names[index]),
                 "sky1-xhci-%u", index);
        int irq_rc = arch_irq_register_gsi(desc->gsiv, sky1_xhci_irq_cb, ctrl,
                                           s_sky1_irq_names[index]);
        if (irq_rc == 0) {
            s_sky1_irq_gsiv[index] = desc->gsiv;
            ctrl->irq_mode = XHCI_IRQ_MODE_PLATFORM;
            ctrl->irq_vector = desc->gsiv;
            if (xhci_irq_enable(ctrl) != 0) {
                log_warn("[sky1-xhci] %s (%s) irq enable failed (gsiv=%u), falling back to poll\n",
                         xhci_ctrl_loc(ctrl), acpi_name, desc->gsiv);
                (void)arch_irq_unregister_gsi(desc->gsiv);
                s_sky1_irq_gsiv[index] = 0U;
                ctrl->irq_mode = XHCI_IRQ_MODE_POLL;
                ctrl->irq_vector = 0U;
            } else {
                log_info("[sky1-xhci] %s (%s) GIC SPI wired (gsiv=%u)\n",
                         xhci_ctrl_loc(ctrl), acpi_name, desc->gsiv);
                if (udm_parent && udm_parent->registered) {
                    struct resource r = {
                        .type  = RESOURCE_IRQ,
                        .start = desc->gsiv,
                        .end   = desc->gsiv,
                        .flags = 0U, /* Level-triggered ActiveHigh */
                        .name  = "sky1-xhci-irq",
                    };
                    (void)device_add_resource(udm_parent, &r);
                }
            }
        } else {
            log_warn("[sky1-xhci] %s (%s) GIC SPI register failed (gsiv=%u rc=%d), falling back to poll\n",
                     xhci_ctrl_loc(ctrl), acpi_name, desc->gsiv, irq_rc);
        }
    }

    if (udm_parent) {
        rc = devm_add_action_or_reset(udm_parent, sky1_xhci_devres_cleanup,
                                      (void *)(uintptr_t)index);
        if (rc != 0)
            return rc;
    }

    log_info("[sky1-xhci] %s (%s) running @ %lx dma=[%lx,%lx) (slots=%u, ports=%u, irq=%s)\n",
             xhci_ctrl_loc(ctrl), acpi_name,
             (unsigned long)desc->mmio_base,
             (unsigned long)s_sky1_dma_windows[index].min_pa,
             (unsigned long)s_sky1_dma_windows[index].limit_pa,
             ctrl->max_slots, ctrl->max_ports,
             xhci_irq_mode_name(ctrl->irq_mode));
    return 0;
}

int sky1_xhci_attach_mmio(uint32_t index,
                          const struct sky1_xhci_desc *desc,
                          volatile uint8_t *mmio)
{
    return sky1_xhci_attach_mmio_with_parent(index, desc, mmio, NULL);
}

static int sky1_xhci_platform_probe(struct platform_device *pdev)
{
    if (!pdev || !pdev->dev.driver_data)
        return -EINVAL;
    const struct sky1_xhci_plat_ctx *ctx =
        (const struct sky1_xhci_plat_ctx *)pdev->dev.driver_data;
    return sky1_xhci_attach_mmio_with_parent(ctx->index, &ctx->desc,
                                             ctx->mmio_va, &pdev->dev);
}

static void sky1_xhci_platform_shutdown(struct platform_device *pdev)
{
    if (!pdev || !pdev->dev.driver_data)
        return;
    const struct sky1_xhci_plat_ctx *ctx =
        (const struct sky1_xhci_plat_ctx *)pdev->dev.driver_data;
    sky1_xhci_teardown_slot(ctx->index);
}

static const char *const s_sky1_xhci_compat[] = {
    "os01,sky1-xhci",
    NULL,
};

static struct platform_driver s_sky1_xhci_pdrv = {
    .driver = {
        .name = "sky1-xhci",
    },
    .compat_table = s_sky1_xhci_compat,
    .probe        = sky1_xhci_platform_probe,
    .shutdown     = sky1_xhci_platform_shutdown,
};

static int sky1_xhci_init(void)
{
    if (s_sky1_prepared_count == 0U) {
        log_info("[sky1-xhci] no Sky1 USB host configured\n");
        return 0;
    }

    int drv_rc = platform_driver_register(&s_sky1_xhci_pdrv);
    if (drv_rc != 0 && drv_rc != -EEXIST)
        return drv_rc;

    for (uint32_t i = 0U; i < s_sky1_prepared_count && i < AARCH64_SKY1_MAX_XHCI; i++) {
        if (!s_sky1_prepared[i].valid)
            continue;
        char pname[16];
        snprintf(pname, sizeof(pname), "sky1-xhci-%u", i);
        s_sky1_plat_ctx[i] = (struct sky1_xhci_plat_ctx){
            .index   = i,
            .desc    = s_sky1_prepared[i].desc,
            .mmio_va = s_sky1_prepared[i].mmio_va,
        };
        int rc = xhci_platform_register_bind(&s_sky1_pdevs[i], pname,
                                             "os01,sky1-xhci",
                                             s_sky1_prepared[i].desc.mmio_base,
                                             s_sky1_prepared[i].desc.mmio_size,
                                             &s_sky1_plat_ctx[i]);
        if (rc == DEVICE_UNSAFE)
            return DEVICE_UNSAFE;
        if (rc == -ENOSPC)
            break;
        /* Single-device non-unsafe errors are recorded on the device; continue. */
    }

    /* Post-HCRST settle: Sky1 USBSSP root ports report CCS=0 immediately after
     * HCRST and re-assert CCS=1 once connect detection completes (~500 ms).
     * Wait once across all started controllers, then re-probe any controller
     * with a newly connected port. */
    xhci_delay_ms(500);
    for (uint32_t i = 0U; i < s_sky1_prepared_count && i < AARCH64_SKY1_MAX_XHCI; i++) {
        struct xhci_controller *ctrl = s_sky1_ctrls[i];
        if (!ctrl || !ctrl->op_regs)
            continue;
        bool any_ccs = false;
        for (uint32_t p = 1; p <= ctrl->max_ports; p++) {
            uint32_t psc = xhci_read32(ctrl->op_regs + 0x400 + (p - 1) * 0x10);
            if (psc & XHCI_PORTSC_CCS) {
                any_ccs = true;
                break;
            }
        }
        if (any_ccs)
            xhci_probe_ports(ctrl);
    }
    return 0;
}

static const char *const sky1_xhci_requires[] = { "device-boot" };

static int sky1_xhci_register(void)
{
    return register_subsys_deps("sky1-xhci", sky1_xhci_init,
                                SUBSYS_PHASE_STORAGE, SUBSYS_FLAG_OPTIONAL,
                                sky1_xhci_requires, 1);
}

#ifdef OS01_HOST_TEST
void sky1_xhci__test_reset(void)
{
    memset(s_sky1_prepared, 0, sizeof(s_sky1_prepared));
    s_sky1_prepared_count = 0U;
    memset(s_sky1_dma_windows, 0, sizeof(s_sky1_dma_windows));
    memset(s_sky1_ctrls, 0, sizeof(s_sky1_ctrls));
    memset(s_sky1_irq_gsiv, 0, sizeof(s_sky1_irq_gsiv));
    memset(s_sky1_irq_names, 0, sizeof(s_sky1_irq_names));
    memset(s_sky1_pdevs, 0, sizeof(s_sky1_pdevs));
    memset(s_sky1_plat_ctx, 0, sizeof(s_sky1_plat_ctx));
    s_test_dma_override = false;
    s_test_dma_min_pa = 0ULL;
    s_test_dma_limit_pa = 0ULL;
}

void sky1_xhci__test_set_prepared_slot(uint32_t idx,
                                       const struct sky1_xhci_desc *desc,
                                       volatile uint8_t *mmio_va)
{
    if (idx >= AARCH64_SKY1_MAX_XHCI || !desc)
        return;
    s_sky1_prepared[idx].valid = true;
    s_sky1_prepared[idx].desc = *desc;
    s_sky1_prepared[idx].mmio_va = mmio_va;
    if (idx + 1U > s_sky1_prepared_count)
        s_sky1_prepared_count = idx + 1U;
}

void sky1_xhci__test_set_dma_window(uint64_t min_pa, uint64_t limit_pa)
{
    s_test_dma_override = true;
    s_test_dma_min_pa = min_pa;
    s_test_dma_limit_pa = limit_pa;
}

int sky1_xhci__test_init(void)
{
    return sky1_xhci_init();
}

int sky1_xhci__test_register(void)
{
    return sky1_xhci_register();
}
#else
SUBSYS_INITCALL(sky1_xhci_register);
#endif
