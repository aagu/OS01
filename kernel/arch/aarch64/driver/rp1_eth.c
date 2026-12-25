/* kernel/arch/aarch64/driver/rp1_eth.c — Raspberry Pi 5 RP1 Ethernet platform glue */
#include <arch/aarch64/rp1_eth.h>

#if !defined(OS01_HAS_NET) || !OS01_HAS_NET

int aarch64_rp1_eth_prepare(const struct boot_context *ctx)
{
    (void)ctx;
    return 0;
}

#else /* OS01_HAS_NET */

#include <arch/aarch64/boot_mmio.h>
#include <arch/aarch64/rp1_irq.h>
#include <arch/aarch64/rp1_xhci.h>
#include <arch/irq.h>
#include <arch/mmu.h>
#include <bus/platform/platform.h>
#include <device/device.h>
#include <device/devres.h>
#include <driver/cadence_gem.h>
#include <net/device.h>
#include <errno.h>
#include <log/log.h>
#include <memory/memory.h>
#include <memory/pmm.h>
#include <stdint.h>
#include <string.h>
#include <subsys/subsys.h>

#if defined(__aarch64__) && !defined(OS01_HOST_TEST)
#include <arch/aarch64/reg.h>
#include <percpu/percpu.h>
#endif

#define BCM2712_EXT_CFG_INDEX 0x9000U
#define RP1_ETH_DMA_32BIT_MAX 0x100000000ULL

/* RP1 GPIO 32 (ETH_RST_N, active-low) lives at pin 4 of Bank 1 (pins 28..33). */
#define RP1_IO_BANK1_OFFSET   0x0D4000ULL
#define RP1_SYS_RIO1_OFFSET   0x0E4000ULL
#define RP1_PADS_BANK1_OFFSET 0x0F4000ULL
#define RP1_GPIO32_PIN_IDX    4U
#define RP1_GPIO32_BIT        (1U << RP1_GPIO32_PIN_IDX)
#define RP1_IO_CTRL_OFF(pin)  (4U + (pin) * 8U)
#define RP1_IO_FUNCSEL_MASK   0x1FU
#define RP1_IO_FUNCSEL_RIO    5U
#define RP1_IO_OUTOVER_MASK   (3U << 12)
#define RP1_IO_OEOVER_MASK    (3U << 14)
#define RP1_RIO_OUT_SET_OFF   0x2000U
#define RP1_RIO_OUT_CLR_OFF   0x3000U
#define RP1_RIO_OE_SET_OFF    0x2004U
#define RP1_PADS_PIN_OFF(pin) (4U + (pin) * 4U)
#define RP1_PADS_OD_BIT       (1U << 7)

static bool s_prepared = false;
static struct aarch64_rp1_pcie_resources s_rp1_res;
static struct aarch64_rp1_eth_desc s_eth_desc;
static uint64_t s_mmio_pa = 0ULL;
static uint64_t s_mmio_size = 0ULL;
static void *s_mmio_va = NULL;
static void *s_io_bank1_va = NULL;
static void *s_sys_rio1_va = NULL;
static void *s_pads_bank1_va = NULL;
static uint64_t s_dma_min_pa = 0ULL;
static uint64_t s_dma_limit_pa = 0ULL;

static struct platform_device s_rp1_eth_pdev;
static struct cadence_gem_dev *s_gem_dev = NULL;

static arch_irq_state_t s_irq_saved_flags = 0;
static bool s_irq_flags_held = false;

/* ── MMIO & PCIe RC helpers ────────────────────────────────────────────── */

static uint32_t rp1_eth_mmio_read32(void *ctx, uint32_t offset)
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

static void rp1_eth_mmio_write32(void *ctx, uint32_t offset, uint32_t val)
{
    uintptr_t base = (uintptr_t)ctx;
#if defined(__aarch64__) && !defined(OS01_HOST_TEST)
    __asm__ __volatile__("str %w0, [%1]\n\tdsb st"
                         :: "r"(val), "r"(base + offset) : "memory");
#else
    *(volatile uint32_t *)(base + offset) = val;
#endif
}

static uint32_t rp1_eth_cfg_save_select(void *ctx, uint32_t bdf)
{
    uint32_t prev = rp1_eth_mmio_read32(ctx, BCM2712_EXT_CFG_INDEX);
    rp1_eth_mmio_write32(ctx, BCM2712_EXT_CFG_INDEX, bdf);
    return prev;
}

