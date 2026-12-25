/* kernel/arch/aarch64/driver/rp1_xhci.c — WoR RP1 xHCI platform provider */
#include <arch/aarch64/boot_mmio.h>
#include <arch/aarch64/rp1_xhci.h>
#ifndef OS01_HOST_TEST
#include <arch/aarch64/rp1_irq.h>
#include <device/resource.h>
#endif
#include <arch/mmu.h>
#include <bus/platform/platform.h>
#include <device/boot.h>
#include <device/device.h>
#include <device/devres.h>
#include <driver/xhci.h>
#include <driver/xhci_platform.h>
#include <errno.h>
#include <log/log.h>
#include <memory/slab.h>
#include <stdio.h>
#include <string.h>
#include <subsys/subsys.h>

#define RP1_DWC3_GLOBALS_OFFSET 0xC100U
#define BCM2712_EXT_CFG_INDEX 0x9000U

void aarch64_rp1_xhci_dma_set_window(uint64_t min_pa, uint64_t limit_pa);
void *aarch64_rp1_xhci_dma_ctx(void);

struct rp1_prepared_ctrl {
    bool valid;
    uint64_t cpu_pa;
    uint64_t size;
};

static struct rp1_prepared_ctrl s_prepared[AARCH64_RP1_MAX_XHCI];
static uint32_t s_prepared_count = 0U;
static struct aarch64_rp1_pcie_resources s_rp1_res;
static struct xhci_controller *s_rp1_ctrls[AARCH64_RP1_MAX_XHCI];
#ifndef OS01_HOST_TEST
static struct rp1_irq *s_rp1_irq_handles[AARCH64_RP1_MAX_XHCI];

static void rp1_xhci_irq_cb(void *arg)
{
    struct xhci_controller *ctrl = (struct xhci_controller *)arg;
    (void)xhci_irq_handle(ctrl);
}
#endif

static inline uint32_t rp1_mmio_read32(void *ctx, uint32_t offset)
{
    uintptr_t base = (uintptr_t)ctx;
    uint32_t val = 0U;
#if defined(__aarch64__) && !defined(OS01_HOST_TEST)
    __asm__ __volatile__("ldr %w0, [%1]\n\tdsb ld"
                         : "=r"(val) : "r"(base + offset) : "memory");
#else
    val = *(const volatile uint32_t *)(base + offset);
#endif
    return val;
}

static inline void rp1_mmio_write32(void *ctx, uint32_t offset, uint32_t val)
{
    uintptr_t base = (uintptr_t)ctx;
#if defined(__aarch64__) && !defined(OS01_HOST_TEST)
    __asm__ __volatile__("str %w0, [%1]\n\tdsb st"
                         :: "r"(val), "r"(base + offset) : "memory");
#else
    *(volatile uint32_t *)(base + offset) = val;
#endif
}

static uint32_t rp1_cfg_save_select(void *ctx, uint32_t bdf)
{
    uint32_t prev = rp1_mmio_read32(ctx, BCM2712_EXT_CFG_INDEX);
    rp1_mmio_write32(ctx, BCM2712_EXT_CFG_INDEX, bdf);
    return prev;
}

static void rp1_cfg_restore(void *ctx, uint32_t saved)
{
    rp1_mmio_write32(ctx, BCM2712_EXT_CFG_INDEX, saved);
}

