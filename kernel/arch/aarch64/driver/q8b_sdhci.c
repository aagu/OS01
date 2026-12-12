/* kernel/arch/aarch64/driver/q8b_sdhci.c — Dragon Q8B SC8280XP SDCC2 platform driver */
#include <arch/aarch64/boot_direct_map.h>
#include <arch/aarch64/boot_ext.h>
#include <arch/aarch64/q8b_sdhci.h>
#include <arch/mmu.h>
#include <bus/platform/platform.h>
#include <device/boot.h>
#include <device/device.h>
#include <driver/sd_card.h>
#include <driver/sdhci.h>
#include <errno.h>
#include <log/log.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <subsys/subsys.h>

#if defined(__aarch64__) && !defined(OS01_HOST_TEST)
#include <arch/aarch64/reg.h>
#include <memory/pmm.h>
#endif

#define Q8B_SDHCI_PWRCTL_TIMEOUT_MS   20u
#define Q8B_SDHCI_RESET_TIMEOUT_MS   100u
#define Q8B_SDHCI_CLOCK_TIMEOUT_MS   100u
#define Q8B_SDHCI_POLL_STEP_US        10u

static struct sdhci_host s_q8b_sdhci_host;
static const struct q8b_sdhci_profile *s_q8b_active_profile;
static struct sd_card_dev *s_q8b_sd_dev;
static struct platform_device s_q8b_sdhci_pdev;

#ifdef OS01_HOST_TEST
static bool s_test_prepared_override = false;
static const struct q8b_sdhci_profile *s_test_prepared_profile = NULL;
static bool s_test_smmu_mapped = false;

void q8b_sdhci__test_set_prepared(const struct q8b_sdhci_profile *profile,
                                  bool smmu_mapped)
{
    s_test_prepared_override = true;
    s_test_prepared_profile = profile;
    s_test_smmu_mapped = smmu_mapped;
}

void q8b_sdhci__test_reset_state(void)
{
    s_test_prepared_override = false;
    s_test_prepared_profile = NULL;
    s_test_smmu_mapped = false;
    memset(&s_q8b_sdhci_host, 0, sizeof(s_q8b_sdhci_host));
    s_q8b_sd_dev = NULL;
    memset(&s_q8b_sdhci_pdev, 0, sizeof(s_q8b_sdhci_pdev));
}
#endif

/* ── MMIO & timer callbacks ───────────────────────────────────────────── */

static uint8_t q8b_sdhci_mmio_read8(void *ctx, uint32_t off)
{
    volatile uint8_t *base = (volatile uint8_t *)ctx;
    uint8_t val = 0u;
#if defined(__aarch64__) && !defined(OS01_HOST_TEST)
    __asm__ __volatile__("ldrb %w0, [%1]\n\tdsb ld"
                         : "=r"(val) : "r"((uintptr_t)base + off) : "memory");
#else
    val = *(const volatile uint8_t *)((uintptr_t)base + off);
#endif
    return val;
}

static uint16_t q8b_sdhci_mmio_read16(void *ctx, uint32_t off)
{
    volatile uint8_t *base = (volatile uint8_t *)ctx;
    uint16_t val = 0u;
#if defined(__aarch64__) && !defined(OS01_HOST_TEST)
    __asm__ __volatile__("ldrh %w0, [%1]\n\tdsb ld"
                         : "=r"(val) : "r"((uintptr_t)base + off) : "memory");
#else
    val = *(const volatile uint16_t *)((uintptr_t)base + off);
#endif
    return val;
}

static uint32_t q8b_sdhci_mmio_read32(void *ctx, uint32_t off)
{
    volatile uint8_t *base = (volatile uint8_t *)ctx;
    uint32_t val = 0u;
#if defined(__aarch64__) && !defined(OS01_HOST_TEST)
    __asm__ __volatile__("ldr %w0, [%1]\n\tdsb ld"
                         : "=r"(val) : "r"((uintptr_t)base + off) : "memory");
#else
    val = *(const volatile uint32_t *)((uintptr_t)base + off);
#endif
    return val;
}