static void rp1_eth_cfg_restore(void *ctx, uint32_t saved)
{
    rp1_eth_mmio_write32(ctx, BCM2712_EXT_CFG_INDEX, saved);
}

/* ── D-cache & DMA helpers ─────────────────────────────────────────────── */

static uint32_t rp1_eth_dcache_line_size(void)
{
#if defined(__aarch64__) && !defined(OS01_HOST_TEST)
    uint64_t ctr = 0ULL;
    __asm__ __volatile__("mrs %0, ctr_el0" : "=r"(ctr));
    uint32_t log2_words = (uint32_t)((ctr >> 16) & 0xFU);
    return 4U << log2_words;
#else
    return 64U;
#endif
}

static int rp1_eth_dma_alloc(void *ctx, size_t size, size_t align,
                             struct cadence_gem_dma_buf *out)
{
    (void)ctx;
    if (!out || size == 0U || size > 4096U || align > 4096U)
        return -EINVAL;
    if (s_dma_min_pa >= s_dma_limit_pa)
        return -ENOMEM;

    uint64_t limit = s_dma_limit_pa;
    if (limit > RP1_ETH_DMA_32BIT_MAX)
        limit = RP1_ETH_DMA_32BIT_MAX;
    if (s_dma_min_pa >= limit)
        return -ENOMEM;

    uint64_t pa = alloc_4k_page_in_range(s_dma_min_pa, limit);
    if (!pa)
        return -ENOMEM;

    if (pa < s_dma_min_pa || pa + 4096ULL > limit || (pa & 63ULL) != 0ULL) {
        free_4k_page(pa);
        return -ENOMEM;
    }

    void *va = Phy_To_Virt(pa);
    memset(va, 0, size);
    out->va = va;
    out->pa = pa;
    out->size = size;
    out->handle = (void *)(uintptr_t)pa;
    return 0;
}

static void rp1_eth_dma_free(void *ctx, const struct cadence_gem_dma_buf *buf)
{
    (void)ctx;
    if (!buf || !buf->pa)
        return;
    free_4k_page(buf->pa);
}

static void rp1_eth_dma_sync(void *ctx, void *va, size_t size,
                             enum cadence_gem_dma_dir dir)
{
    (void)ctx;
    if (!va || size == 0U)
        return;

#if defined(__aarch64__) && !defined(OS01_HOST_TEST)
    size_t line = (size_t)rp1_eth_dcache_line_size();
    uintptr_t start = (uintptr_t)va & ~(uintptr_t)(line - 1U);
    uintptr_t end = ((uintptr_t)va + size + line - 1U) & ~(uintptr_t)(line - 1U);

    for (uintptr_t addr = start; addr < end; addr += line) {
        switch (dir) {
        case CADENCE_GEM_DMA_TO_DEVICE:
            __asm__ __volatile__("dc cvac, %0" :: "r"(addr) : "memory");
            break;
        case CADENCE_GEM_DMA_FROM_DEVICE_PREP:
            __asm__ __volatile__("dc civac, %0" :: "r"(addr) : "memory");
            break;
        case CADENCE_GEM_DMA_FROM_DEVICE_DONE:
            __asm__ __volatile__("dc ivac, %0" :: "r"(addr) : "memory");
            break;
        }
    }
    __asm__ __volatile__("dsb sy" ::: "memory");
#else
    (void)dir;
    __sync_synchronize();
#endif
}

/* ── Time & BSP helpers ────────────────────────────────────────────────── */

static void rp1_eth_udelay(void *ctx, uint32_t us)
{
    (void)ctx;
    if (us == 0U)
        return;
#if defined(__aarch64__) && !defined(OS01_HOST_TEST)
    uint64_t freq = cntfrq_el0();
    if (freq == 0ULL)
        return;
    uint64_t ticks = ((uint64_t)us * freq + 999999ULL) / 1000000ULL;
    if (ticks == 0ULL)
        ticks = 1ULL;
    uint64_t start = cntpct_el0();
    while ((cntpct_el0() - start) < ticks)
        __asm__ __volatile__("yield" ::: "memory");
#endif
}