int aarch64_rp1_xhci_prepare(const struct boot_context *ctx)
{
    s_prepared_count = 0U;
    memset(s_prepared, 0, sizeof(s_prepared));
    memset(&s_rp1_res, 0, sizeof(s_rp1_res));

    const struct aarch64_rp1_xhci_desc *desc = aarch64_rp1_xhci_desc_get();
    if (!desc || !desc->valid || desc->controller_count == 0U)
        return 0;

    struct aarch64_boot_mmio_ctx mmio_ctx;
    int rc = aarch64_boot_mmio_ctx_init(ctx, &mmio_ctx);
    if (rc != 0) {
        log_warn("[rp1-xhci] invalid boot memory map (%d), skipping\n", rc);
        return 0;
    }

    rc = aarch64_boot_mmio_map(&mmio_ctx, desc->rc_reg_base, desc->rc_reg_size);
    if (rc != 0) {
        log_warn("[rp1-xhci] failed to map BCM2712 RC window (%d)\n", rc);
        return 0;
    }

    void *rc_va = (void *)(uintptr_t)(ARCH_PAGE_OFFSET + desc->rc_reg_base);
    struct aarch64_rp1_pcie_io io = {
        .ctx = rc_va,
        .rc_read32 = rp1_mmio_read32,
        .cfg_save_select = rp1_cfg_save_select,
        .cfg_restore = rp1_cfg_restore,
    };
    rc = aarch64_rp1_pcie_resources(desc, &io, &s_rp1_res);
    if (rc != 0 || !s_rp1_res.valid) {
        log_warn("[rp1-xhci] WoR PCIe/RP1 precondition rejected (%d)\n", rc);
        return 0;
    }

    for (uint32_t i = 0U; i < desc->controller_count && i < AARCH64_RP1_MAX_XHCI; i++) {
        const struct aarch64_rp1_xhci_slot *slot = &desc->controllers[i];
        if (!slot->valid || slot->size < AARCH64_RP1_XHCI_MMIO_SIZE)
            continue;
        if (s_rp1_res.bar1_cpu_base > UINT64_MAX - slot->rp1_offset)
            continue;
        uint64_t cpu_pa = s_rp1_res.bar1_cpu_base + slot->rp1_offset;
        rc = aarch64_boot_mmio_map(&mmio_ctx, cpu_pa, slot->size);
        if (rc != 0) {
            log_warn("[rp1-xhci] failed to map DWC3[%u] @ %lx (%d)\n",
                     i, (unsigned long)cpu_pa, rc);
            continue;
        }
        s_prepared[s_prepared_count++] = (struct rp1_prepared_ctrl){
            .valid = true,
            .cpu_pa = cpu_pa,
            .size = slot->size,
        };
    }

    return 0;
}

static void rp1_xhci_teardown_slot(uint32_t index)
{
    if (index >= AARCH64_RP1_MAX_XHCI)
        return;
    struct xhci_controller *ctrl = s_rp1_ctrls[index];
    if (ctrl) {
        xhci_unpublish_controller(ctrl);
#ifndef OS01_HOST_TEST
        if (s_rp1_irq_handles[index]) {
            rp1_irq_release(s_rp1_irq_handles[index], true);
            s_rp1_irq_handles[index] = NULL;
        }
#endif
        s_rp1_ctrls[index] = NULL;
    }
}

static void rp1_xhci_devres_cleanup(void *data)
{
    uint32_t index = (uint32_t)(uintptr_t)data;
    rp1_xhci_teardown_slot(index);
}

static int rp1_xhci_attach_mmio_with_parent(uint32_t index, volatile uint8_t *mmio,
                                            uint64_t cpu_pa, uint64_t span,
                                            struct device *udm_parent)
{
    /* The declared aperture covers the DWC3 globals; the xHCI capability
     * window handed to the controller stays at 0x8000. */
    int rc = xhci_dwc3_check_host(mmio, span, RP1_DWC3_GLOBALS_OFFSET);
    if (rc != 0) {
        log_warn("[rp1-xhci] ctrl[%u] @ %lx: DWC3 ID/host check failed (%d)\n",
                 index, (unsigned long)cpu_pa, rc);
        return rc;
    }

    char loc[16];
    snprintf(loc, sizeof(loc), "rp1-usb%u", index);
    struct xhci_controller *ctrl = NULL;
    rc = xhci_platform_prepare(mmio, cpu_pa, AARCH64_RP1_XHCI_MMIO_SIZE,
                               udm_parent, loc, &ctrl);
    if (rc != 0)
        return rc;

    ctrl->dma_ops = aarch64_rp1_xhci_dma_ops();
    ctrl->dma_ctx = aarch64_rp1_xhci_dma_ctx();

    rc = xhci_platform_start(ctrl);
    if (rc != 0)
        return rc;