static void q8b_sdhci_mmio_write8(void *ctx, uint32_t off, uint8_t val)
{
    volatile uint8_t *base = (volatile uint8_t *)ctx;
#if defined(__aarch64__) && !defined(OS01_HOST_TEST)
    __asm__ __volatile__("dsb st\n\tstrb %w0, [%1]\n\tdsb st"
                         :: "r"(val), "r"((uintptr_t)base + off) : "memory");
#else
    *(volatile uint8_t *)((uintptr_t)base + off) = val;
#endif
}

static void q8b_sdhci_mmio_write16(void *ctx, uint32_t off, uint16_t val)
{
    volatile uint8_t *base = (volatile uint8_t *)ctx;
#if defined(__aarch64__) && !defined(OS01_HOST_TEST)
    __asm__ __volatile__("dsb st\n\tstrh %w0, [%1]\n\tdsb st"
                         :: "r"(val), "r"((uintptr_t)base + off) : "memory");
#else
    *(volatile uint16_t *)((uintptr_t)base + off) = val;
#endif
}

static void q8b_sdhci_mmio_write32(void *ctx, uint32_t off, uint32_t val)
{
    volatile uint8_t *base = (volatile uint8_t *)ctx;
#if defined(__aarch64__) && !defined(OS01_HOST_TEST)
    __asm__ __volatile__("dsb st\n\tstr %w0, [%1]\n\tdsb st"
                         :: "r"(val), "r"((uintptr_t)base + off) : "memory");
#else
    *(volatile uint32_t *)((uintptr_t)base + off) = val;
#endif
}