static uint64_t rp1_eth_monotonic_ms(void *ctx)
{
    (void)ctx;
#if defined(__aarch64__) && !defined(OS01_HOST_TEST)
    uint64_t freq = cntfrq_el0();
    if (freq == 0ULL)
        return 0ULL;
    uint64_t cnt = cntpct_el0();
    return (cnt / freq) * 1000ULL + ((cnt % freq) * 1000ULL) / freq;
#else
    return 0ULL;
#endif
}

static bool rp1_eth_is_bsp(void *ctx)
{
    (void)ctx;
#if defined(__aarch64__) && !defined(OS01_HOST_TEST)
    return (this_cpu() != NULL && cpu_id() == 0U);
#else
    return true;
#endif
}

/* ── rp1_irq lifecycle adapters with paired local IRQ masking ──────────── */

static int rp1_eth_irq_prepare(void *ctx, void (*isr)(void *), void *isr_arg,
                               void **irq_out)
{
    (void)ctx;
    if (!s_eth_desc.irq_valid || !isr || !irq_out)
        return -ENODEV;

    arch_irq_state_t flags = arch_local_irq_save();
    struct rp1_irq *handle = NULL;
    int rc = rp1_irq_prepare(s_eth_desc.irq_source, RP1_IRQ_LEVEL_HIGH,
                             isr, isr_arg, &handle);
    if (rc != 0) {
        /* Immediately restore local IRQs on prepare failure (spec §4.6) */
        arch_local_irq_restore(flags);
        return rc;
    }

    s_irq_saved_flags = flags;
    s_irq_flags_held = true;
    *irq_out = handle;
    return 0;
}

static int rp1_eth_irq_commit(void *ctx, void *irq)
{
    (void)ctx;
    int rc = rp1_irq_commit((struct rp1_irq *)irq);
    if (s_irq_flags_held) {
        s_irq_flags_held = false;
        arch_local_irq_restore(s_irq_saved_flags);
    }
    return rc;
}

static int rp1_eth_irq_abort(void *ctx, void *irq, bool device_mask_verified)
{
    (void)ctx;
    int rc = rp1_irq_abort((struct rp1_irq *)irq, device_mask_verified);
    if (s_irq_flags_held) {
        s_irq_flags_held = false;
        arch_local_irq_restore(s_irq_saved_flags);
    }
    return rc;
}

static int rp1_eth_irq_release(void *ctx, void *irq, bool device_mask_verified)
{
    (void)ctx;
    return rp1_irq_release((struct rp1_irq *)irq, device_mask_verified);
}

static const struct cadence_gem_platform_ops s_rp1_eth_gem_ops_irq = {
    .read32       = rp1_eth_mmio_read32,
    .write32      = rp1_eth_mmio_write32,
    .dma_alloc    = rp1_eth_dma_alloc,
    .dma_free     = rp1_eth_dma_free,
    .dma_sync     = rp1_eth_dma_sync,
    .udelay       = rp1_eth_udelay,
    .monotonic_ms = rp1_eth_monotonic_ms,
    .is_bsp       = rp1_eth_is_bsp,
    .irq_prepare  = rp1_eth_irq_prepare,
    .irq_commit   = rp1_eth_irq_commit,
    .irq_abort    = rp1_eth_irq_abort,
    .irq_release  = rp1_eth_irq_release,
};

static const struct cadence_gem_platform_ops s_rp1_eth_gem_ops_poll = {
    .read32       = rp1_eth_mmio_read32,
    .write32      = rp1_eth_mmio_write32,
    .dma_alloc    = rp1_eth_dma_alloc,
    .dma_free     = rp1_eth_dma_free,
    .dma_sync     = rp1_eth_dma_sync,
    .udelay       = rp1_eth_udelay,
    .monotonic_ms = rp1_eth_monotonic_ms,
    .is_bsp       = rp1_eth_is_bsp,
    .irq_prepare  = NULL,
    .irq_commit   = NULL,
    .irq_abort    = NULL,
    .irq_release  = NULL,
};

/* ── Early boot MMIO prepare ───────────────────────────────────────────── */