    if (index < AARCH64_RP1_MAX_XHCI) {
        s_rp1_ctrls[index] = ctrl;
#ifndef OS01_HOST_TEST
        const struct aarch64_rp1_xhci_desc *desc = aarch64_rp1_xhci_desc_get();
        if (desc && desc->valid && index < desc->controller_count &&
            desc->controllers[index].has_irq) {
            uint32_t src = desc->controllers[index].irq_source;
            struct rp1_irq *h = NULL;
            int prc = rp1_irq_prepare(src, RP1_IRQ_EDGE_RISING, rp1_xhci_irq_cb, ctrl, &h);
            int crc = 0;
            if (prc == 0)
                crc = rp1_irq_commit(h);
            if (prc == 0 && crc == 0) {
                /* xhci_irq_enable() is mode-gated: it silently no-ops while
                 * irq_mode is still POLL, so claim PLATFORM before enabling
                 * and roll back on failure (rp1_xhci_irq_cb only forwards
                 * to xhci_irq_handle, which does not depend on irq_mode). */
                s_rp1_irq_handles[index] = h;
                ctrl->irq_mode = XHCI_IRQ_MODE_PLATFORM;
                ctrl->irq_vector = src;
                if (xhci_irq_enable(ctrl) != 0) {
                    log_warn("[rp1-xhci] %s irq enable failed, falling back to poll\n",
                             xhci_ctrl_loc(ctrl));
                    rp1_irq_release(h, true);
                    s_rp1_irq_handles[index] = NULL;
                    ctrl->irq_mode = XHCI_IRQ_MODE_POLL;
                    ctrl->irq_vector = 0U;
                } else {
                    log_info("[rp1-xhci] %s platform irq wired (src=%u)\n",
                             xhci_ctrl_loc(ctrl), src);
                    if (udm_parent && udm_parent->registered) {
                        struct resource r = {
                            .type  = RESOURCE_IRQ,
                            .start = src,
                            .end   = src,
                            /* flags bit0 = edge-triggered (RP1_IRQ_EDGE_RISING) */
                            .flags = 0x1U,
                            .name  = "rp1-xhci-irq",
                        };
                        (void)device_add_resource(udm_parent, &r);
                    }
                }
            } else {
                log_warn("[rp1-xhci] %s rp1_irq failed: prepare rc=%d commit rc=%d (src=%u)\n",
                         xhci_ctrl_loc(ctrl), prc, crc, src);
                if (h)
                    rp1_irq_release(h, true);
            }
        } else {
            log_warn("[rp1-xhci] %s no DTB irq: desc=%p valid=%u count=%u has_irq=%u\n",
                     xhci_ctrl_loc(ctrl), (const void *)desc,
                     desc ? (unsigned)desc->valid : 0U,
                     desc ? desc->controller_count : 0U,
                     (desc && index < desc->controller_count)
                         ? (unsigned)desc->controllers[index].has_irq : 0U);
        }
#endif
    }

    if (udm_parent && index < AARCH64_RP1_MAX_XHCI) {
        rc = devm_add_action_or_reset(udm_parent, rp1_xhci_devres_cleanup,
                                      (void *)(uintptr_t)index);
        if (rc != 0)
            return rc;
    }

    log_info("[rp1-xhci] %s running @ %lx (slots=%u, ports=%u)\n",
             xhci_ctrl_loc(ctrl), (unsigned long)cpu_pa,
             ctrl->max_slots, ctrl->max_ports);
    return 0;
}

int rp1_xhci_attach_mmio(uint32_t index, volatile uint8_t *mmio, uint64_t cpu_pa, uint64_t span)
{
    return rp1_xhci_attach_mmio_with_parent(index, mmio, cpu_pa, span, NULL);
}

struct rp1_xhci_plat_ctx {
    uint32_t index;
    uint64_t cpu_pa;
    uint64_t size;
};

static struct platform_device s_rp1_pdevs[AARCH64_RP1_MAX_XHCI];
static struct rp1_xhci_plat_ctx s_rp1_plat_ctx[AARCH64_RP1_MAX_XHCI];

static int rp1_xhci_platform_probe(struct platform_device *pdev)
{
    if (!pdev || !pdev->dev.driver_data)
        return -EINVAL;
    const struct rp1_xhci_plat_ctx *ctx =
        (const struct rp1_xhci_plat_ctx *)pdev->dev.driver_data;
    volatile uint8_t *mmio =
        (volatile uint8_t *)(uintptr_t)(ARCH_PAGE_OFFSET + ctx->cpu_pa);
    return rp1_xhci_attach_mmio_with_parent(ctx->index, mmio,
                                            ctx->cpu_pa, ctx->size, &pdev->dev);
}