static void q8b_sdhci_udelay(void *ctx, uint32_t us)
{
    (void)ctx;
    if (us == 0u)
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

static uint64_t q8b_sdhci_now_ms(void *ctx)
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

static int q8b_sdhci_alloc_dma_page(void *ctx, void **virt_out, uint64_t *phys_out)
{
    (void)ctx;
    if (!virt_out || !phys_out)
        return -EINVAL;
#if defined(__aarch64__) && !defined(OS01_HOST_TEST)
    if (!s_q8b_active_profile ||
        s_q8b_active_profile->dma_min_pa >= s_q8b_active_profile->dma_limit_pa)
        return -EINVAL;
    uint64_t pa = alloc_4k_page_in_range(s_q8b_active_profile->dma_min_pa,
                                         s_q8b_active_profile->dma_limit_pa);
    if (pa == 0ULL)
        return -ENOMEM;
    void *va = (void *)(uintptr_t)(ARCH_PAGE_OFFSET + pa);
    memset(va, 0, SDHCI_ADMA2_PAGE_SIZE);
    *virt_out = va;
    *phys_out = pa;
    return 0;
#else
    return -ENOTSUP;
#endif
}

static void q8b_sdhci_free_dma_page(void *ctx, void *virt, uint64_t phys)
{
    (void)ctx;
    (void)virt;
#if defined(__aarch64__) && !defined(OS01_HOST_TEST)
    if (phys != 0ULL)
        free_4k_page(phys);
#else
    (void)phys;
#endif
}

static int q8b_sdhci_smmu_mmio_read32(void *ctx, uint32_t offset, uint32_t *out)
{
    volatile uint8_t *smmu = (volatile uint8_t *)ctx;
    if (!smmu || !out)
        return -EINVAL;
    *out = q8b_sdhci_mmio_read32((void *)(uintptr_t)smmu, offset);
    return 0;
}

static const struct sdhci_host_ops s_q8b_sdhci_mmio_ops = {
    .read8  = q8b_sdhci_mmio_read8,
    .read16 = q8b_sdhci_mmio_read16,
    .read32 = q8b_sdhci_mmio_read32,
    .write8  = q8b_sdhci_mmio_write8,
    .write16 = q8b_sdhci_mmio_write16,
    .write32 = q8b_sdhci_mmio_write32,
    .udelay = q8b_sdhci_udelay,
    .now_ms = q8b_sdhci_now_ms,
    .alloc_dma_page = q8b_sdhci_alloc_dma_page,
    .free_dma_page  = q8b_sdhci_free_dma_page,
};

/* ── Qualcomm sdhci-msm-v5 vendor ops ─────────────────────────────────── */

static bool q8b_timed_out(struct sdhci_host *host, uint64_t start_ms,
                          uint32_t timeout_ms, uint32_t *iters)
{
    if (host->ops->now_ms) {
        uint64_t now = host->ops->now_ms(host->io_ctx);
        if (now >= start_ms && (now - start_ms) >= (uint64_t)timeout_ms)
            return true;
    }
    (*iters)++;
    if (*iters > (timeout_ms * 100u + 1000u))
        return true;
    return false;
}

int q8b_sdhci_service_pwrctl(struct sdhci_host *host)
{
    if (!host || !host->ops || !host->ops->read32 || !host->ops->write32)
        return -EINVAL;

    uint32_t st = host->ops->read32(host->io_ctx, Q8B_SDHCI_CORE_PWRCTL_STATUS)
                  & Q8B_SDHCI_PWRCTL_REQ_MASK;
    if (st == 0u)
        return 0; /* Idempotent no-op when no state transition is pending */

    host->ops->write32(host->io_ctx, Q8B_SDHCI_CORE_PWRCTL_CLEAR, st);

    uint64_t start = host->ops->now_ms ? host->ops->now_ms(host->io_ctx) : 0ULL;
    uint32_t iters = 0u;
    while ((host->ops->read32(host->io_ctx, Q8B_SDHCI_CORE_PWRCTL_STATUS) & st) != 0u) {
        if (q8b_timed_out(host, start, Q8B_SDHCI_PWRCTL_TIMEOUT_MS, &iters))
            return -ETIMEDOUT;
        if (host->ops->udelay)
            host->ops->udelay(host->io_ctx, Q8B_SDHCI_POLL_STEP_US);
    }

    uint32_t ack = 0u;
    if ((st & (Q8B_SDHCI_PWRCTL_REQ_BUS_OFF | Q8B_SDHCI_PWRCTL_REQ_BUS_ON)) != 0u)
        ack |= Q8B_SDHCI_PWRCTL_BUS_SUCCESS;
    if ((st & (Q8B_SDHCI_PWRCTL_REQ_IO_LOW | Q8B_SDHCI_PWRCTL_REQ_IO_HIGH)) != 0u)
        ack |= Q8B_SDHCI_PWRCTL_IO_SUCCESS;

    if (ack != 0u)
        host->ops->write32(host->io_ctx, Q8B_SDHCI_CORE_PWRCTL_CTL, ack);

    return 0;
}

static int q8b_sdhci_vendor_reset(struct sdhci_host *host, uint8_t mask)
{
    if (!host || !host->ops || !host->ops->read8 || !host->ops->write8)
        return -EINVAL;

    /* Keep PWRCTL IRQ masked (polling only) */
    host->ops->write32(host->io_ctx, Q8B_SDHCI_CORE_PWRCTL_MASK, 0u);
    host->ops->write8(host->io_ctx, SDHCI_SOFTWARE_RESET, mask);

    uint64_t start = host->ops->now_ms ? host->ops->now_ms(host->io_ctx) : 0ULL;
    uint32_t iters = 0u;
    while ((host->ops->read8(host->io_ctx, SDHCI_SOFTWARE_RESET) & mask) != 0u) {
        int prc = q8b_sdhci_service_pwrctl(host);
        if (prc != 0)
            return prc;
        if (q8b_timed_out(host, start, Q8B_SDHCI_RESET_TIMEOUT_MS, &iters))
            return -ETIMEDOUT;
        if (host->ops->udelay)
            host->ops->udelay(host->io_ctx, Q8B_SDHCI_POLL_STEP_US);
    }

    return q8b_sdhci_service_pwrctl(host);
}

static int q8b_sdhci_vendor_set_power(struct sdhci_host *host, bool on, uint32_t voltage_mv)
{
    if (!host || !host->ops || !host->ops->write8)
        return -EINVAL;

    if (!on) {
        host->ops->write8(host->io_ctx, SDHCI_POWER_CONTROL, 0u);
        return q8b_sdhci_service_pwrctl(host);
    }

    uint8_t pwr;
    if (voltage_mv <= 1800u)
        pwr = SDHCI_POWER_180;
    else if (voltage_mv <= 3000u)
        pwr = SDHCI_POWER_300;
    else
        pwr = SDHCI_POWER_330;

    host->ops->write8(host->io_ctx, SDHCI_POWER_CONTROL, (uint8_t)(pwr | SDHCI_POWER_ON));
    int rc = q8b_sdhci_service_pwrctl(host);
    if (rc != 0)
        return rc;
    if (host->ops->udelay)
        host->ops->udelay(host->io_ctx, 1000u);
    return 0;
}

static int q8b_sdhci_vendor_set_clock(struct sdhci_host *host, uint32_t freq_hz)
{
    if (!host || !host->ops || !host->ops->read16 || !host->ops->write16)
        return -EINVAL;

    uint16_t clk = host->ops->read16(host->io_ctx, SDHCI_CLOCK_CONTROL);
    clk &= (uint16_t)~(SDHCI_CLOCK_CARD_EN | SDHCI_CLOCK_INT_EN);
    host->ops->write16(host->io_ctx, SDHCI_CLOCK_CONTROL, clk);

    if (freq_hz == 0u)
        return 0;

    uint32_t base_mhz = (host->caps_lo >> SDHCI_CAP_BASE_CLK_SHIFT) & SDHCI_CAP_BASE_CLK_MASK;
    uint16_t val = SDHCI_CLOCK_INT_EN;

    if (base_mhz != 0u) {
        uint32_t base_hz = base_mhz * 1000000u;
        host->base_clock_hz = base_hz;
        uint32_t div = 0u;
        if (base_hz > freq_hz) {
            div = (base_hz + (2u * freq_hz) - 1u) / (2u * freq_hz);
            if (div == 0u)
                div = 1u;
            if (div > 0x3FFu)
                div = 0x3FFu;
        }
        val = (uint16_t)(((div & SDHCI_DIV_MASK) << SDHCI_DIV_SHIFT) |
                         (((div & SDHCI_DIV_HI_MASK) >> 8) << SDHCI_DIV_HI_SHIFT) |
                         SDHCI_CLOCK_INT_EN);
    }

    host->ops->write16(host->io_ctx, SDHCI_CLOCK_CONTROL, val);

    uint64_t start = host->ops->now_ms ? host->ops->now_ms(host->io_ctx) : 0ULL;
    uint32_t iters = 0u;
    while ((host->ops->read16(host->io_ctx, SDHCI_CLOCK_CONTROL) & SDHCI_CLOCK_INT_STABLE) == 0u) {
        if (q8b_timed_out(host, start, Q8B_SDHCI_CLOCK_TIMEOUT_MS, &iters))
            return -ETIMEDOUT;
        if (host->ops->udelay)
            host->ops->udelay(host->io_ctx, Q8B_SDHCI_POLL_STEP_US);
    }

    val |= SDHCI_CLOCK_CARD_EN;
    host->ops->write16(host->io_ctx, SDHCI_CLOCK_CONTROL, val);
    return 0;
}

static int q8b_sdhci_vendor_prepare_1v8_takeover(struct sdhci_host *host)
{
    if (!host || !host->ops || !host->ops->read16 || !host->ops->write16 ||
        !host->ops->read32 || !host->ops->write32)
        return -EINVAL;

    /* Preserve 1.8V signaling enable and force safe SDR12 UHS mode (no DLL tuning) */
    uint16_t hc2 = host->ops->read16(host->io_ctx, SDHCI_HOST_CONTROL2);
    hc2 = (uint16_t)((hc2 & ~SDHCI_CTRL2_UHS_MASK) |
                     SDHCI_CTRL2_UHS_SDR12 |
                     SDHCI_CTRL2_1V8_SIG);
    host->ops->write16(host->io_ctx, SDHCI_HOST_CONTROL2, hc2);

    /* Preserve 1.8V IO pad switch, disable HC_SELECT_IN_EN & clock power-save */
    uint32_t vspec = host->ops->read32(host->io_ctx, Q8B_SDHCI_CORE_VENDOR_SPEC);
    vspec |= (Q8B_SDHCI_IO_PAD_PWR_SWITCH_EN | Q8B_SDHCI_IO_PAD_PWR_SWITCH);
    vspec &= ~(Q8B_SDHCI_HC_SELECT_IN_EN | Q8B_SDHCI_CORE_CLK_PWRSAVE);
    host->ops->write32(host->io_ctx, Q8B_SDHCI_CORE_VENDOR_SPEC, vspec);

    /* Disable DLL & CDR so SDR12 operates cleanly without CMD19 tuning */
    uint32_t dll = host->ops->read32(host->io_ctx, Q8B_SDHCI_CORE_DLL_CONFIG);
    dll &= ~(Q8B_SDHCI_CORE_DLL_EN | Q8B_SDHCI_CORE_CDR_EN);
    host->ops->write32(host->io_ctx, Q8B_SDHCI_CORE_DLL_CONFIG, dll);

    /* Keep PWRCTL IRQ masked and service any pending transition */
    host->ops->write32(host->io_ctx, Q8B_SDHCI_CORE_PWRCTL_MASK, 0u);
    return q8b_sdhci_service_pwrctl(host);
}

static const struct sdhci_vendor_ops s_q8b_sdhci_vendor_ops = {
    .reset                 = q8b_sdhci_vendor_reset,
    .set_power             = q8b_sdhci_vendor_set_power,
    .set_clock             = q8b_sdhci_vendor_set_clock,
    .prepare_1v8_takeover  = q8b_sdhci_vendor_prepare_1v8_takeover,
};

const struct sdhci_vendor_ops *q8b_sdhci_vendor_ops(void)
{
    return &s_q8b_sdhci_vendor_ops;
}

/* ── Attach & platform driver lifecycle ───────────────────────────────── */

int q8b_sdhci_try_enable_adma2(const struct q8b_sdhci_profile *profile,
                               struct sdhci_host *host,
                               bool smmu_mapped,
                               const struct q8b_smmu_io *smmu_io)
{
    if (!profile || !host)
        return -EINVAL;
    if (!profile->dma_qualified)
        return -ENOTSUP;
    if (!smmu_mapped || !smmu_io || !smmu_io->read32) {
        log_info("[q8b-sdhci] Apps SMMU unavailable, keeping PIO mode\n");
        return -ENODEV;
    }
    if (profile->dma_min_pa >= profile->dma_limit_pa)
        return -EINVAL;

    int rc = q8b_smmu_validate_stream(smmu_io,
                                      profile->smmu_size,
                                      profile->smmu_max_readable_smrg,
                                      profile->smmu_sid,
                                      profile->smmu_sid_mask);
    if (rc != 0) {
        log_warn("[q8b-sdhci] Apps SMMU stream 0x%x rejected (rc=%d), keeping PIO mode\n",
                 (unsigned)profile->smmu_sid, rc);
        return rc;
    }

    rc = sdhci_adma2_init(host);
    if (rc != 0) {
        log_warn("[q8b-sdhci] ADMA2 init failed (rc=%d), keeping PIO mode\n", rc);
        return rc;
    }

    log_info("[q8b-sdhci] ADMA2 64-bit DMA enabled (sid=0x%x, pages=%u)\n",
             (unsigned)profile->smmu_sid, (unsigned)host->adma_page_count);
    return 0;
}

static int q8b_sdhci_attach_core(const struct q8b_sdhci_profile *profile,
                                 const struct sdhci_host_ops *ops,
                                 void *io_ctx,
                                 struct sd_card_dev **dev_out,
                                 block_device_t **bdev_out)
{
    if (!profile || profile->profile_id == 0u || profile->mmio_size < 0x1000ULL ||
        !ops || !io_ctx) {
        return -EINVAL;
    }

    uint16_t hc2 = ops->read16(io_ctx, SDHCI_HOST_CONTROL2);
    uint8_t pwr = ops->read8(io_ctx, SDHCI_POWER_CONTROL);
    uint32_t vspec = ops->read32(io_ctx, Q8B_SDHCI_CORE_VENDOR_SPEC);
    bool takeover_1v8 = (hc2 & SDHCI_CTRL2_1V8_SIG) != 0u;
    (void)pwr;
    (void)vspec;

    log_info("[q8b-sdhci] takeover @ %lx (hc2=0x%04x pwr=0x%02x vspec=0x%08x mode=%s)\n",
             (unsigned long)profile->mmio_base, (unsigned)hc2, (unsigned)pwr,
             (unsigned)vspec, takeover_1v8 ? "1.8V-UHS" : "3.3V-cold");

    memset(&s_q8b_sdhci_host, 0, sizeof(s_q8b_sdhci_host));
    s_q8b_sdhci_host.ops = ops;
    s_q8b_sdhci_host.vendor_ops = &s_q8b_sdhci_vendor_ops;
    s_q8b_sdhci_host.io_ctx = io_ctx;
    s_q8b_sdhci_host.quirks = SDHCI_QUIRK_BROKEN_CARD_DETECTION;
    s_q8b_sdhci_host.takeover_1v8 = takeover_1v8;
    s_q8b_active_profile = profile;
    s_q8b_sdhci_host.use_adma2 = false; /* Identify card in PIO first */

    struct sd_card_config cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.boot_source_id = BOOT_Q8B_SDHCI_SOURCE_BASE + profile->profile_id;
    cfg.work_clock_hz = profile->default_clock_hz ? profile->default_clock_hz
                                                  : SD_CARD_DEFAULT_WORK_HZ;
    cfg.takeover_1v8 = takeover_1v8;

    struct sd_card_dev *dev = NULL;
    block_device_t *bdev = NULL;
    int rc = sd_card_attach(&s_q8b_sdhci_host, &cfg, &dev, &bdev);
    if (rc != 0) {
        log_warn("[q8b-sdhci] sd_card_attach failed (%d)\n", rc);
        return rc;
    }

    s_q8b_sd_dev = dev;
    if (dev_out)
        *dev_out = dev;
    if (bdev_out)
        *bdev_out = bdev;

    log_info("[q8b-sdhci] attached %s (%lu sectors, %s, source_id=0x%x, mode=PIO)\n",
             bdev ? bdev->name : "mmc?",
             (unsigned long)sd_card_sector_count(dev),
             sd_card_is_4bit(dev) ? "4-bit" : "1-bit",
             (unsigned)cfg.boot_source_id);
    return 0;
}

int q8b_sdhci_attach(const struct q8b_sdhci_profile *profile)
{
    if (!profile || profile->profile_id == 0u || profile->mmio_size < 0x1000ULL)
        return -EINVAL;
    volatile uint8_t *mmio =
        (volatile uint8_t *)(uintptr_t)(ARCH_PAGE_OFFSET + profile->mmio_base);
    int rc = q8b_sdhci_attach_core(profile, &s_q8b_sdhci_mmio_ops,
                                   (void *)(uintptr_t)mmio, NULL, NULL);
    if (rc != 0)
        return rc;

    bool smmu_mapped =
#ifdef OS01_HOST_TEST
        s_test_prepared_override ? s_test_smmu_mapped
                                 : aarch64_q8b_sdhci_smmu_mapped();
#else
        aarch64_q8b_sdhci_smmu_mapped();
#endif
    if (profile->dma_qualified && smmu_mapped && profile->smmu_size > 0ULL) {
        volatile uint8_t *smmu_mmio =
            (volatile uint8_t *)(uintptr_t)(ARCH_PAGE_OFFSET + profile->smmu_base);
        struct q8b_smmu_io smmu_io = {
            .ctx = (void *)(uintptr_t)smmu_mmio,
            .read32 = q8b_sdhci_smmu_mmio_read32,
        };
        (void)q8b_sdhci_try_enable_adma2(profile, &s_q8b_sdhci_host,
                                         smmu_mapped, &smmu_io);
    }
    return 0;
}

#ifdef OS01_HOST_TEST
int q8b_sdhci__test_attach_with_ops(const struct q8b_sdhci_profile *profile,
                                    const struct sdhci_host_ops *ops,
                                    void *io_ctx,
                                    struct sd_card_dev **dev_out,
                                    block_device_t **bdev_out)
{
    return q8b_sdhci_attach_core(profile, ops, io_ctx, dev_out, bdev_out);
}
#endif

static int q8b_sdhci_platform_probe(struct platform_device *pdev)
{
    if (!pdev || !pdev->dev.driver_data)
        return -EINVAL;
    const struct q8b_sdhci_profile *profile =
        (const struct q8b_sdhci_profile *)pdev->dev.driver_data;
    return q8b_sdhci_attach(profile);
}

static void q8b_sdhci_platform_shutdown(struct platform_device *pdev)
{
    (void)pdev;
    if (s_q8b_sd_dev) {
        sd_card_shutdown(s_q8b_sd_dev);
        s_q8b_sd_dev = NULL;
    }
    sdhci_adma2_fini(&s_q8b_sdhci_host);
}

static const char *const s_q8b_sdhci_compat[] = {
    "os01,q8b-sdhci",
    NULL,
};

static struct platform_driver s_q8b_sdhci_pdrv = {
    .driver = {
        .name = "q8b-sdhci",
    },
    .compat_table = s_q8b_sdhci_compat,
    .probe        = q8b_sdhci_platform_probe,
    .shutdown     = q8b_sdhci_platform_shutdown,
};

static int q8b_sdhci_init(void)
{
    const struct q8b_sdhci_profile *profile =
#ifdef OS01_HOST_TEST
        s_test_prepared_override ? s_test_prepared_profile
                                 : aarch64_q8b_sdhci_prepared_profile();
#else
        aarch64_q8b_sdhci_prepared_profile();
#endif
    if (!profile) {
        log_info("[q8b-sdhci] no Q8B SDHCI host configured\n");
        return 0;
    }

    int drv_rc = platform_driver_register(&s_q8b_sdhci_pdrv);
    if (drv_rc != 0 && drv_rc != -EEXIST)
        return drv_rc;

    memset(&s_q8b_sdhci_pdev, 0, sizeof(s_q8b_sdhci_pdev));
    device_init(&s_q8b_sdhci_pdev.dev, "q8b-sdhci-0", NULL);
    strncpy(s_q8b_sdhci_pdev.compatible, "os01,q8b-sdhci",
            sizeof(s_q8b_sdhci_pdev.compatible) - 1);
    s_q8b_sdhci_pdev.dev.driver_data = (void *)profile;

    struct resource r_mem = resource_mmio(profile->mmio_base, profile->mmio_size, 0, "regs");
    (void)device_add_resource(&s_q8b_sdhci_pdev.dev, &r_mem);

    int reg_rc = platform_device_register(&s_q8b_sdhci_pdev);
    if (reg_rc != 0) {
        log_warn("[q8b-sdhci] platform_device_register failed (%d)\n", reg_rc);
        return 0;
    }

    int bind_rc = bus_bind_device(&s_q8b_sdhci_pdev.dev);
    if (bind_rc == DEVICE_UNSAFE)
        return DEVICE_UNSAFE;
    if (bind_rc != 0)
        log_warn("[q8b-sdhci] device bind failed (%d), continuing boot\n", bind_rc);

    return 0;
}

static const char *const q8b_sdhci_requires[] = { "device-boot" };

static int q8b_sdhci_register(void)
{
    return register_subsys_deps("q8b-sdhci", q8b_sdhci_init,
                                SUBSYS_PHASE_STORAGE, SUBSYS_FLAG_OPTIONAL,
                                q8b_sdhci_requires, 1);
}

#ifdef OS01_HOST_TEST
int q8b_sdhci__test_register(void)
{
    return q8b_sdhci_register();
}
#else
SUBSYS_INITCALL(q8b_sdhci_register);
#endif