int aarch64_rp1_eth_prepare(const struct boot_context *ctx)
{
    s_prepared = false;
    s_mmio_pa = 0ULL;
    s_mmio_size = 0ULL;
    s_mmio_va = NULL;
    s_io_bank1_va = NULL;
    s_sys_rio1_va = NULL;
    s_pads_bank1_va = NULL;
    s_dma_min_pa = 0ULL;
    s_dma_limit_pa = 0ULL;
    memset(&s_rp1_res, 0, sizeof(s_rp1_res));
    memset(&s_eth_desc, 0, sizeof(s_eth_desc));

    const struct aarch64_rp1_eth_desc *desc = aarch64_rp1_eth_desc_get();
    if (!desc || !desc->valid)
        return 0;

    if (desc->eth_size < AARCH64_RP1_ETH_MMIO_MIN_SIZE) {
        log_warn("[rp1-eth] invalid MMIO size 0x%lx, skipping\n",
                 (unsigned long)desc->eth_size);
        return 0;
    }

    struct aarch64_boot_mmio_ctx mmio_ctx;
    int rc = aarch64_boot_mmio_ctx_init(ctx, &mmio_ctx);
    if (rc != 0) {
        log_warn("[rp1-eth] invalid boot memory map (%d), skipping\n", rc);
        return 0;
    }

    rc = aarch64_boot_mmio_map(&mmio_ctx, desc->rc_reg_base, desc->rc_reg_size);
    if (rc != 0) {
        log_warn("[rp1-eth] failed to map BCM2712 RC window (%d)\n", rc);
        return 0;
    }

    void *rc_va = (void *)(uintptr_t)(ARCH_PAGE_OFFSET + desc->rc_reg_base);
    struct aarch64_rp1_pcie_io io = {
        .ctx = rc_va,
        .rc_read32 = rp1_eth_mmio_read32,
        .cfg_save_select = rp1_eth_cfg_save_select,
        .cfg_restore = rp1_eth_cfg_restore,
    };

    rc = aarch64_rp1_pcie_decode_bar1_dma(&io, &s_rp1_res);
    if (rc != 0 || !s_rp1_res.valid) {
        log_warn("[rp1-eth] RP1 PCIe BAR1/DMA decode rejected (%d)\n", rc);
        return 0;
    }

    if (s_rp1_res.dma_min_pa >= s_rp1_res.dma_limit_pa) {
        log_warn("[rp1-eth] empty RP1 inbound DMA window, skipping\n");
        return 0;
    }

    if (s_rp1_res.bar1_cpu_base > UINT64_MAX - desc->eth_offset) {
        log_warn("[rp1-eth] BAR1 + eth_offset overflow, skipping\n");
        return 0;
    }

    uint64_t cpu_pa = s_rp1_res.bar1_cpu_base + desc->eth_offset;
    rc = aarch64_boot_mmio_map(&mmio_ctx, cpu_pa, desc->eth_size);
    if (rc != 0) {
        log_warn("[rp1-eth] failed to map GEM MMIO @ 0x%lx (%d)\n",
                 (unsigned long)cpu_pa, rc);
        return 0;
    }

    s_eth_desc = *desc;
    s_mmio_pa = cpu_pa;
    s_mmio_size = desc->eth_size;
    s_mmio_va = (void *)(uintptr_t)(ARCH_PAGE_OFFSET + cpu_pa);
#ifndef OS01_HOST_TEST
    if (aarch64_boot_mmio_map(&mmio_ctx, s_rp1_res.bar1_cpu_base + RP1_IO_BANK1_OFFSET, 0x1000ULL) == 0 &&
        aarch64_boot_mmio_map(&mmio_ctx, s_rp1_res.bar1_cpu_base + RP1_SYS_RIO1_OFFSET, 0x1000ULL) == 0 &&
        aarch64_boot_mmio_map(&mmio_ctx, s_rp1_res.bar1_cpu_base + RP1_PADS_BANK1_OFFSET, 0x1000ULL) == 0) {
        s_io_bank1_va = (void *)(uintptr_t)(ARCH_PAGE_OFFSET + s_rp1_res.bar1_cpu_base + RP1_IO_BANK1_OFFSET);
        s_sys_rio1_va = (void *)(uintptr_t)(ARCH_PAGE_OFFSET + s_rp1_res.bar1_cpu_base + RP1_SYS_RIO1_OFFSET);
        s_pads_bank1_va = (void *)(uintptr_t)(ARCH_PAGE_OFFSET + s_rp1_res.bar1_cpu_base + RP1_PADS_BANK1_OFFSET);
    }
#endif
    s_dma_min_pa = s_rp1_res.dma_min_pa;
    s_dma_limit_pa = (s_rp1_res.dma_limit_pa > RP1_ETH_DMA_32BIT_MAX)
                         ? RP1_ETH_DMA_32BIT_MAX
                         : s_rp1_res.dma_limit_pa;
    s_prepared = true;
    return 0;
}