static const char *const s_rp1_xhci_compat[] = {
    "os01,rp1-xhci",
    NULL,
};

static void rp1_xhci_platform_shutdown(struct platform_device *pdev)
{
    if (!pdev || !pdev->dev.driver_data)
        return;
    const struct rp1_xhci_plat_ctx *ctx =
        (const struct rp1_xhci_plat_ctx *)pdev->dev.driver_data;
    rp1_xhci_teardown_slot(ctx->index);
}

static struct platform_driver s_rp1_xhci_pdrv = {
    .driver = {
        .name = "rp1-xhci",
    },
    .compat_table = s_rp1_xhci_compat,
    .probe        = rp1_xhci_platform_probe,
    .shutdown     = rp1_xhci_platform_shutdown,
};

static int rp1_xhci_init(void)
{
    if (s_prepared_count == 0U || !s_rp1_res.valid) {
        log_info("[rp1-xhci] no RP1 USB host configured\n");
        return 0;
    }

    log_info("[rp1-xhci] bar1=%lx dma=[%lx,%lx) ctrls=%u\n",
             (unsigned long)s_rp1_res.bar1_cpu_base,
             (unsigned long)s_rp1_res.dma_min_pa,
             (unsigned long)s_rp1_res.dma_limit_pa,
             s_prepared_count);

    aarch64_rp1_xhci_dma_set_window(s_rp1_res.dma_min_pa, s_rp1_res.dma_limit_pa);

    int drv_rc = platform_driver_register(&s_rp1_xhci_pdrv);
    if (drv_rc != 0 && drv_rc != -EEXIST)
        return drv_rc;

    for (uint32_t i = 0U; i < s_prepared_count && i < AARCH64_RP1_MAX_XHCI; i++) {
        if (!s_prepared[i].valid)
            continue;
        char pname[16] = "rp1-xhci-0";
        pname[9] = (char)('0' + i);
        s_rp1_plat_ctx[i] = (struct rp1_xhci_plat_ctx){
            .index  = i,
            .cpu_pa = s_prepared[i].cpu_pa,
            .size   = s_prepared[i].size,
        };
        int rc = xhci_platform_register_bind(&s_rp1_pdevs[i], pname,
                                             "os01,rp1-xhci",
                                             s_prepared[i].cpu_pa,
                                             s_prepared[i].size,
                                             &s_rp1_plat_ctx[i]);
        if (rc == DEVICE_UNSAFE)
            return DEVICE_UNSAFE;
        if (rc == -ENOSPC)
            break; /* publish table full: successors cannot publish either */
        /* other single-device errors: recorded on the device, skip */
    }
    return 0;
}

#ifdef OS01_HOST_TEST
void rp1_xhci__test_reset(void)
{
    memset(s_prepared, 0, sizeof(s_prepared));
    s_prepared_count = 0U;
    memset(&s_rp1_res, 0, sizeof(s_rp1_res));
    memset(s_rp1_pdevs, 0, sizeof(s_rp1_pdevs));
    memset(s_rp1_plat_ctx, 0, sizeof(s_rp1_plat_ctx));
    memset(s_rp1_ctrls, 0, sizeof(s_rp1_ctrls));
}

void rp1_xhci__test_set_prepared_slot(uint32_t idx, uint64_t cpu_pa, uint64_t size)
{
    if (idx >= AARCH64_RP1_MAX_XHCI)
        return;
    s_rp1_res.valid = true;
    s_rp1_res.dma_min_pa = 0ULL;
    s_rp1_res.dma_limit_pa = 0xB0000000ULL;
    s_prepared[idx].valid = true;
    s_prepared[idx].cpu_pa = cpu_pa - ARCH_PAGE_OFFSET;
    s_prepared[idx].size = size;
    if (idx + 1U > s_prepared_count)
        s_prepared_count = idx + 1U;
}

int rp1_xhci__test_init(void)
{
    return rp1_xhci_init();
}
#else
static const char *const rp1_xhci_requires[] = { "device-boot" };

static int rp1_xhci_register(void)
{
    return register_subsys_deps("rp1-xhci", rp1_xhci_init,
                                SUBSYS_PHASE_STORAGE, SUBSYS_FLAG_OPTIONAL,
                                rp1_xhci_requires, 1);
}
SUBSYS_INITCALL(rp1_xhci_register);
#endif