/* ── UDM platform_driver & subsystem init ──────────────────────────────── */

static void rp1_eth_deassert_phy_reset(void)
{
    if (!s_io_bank1_va || !s_sys_rio1_va || !s_pads_bank1_va)
        return;

    uint32_t pad = rp1_eth_mmio_read32(s_pads_bank1_va, RP1_PADS_PIN_OFF(RP1_GPIO32_PIN_IDX));
    rp1_eth_mmio_write32(s_pads_bank1_va, RP1_PADS_PIN_OFF(RP1_GPIO32_PIN_IDX),
                         pad & ~RP1_PADS_OD_BIT);

    uint32_t ctrl = rp1_eth_mmio_read32(s_io_bank1_va, RP1_IO_CTRL_OFF(RP1_GPIO32_PIN_IDX));
    ctrl &= ~(RP1_IO_FUNCSEL_MASK | RP1_IO_OUTOVER_MASK | RP1_IO_OEOVER_MASK);
    ctrl |= RP1_IO_FUNCSEL_RIO;
    rp1_eth_mmio_write32(s_io_bank1_va, RP1_IO_CTRL_OFF(RP1_GPIO32_PIN_IDX), ctrl);

    /* Assert ETH_RST_N low for 10ms, then release high and wait 20ms for BCM54213PE. */
    rp1_eth_mmio_write32(s_sys_rio1_va, RP1_RIO_OUT_CLR_OFF, RP1_GPIO32_BIT);
    rp1_eth_mmio_write32(s_sys_rio1_va, RP1_RIO_OE_SET_OFF, RP1_GPIO32_BIT);
    rp1_eth_udelay(NULL, 10000U);
    rp1_eth_mmio_write32(s_sys_rio1_va, RP1_RIO_OUT_SET_OFF, RP1_GPIO32_BIT);
    rp1_eth_udelay(NULL, 20000U);
}

static void rp1_eth_devres_release(void *data)
{
    struct platform_device *pdev = (struct platform_device *)data;
    if (!pdev)
        return;
    struct cadence_gem_dev *gdev = s_gem_dev;
    if (!gdev)
        return;

    int rc = cadence_gem_remove(gdev);
    if (rc == 0) {
        s_gem_dev = NULL;
        pdev->dev.driver_data = NULL;
    } else {
        log_warn("[rp1-eth] cadence_gem_remove failed rc=%d; quarantining device\n", rc);
        device_quarantine(&pdev->dev, gdev);
    }
}

static int rp1_eth_platform_probe(struct platform_device *pdev)
{
    if (!pdev || !s_prepared || !s_mmio_va)
        return -EINVAL;

    rp1_eth_deassert_phy_reset();

    struct cadence_gem_config cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.name = "eth0";
    cfg.dcache_line_size = rp1_eth_dcache_line_size();
    cfg.has_mac = s_eth_desc.has_mac;
    if (s_eth_desc.has_mac)
        memcpy(cfg.mac, s_eth_desc.mac, sizeof(cfg.mac));
    cfg.phy_mode = s_eth_desc.phy_mode;
    cfg.has_phy_addr = s_eth_desc.has_phy_addr;
    cfg.phy_addr = s_eth_desc.phy_addr;
    cfg.ops = s_eth_desc.irq_valid ? &s_rp1_eth_gem_ops_irq
                                   : &s_rp1_eth_gem_ops_poll;
    cfg.ops_ctx = s_mmio_va;

    struct cadence_gem_dev *gdev = NULL;
    int rc = cadence_gem_probe(&cfg, &gdev);
    if (rc != 0) {
        log_warn("[rp1-eth] cadence_gem_probe failed rc=%d\n", rc);
        return rc;
    }

    s_gem_dev = gdev;
    pdev->dev.driver_data = gdev;
    rc = devm_add_action_or_reset(&pdev->dev, rp1_eth_devres_release, pdev);
    if (rc != 0)
        return rc;
    (void)devm_quarantine_retain_action(&pdev->dev, rp1_eth_devres_release, pdev);

    log_info("[rp1-eth] eth0 ready @ 0x%lx (dma=[0x%lx,0x%lx), irq=%s)\n",
             (unsigned long)s_mmio_pa,
             (unsigned long)s_dma_min_pa,
             (unsigned long)s_dma_limit_pa,
             s_eth_desc.irq_valid ? "msix-capable" : "poll");
    return 0;
}

static void rp1_eth_platform_remove(struct platform_device *pdev)
{
    rp1_eth_devres_release(pdev);
}

static const char *const s_rp1_eth_compat[] = {
    "os01,rp1-eth",
    NULL,
};

static void rp1_eth_platform_shutdown(struct platform_device *pdev)
{
    (void)pdev;
    if (!s_gem_dev)
        return;
    struct net_device *ndev = cadence_gem_net_device(s_gem_dev);
    if (ndev && ndev->ops && ndev->ops->stop)
        (void)ndev->ops->stop(ndev);
}

static struct platform_driver s_rp1_eth_driver = {
    .driver = {
        .name = "rp1-eth",
    },
    .compat_table = s_rp1_eth_compat,
    .probe        = rp1_eth_platform_probe,
    .remove       = rp1_eth_platform_remove,
    .shutdown     = rp1_eth_platform_shutdown,
};

static int rp1_eth_init(void)
{
    if (!s_prepared)
        return 0;

    int drv_rc = platform_driver_register(&s_rp1_eth_driver);
    if (drv_rc != 0 && drv_rc != -EEXIST) {
        log_warn("[rp1-eth] platform_driver_register failed (%d)\n", drv_rc);
        return 0;
    }

    memset(&s_rp1_eth_pdev, 0, sizeof(s_rp1_eth_pdev));
    device_init(&s_rp1_eth_pdev.dev, "rp1-eth-0", NULL);
    strncpy(s_rp1_eth_pdev.compatible, "os01,rp1-eth",
            sizeof(s_rp1_eth_pdev.compatible) - 1);
    struct resource r_mem = resource_mmio(s_mmio_pa, s_mmio_size, 0, "regs");
    (void)device_add_resource(&s_rp1_eth_pdev.dev, &r_mem);

    int reg_rc = platform_device_register(&s_rp1_eth_pdev);
    if (reg_rc != 0) {
        log_warn("[rp1-eth] platform_device_register failed (%d)\n", reg_rc);
        return 0;
    }

    int bind_rc = bus_bind_device(&s_rp1_eth_pdev.dev);
    if (bind_rc == DEVICE_UNSAFE)
        return DEVICE_UNSAFE;
    if (bind_rc != 0)
        log_warn("[rp1-eth] device bind failed (%d), continuing boot\n", bind_rc);

    return 0;
}

#ifdef OS01_HOST_TEST
void rp1_eth__test_reset(void)
{
    s_prepared = false;
    s_mmio_pa = 0ULL;
    s_mmio_size = 0ULL;
    s_mmio_va = NULL;
    s_io_bank1_va = NULL;
    s_sys_rio1_va = NULL;
    s_pads_bank1_va = NULL;
    s_dma_min_pa = 0ULL;
    s_dma_limit_pa = 0ULL;
    memset(&s_rp1_res, 0, sizeof(s_rp1_res));
    memset(&s_eth_desc, 0, sizeof(s_eth_desc));
    memset(&s_rp1_eth_pdev, 0, sizeof(s_rp1_eth_pdev));
    s_rp1_eth_driver.driver.bus = NULL;
    s_rp1_eth_driver.driver.probe = NULL;
    s_rp1_eth_driver.driver.remove = NULL;
    s_rp1_eth_driver.driver.bus_priv = NULL;
    s_gem_dev = NULL;
    s_irq_saved_flags = 0;
    s_irq_flags_held = false;
}

bool rp1_eth__test_is_prepared(void)
{
    return s_prepared;
}

int rp1_eth__test_init(void)
{
    return rp1_eth_init();
}

int rp1_eth__test_remove(void)
{
    rp1_eth_platform_remove(&s_rp1_eth_pdev);
    return (s_gem_dev == NULL) ? 0 : -EIO;
}
#else
static int rp1_eth_register(void)
{
    static const char *const req[] = { "device-boot" };
    return register_subsys_deps("rp1-eth", rp1_eth_init,
                                SUBSYS_PHASE_STORAGE, SUBSYS_FLAG_OPTIONAL,
                                req, 1);
}
SUBSYS_INITCALL(rp1_eth_register);
#endif

#endif /* OS01_HAS_NET */
