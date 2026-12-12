/* kernel/driver/sdhci.c — Architecture-neutral SDHCI v3.0 host controller core */
#include <driver/sdhci.h>
#include <arch/barrier.h>
#include <arch/cache.h>
#include <errno.h>
#include <log/log.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define SDHCI_RESET_TIMEOUT_MS     100u
#define SDHCI_CLOCK_TIMEOUT_MS     100u
#define SDHCI_INHIBIT_TIMEOUT_MS   500u
#define SDHCI_CMD_TIMEOUT_MS       1000u
#define SDHCI_DATA_TIMEOUT_MS      2500u
#define SDHCI_BUSY_TIMEOUT_MS      2500u
#define SDHCI_POLL_STEP_US         10u

static inline uint8_t sdhci_r8(struct sdhci_host *h, uint32_t off)
{
    return h->ops->read8(h->io_ctx, off);
}

static inline uint16_t sdhci_r16(struct sdhci_host *h, uint32_t off)
{
    return h->ops->read16(h->io_ctx, off);
}

static inline uint32_t sdhci_r32(struct sdhci_host *h, uint32_t off)
{
    return h->ops->read32(h->io_ctx, off);
}

static inline void sdhci_w8(struct sdhci_host *h, uint32_t off, uint8_t val)
{
    h->ops->write8(h->io_ctx, off, val);
}

static inline void sdhci_w16(struct sdhci_host *h, uint32_t off, uint16_t val)
{
    h->ops->write16(h->io_ctx, off, val);
}

static inline void sdhci_w32(struct sdhci_host *h, uint32_t off, uint32_t val)
{
    h->ops->write32(h->io_ctx, off, val);
}

static inline void sdhci_delay_us(struct sdhci_host *h, uint32_t us)
{
    if (h->ops->udelay)
        h->ops->udelay(h->io_ctx, us);
}

static inline void sdhci_wait_step(struct sdhci_host *h, uint32_t iters)
{
    if (iters >= 4u && h->ops->yield) {
        h->ops->yield(h->io_ctx);
        return;
    }
    sdhci_delay_us(h, SDHCI_POLL_STEP_US);
}

static inline uint64_t sdhci_now(struct sdhci_host *h)
{
    return h->ops->now_ms ? h->ops->now_ms(h->io_ctx) : 0u;
}

static bool sdhci_timed_out(struct sdhci_host *h, uint64_t start_ms,
                            uint32_t timeout_ms, uint32_t *iters)
{
    if (h->ops->now_ms) {
        uint64_t now = h->ops->now_ms(h->io_ctx);
        if (now >= start_ms && (now - start_ms) >= (uint64_t)timeout_ms)
            return true;
    }
    (*iters)++;
    /* Safety bound if now_ms is stubbed or stalled */
    if (*iters > (timeout_ms * 100u + 1000u))
        return true;
    return false;
}

int sdhci_reset(struct sdhci_host *host, uint8_t mask)
{
    if (!host || !host->ops || !host->ops->read8 || !host->ops->write8)
        return -EINVAL;
    if (mask == 0u)
        return 0;

    if (host->vendor_ops && host->vendor_ops->reset)
        return host->vendor_ops->reset(host, mask);

    sdhci_w8(host, SDHCI_SOFTWARE_RESET, mask);

    uint64_t start = sdhci_now(host);
    uint32_t iters = 0;
    while ((sdhci_r8(host, SDHCI_SOFTWARE_RESET) & mask) != 0u) {
        if (sdhci_timed_out(host, start, SDHCI_RESET_TIMEOUT_MS, &iters))
            return -ETIMEDOUT;
        sdhci_delay_us(host, SDHCI_POLL_STEP_US);
    }
    return 0;
}

int sdhci_set_power(struct sdhci_host *host, bool on, uint32_t voltage_mv)
{
    if (!host || !host->ops || !host->ops->write8)
        return -EINVAL;

    if (host->vendor_ops && host->vendor_ops->set_power)
        return host->vendor_ops->set_power(host, on, voltage_mv);

    if (!on) {
        sdhci_w8(host, SDHCI_POWER_CONTROL, 0u);
        return 0;
    }

    uint8_t pwr;
    if (voltage_mv <= 1800u)
        pwr = SDHCI_POWER_180;
    else if (voltage_mv <= 3000u)
        pwr = SDHCI_POWER_300;
    else
        pwr = SDHCI_POWER_330;

    sdhci_w8(host, SDHCI_POWER_CONTROL, (uint8_t)(pwr | SDHCI_POWER_ON));
    sdhci_delay_us(host, 1000u);
    return 0;
}

int sdhci_set_clock(struct sdhci_host *host, uint32_t freq_hz)
{
    if (!host || !host->ops || !host->ops->read16 || !host->ops->write16)
        return -EINVAL;

    if (host->vendor_ops && host->vendor_ops->set_clock) {
        int rc = host->vendor_ops->set_clock(host, freq_hz);
        if (rc == 0)
            host->clock_hz = freq_hz;
        return rc;
    }

    /* Turn off SD clock first */
    uint16_t clk = sdhci_r16(host, SDHCI_CLOCK_CONTROL);
    clk &= (uint16_t)~(SDHCI_CLOCK_CARD_EN | SDHCI_CLOCK_INT_EN);
    sdhci_w16(host, SDHCI_CLOCK_CONTROL, clk);

    if (freq_hz == 0u) {
        host->clock_hz = 0u;
        return 0;
    }

    /* Fail-closed when CAPABILITIES[15:8] base clock is 0 (e.g. Qualcomm MSM)
     * and no vendor_ops->set_clock override is installed. */
    uint32_t base_mhz = (host->caps_lo >> SDHCI_CAP_BASE_CLK_SHIFT) & SDHCI_CAP_BASE_CLK_MASK;
    if (base_mhz == 0u)
        return -ENOTSUP;

    uint32_t base_hz = base_mhz * 1000000u;
    host->base_clock_hz = base_hz;

    /* SDHCI v3.0 10-bit divided clock mode: freq = base / (2 * div) */
    uint32_t div = 0u;
    if (base_hz > freq_hz) {
        div = (base_hz + (2u * freq_hz) - 1u) / (2u * freq_hz);
        if (div == 0u)
            div = 1u;
        if (div > 0x3FFu)
            div = 0x3FFu;
    }

    uint16_t val = (uint16_t)(((div & SDHCI_DIV_MASK) << SDHCI_DIV_SHIFT) |
                              (((div & SDHCI_DIV_HI_MASK) >> 8) << SDHCI_DIV_HI_SHIFT) |
                              SDHCI_CLOCK_INT_EN);
    sdhci_w16(host, SDHCI_CLOCK_CONTROL, val);

    uint64_t start = sdhci_now(host);
    uint32_t iters = 0;
    while ((sdhci_r16(host, SDHCI_CLOCK_CONTROL) & SDHCI_CLOCK_INT_STABLE) == 0u) {
        if (sdhci_timed_out(host, start, SDHCI_CLOCK_TIMEOUT_MS, &iters))
            return -ETIMEDOUT;
        sdhci_delay_us(host, SDHCI_POLL_STEP_US);
    }

    val |= SDHCI_CLOCK_CARD_EN;
    sdhci_w16(host, SDHCI_CLOCK_CONTROL, val);
    host->clock_hz = (div == 0u) ? base_hz : (base_hz / (2u * div));
    return 0;
}

int sdhci_set_bus_width(struct sdhci_host *host, uint8_t width)
{
    if (!host || !host->ops || !host->ops->read8 || !host->ops->write8)
        return -EINVAL;
    if (width != 1u && width != 4u)
        return -EINVAL;

    uint8_t ctrl = sdhci_r8(host, SDHCI_HOST_CONTROL);
    if (width == 4u)
        ctrl |= SDHCI_CTRL_4BITBUS;
    else
        ctrl &= (uint8_t)~SDHCI_CTRL_4BITBUS;
    sdhci_w8(host, SDHCI_HOST_CONTROL, ctrl);
    return 0;
}

int sdhci_set_high_speed(struct sdhci_host *host, bool enable)
{
    if (!host || !host->ops || !host->ops->read8 || !host->ops->write8)
        return -EINVAL;

    uint8_t ctrl = sdhci_r8(host, SDHCI_HOST_CONTROL);
    if (enable)
        ctrl |= SDHCI_CTRL_HISPD;
    else
        ctrl &= (uint8_t)~SDHCI_CTRL_HISPD;
    sdhci_w8(host, SDHCI_HOST_CONTROL, ctrl);
    host->high_speed = enable;
    return 0;
}

bool sdhci_card_present(struct sdhci_host *host)
{
    if (!host || !host->ops || !host->ops->read32)
        return false;
    if ((host->quirks & SDHCI_QUIRK_BROKEN_CARD_DETECTION) != 0u)
        return true;
    return (sdhci_r32(host, SDHCI_PRESENT_STATE) & SDHCI_CARD_PRESENT) != 0u;
}

void sdhci_disable_irqs(struct sdhci_host *host)
{
    if (!host || !host->ops || !host->ops->write32)
        return;
    sdhci_w32(host, SDHCI_SIGNAL_ENABLE, 0u);
    sdhci_w32(host, SDHCI_INT_ENABLE, 0u);
    sdhci_w32(host, SDHCI_INT_STATUS, 0xFFFFFFFFu);
}

int sdhci_init(struct sdhci_host *host)
{
    if (!host || !host->ops ||
        !host->ops->read8 || !host->ops->read16 || !host->ops->read32 ||
        !host->ops->write8 || !host->ops->write16 || !host->ops->write32)
        return -EINVAL;

    host->host_version = sdhci_r16(host, SDHCI_HOST_VERSION);
    host->caps_lo = sdhci_r32(host, SDHCI_CAPABILITIES);
    host->caps_hi = sdhci_r32(host, SDHCI_CAPABILITIES_1);

    uint32_t base_mhz = (host->caps_lo >> SDHCI_CAP_BASE_CLK_SHIFT) & SDHCI_CAP_BASE_CLK_MASK;
    host->base_clock_hz = base_mhz * 1000000u;

    int rc;
    if (host->takeover_1v8) {
        if (host->vendor_ops && host->vendor_ops->prepare_1v8_takeover) {
            rc = host->vendor_ops->prepare_1v8_takeover(host);
            if (rc != 0)
                return rc;
        }
        /* Gentle takeover: do NOT issue RESET_ALL (which drops 1.8V signaling). */
        rc = sdhci_reset(host, (uint8_t)(SDHCI_RESET_CMD | SDHCI_RESET_DATA));
        if (rc != 0)
            return rc;
    } else {
        rc = sdhci_reset(host, SDHCI_RESET_ALL);
        if (rc != 0)
            return rc;
        rc = sdhci_set_power(host, true, 3300u);
        if (rc != 0)
            return rc;
        if (host->vendor_ops && host->vendor_ops->prepare_cold_takeover) {
            rc = host->vendor_ops->prepare_cold_takeover(host);
            if (rc != 0)
                return rc;
        }
    }

    /* Enable status bits for polling (keep IRQ signal disabled in polling mode) */
    uint32_t int_en = SDHCI_INT_RESPONSE | SDHCI_INT_DATA_END |
                      SDHCI_INT_DMA_END | SDHCI_INT_SPACE_AVAIL |
                      SDHCI_INT_DATA_AVAIL | SDHCI_INT_ALL_ERR_MASK;
    sdhci_w32(host, SDHCI_INT_ENABLE, int_en);
    sdhci_w32(host, SDHCI_SIGNAL_ENABLE, 0u);
    sdhci_w32(host, SDHCI_INT_STATUS, 0xFFFFFFFFu);

    /* Ensure 1-bit bus and clear high-speed bit during identification */
    uint8_t ctrl = sdhci_r8(host, SDHCI_HOST_CONTROL);
    ctrl &= (uint8_t)~(SDHCI_CTRL_4BITBUS | SDHCI_CTRL_HISPD);
    sdhci_w8(host, SDHCI_HOST_CONTROL, ctrl);

    host->high_speed = false;
    host->cmd_reset_pending = true;
    host->cmd_reset_always = false;
    host->initialized = true;
    return 0;
}

static int sdhci_recover_error(struct sdhci_host *host)
{
    (void)sdhci_reset(host, SDHCI_RESET_CMD);
    (void)sdhci_reset(host, SDHCI_RESET_DATA);
    sdhci_w32(host, SDHCI_INT_STATUS, 0xFFFFFFFFu);
    host->cmd_reset_pending = true;
    return 0;
}

static int sdhci_err_status_to_errno(uint32_t st)
{
    if ((st & (SDHCI_INT_TIMEOUT | SDHCI_INT_DATA_TIMEOUT)) != 0u)
        return -ETIMEDOUT;
    return -EIO;
}

static int sdhci_wait_inhibit_clear(struct sdhci_host *host, uint32_t mask)
{
    uint64_t start = sdhci_now(host);
    uint32_t iters = 0;
    while ((sdhci_r32(host, SDHCI_PRESENT_STATE) & mask) != 0u) {
        if (sdhci_timed_out(host, start, SDHCI_INHIBIT_TIMEOUT_MS, &iters))
            return -ETIMEDOUT;
        sdhci_wait_step(host, iters);
    }
    return 0;
}

static int sdhci_pio_transfer(struct sdhci_host *host, struct sdhci_data *data)
{
    bool is_read = (data->flags & SDHCI_DATA_READ) != 0u;
    uint32_t ready_int = is_read ? SDHCI_INT_DATA_AVAIL : SDHCI_INT_SPACE_AVAIL;
    uint32_t ready_ps = is_read ? SDHCI_DATA_AVAILABLE : SDHCI_SPACE_AVAILABLE;
    uint8_t *ptr = data->buf;

    for (uint32_t blk = 0; blk < data->block_count; blk++) {
        uint64_t start = sdhci_now(host);
        uint32_t iters = 0;
        for (;;) {
            uint32_t st = sdhci_r32(host, SDHCI_INT_STATUS);
            if ((st & SDHCI_INT_ALL_ERR_MASK) != 0u)
                return sdhci_err_status_to_errno(st);
            if ((st & ready_int) != 0u) {
                sdhci_w32(host, SDHCI_INT_STATUS, ready_int);
                break;
            }
            if ((sdhci_r32(host, SDHCI_PRESENT_STATE) & ready_ps) != 0u)
                break;
            if (sdhci_timed_out(host, start, SDHCI_DATA_TIMEOUT_MS, &iters))
                return -ETIMEDOUT;
            sdhci_delay_us(host, SDHCI_POLL_STEP_US);
        }

        uint32_t rem = data->block_size;
        while (rem >= 4u) {
            if (is_read) {
                uint32_t word = sdhci_r32(host, SDHCI_BUFFER_DATA_PORT);
                memcpy(ptr, &word, 4u);
            } else {
                uint32_t word = 0u;
                memcpy(&word, ptr, 4u);
                sdhci_w32(host, SDHCI_BUFFER_DATA_PORT, word);
            }
            ptr += 4u;
            rem -= 4u;
        }
        if (rem > 0u) {
            if (is_read) {
                uint32_t word = sdhci_r32(host, SDHCI_BUFFER_DATA_PORT);
                memcpy(ptr, &word, rem);
            } else {
                uint32_t word = 0u;
                memcpy(&word, ptr, rem);
                sdhci_w32(host, SDHCI_BUFFER_DATA_PORT, word);
            }
            ptr += rem;
        }
    }

    /* Wait for TRANSFER_COMPLETE */
    uint64_t start = sdhci_now(host);
    uint32_t iters = 0;
    for (;;) {
        uint32_t st = sdhci_r32(host, SDHCI_INT_STATUS);
        if ((st & SDHCI_INT_ALL_ERR_MASK) != 0u)
            return sdhci_err_status_to_errno(st);
        if ((st & SDHCI_INT_DATA_END) != 0u) {
            sdhci_w32(host, SDHCI_INT_STATUS, SDHCI_INT_DATA_END);
            return 0;
        }
        if (sdhci_timed_out(host, start, SDHCI_DATA_TIMEOUT_MS, &iters))
            return -ETIMEDOUT;
        sdhci_delay_us(host, SDHCI_POLL_STEP_US);
    }
}

int sdhci_adma2_init(struct sdhci_host *host)
{
    if (!host || !host->ops || !host->ops->alloc_dma_page || !host->ops->free_dma_page)
        return -EINVAL;
    if ((host->caps_lo & SDHCI_CAP_ADMA2) == 0u ||
        (host->caps_lo & SDHCI_CAP_64BIT_BUS) == 0u)
        return -ENOTSUP;

    if (host->use_adma2 && host->adma_desc_virt && host->adma_page_count > 0u)
        return 0;

    void *dv = NULL;
    uint64_t dp = 0ULL;
    int rc = host->ops->alloc_dma_page(host->io_ctx, &dv, &dp);
    if (rc != 0 || !dv)
        return (rc != 0) ? rc : -ENOMEM;

    host->adma_desc_virt = dv;
    host->adma_desc_phys = dp;
    host->adma_page_count = 0u;

    for (uint32_t i = 0; i < SDHCI_ADMA2_MAX_PAGES; i++) {
        void *pv = NULL;
        uint64_t pp = 0ULL;
        rc = host->ops->alloc_dma_page(host->io_ctx, &pv, &pp);
        if (rc != 0 || !pv) {
            sdhci_adma2_fini(host);
            return (rc != 0) ? rc : -ENOMEM;
        }
        host->adma_pages_virt[i] = pv;
        host->adma_pages_phys[i] = pp;
        host->adma_page_count = i + 1u;
    }

    /* Enforce SDHCI v3.0 12-byte 64-bit ADMA2 descriptors (HOST_VER4_ENABLE = 0) */
    uint16_t hc2 = sdhci_r16(host, SDHCI_HOST_CONTROL2);
    hc2 &= (uint16_t)~SDHCI_CTRL2_HOST_VER4;
    sdhci_w16(host, SDHCI_HOST_CONTROL2, hc2);

    uint8_t ctrl = sdhci_r8(host, SDHCI_HOST_CONTROL);
    ctrl = (uint8_t)((ctrl & ~SDHCI_CTRL_DMA_MASK) | SDHCI_CTRL_ADMA64);
    sdhci_w8(host, SDHCI_HOST_CONTROL, ctrl);

    host->use_adma2 = true;
    return 0;
}

void sdhci_adma2_fini(struct sdhci_host *host)
{
    if (!host)
        return;
    host->use_adma2 = false;
    if (host->ops && host->ops->read8 && host->ops->write8) {
        uint8_t ctrl = sdhci_r8(host, SDHCI_HOST_CONTROL);
        ctrl &= (uint8_t)~SDHCI_CTRL_DMA_MASK;
        sdhci_w8(host, SDHCI_HOST_CONTROL, ctrl);
    }
    if (host->ops && host->ops->free_dma_page) {
        for (uint32_t i = 0; i < host->adma_page_count; i++) {
            if (host->adma_pages_virt[i]) {
                host->ops->free_dma_page(host->io_ctx,
                                         host->adma_pages_virt[i],
                                         host->adma_pages_phys[i]);
                host->adma_pages_virt[i] = NULL;
                host->adma_pages_phys[i] = 0ULL;
            }
        }
        if (host->adma_desc_virt) {
            host->ops->free_dma_page(host->io_ctx,
                                     host->adma_desc_virt,
                                     host->adma_desc_phys);
            host->adma_desc_virt = NULL;
            host->adma_desc_phys = 0ULL;
        }
    }
    host->adma_page_count = 0u;
}

static bool sdhci_can_use_adma2(const struct sdhci_host *host,
                                const struct sdhci_data *data)
{
    if (!host || !data || !host->use_adma2 || !host->adma_desc_virt ||
        host->adma_page_count == 0u)
        return false;
    uint32_t total = data->block_size * data->block_count;
    if (total == 0u || total > host->adma_page_count * SDHCI_ADMA2_PAGE_SIZE)
        return false;
    return true;
}

static uint32_t sdhci_adma2_prepare(struct sdhci_host *host,
                                    const struct sdhci_data *data)
{
    bool is_write = (data->flags & SDHCI_DATA_WRITE) != 0u;
    uint32_t total = data->block_size * data->block_count;
    uint32_t rem = total;
    uint32_t off = 0u;
    uint32_t idx = 0u;
    struct sdhci_adma2_desc64 *descs =
        (struct sdhci_adma2_desc64 *)host->adma_desc_virt;

    while (rem > 0u) {
        uint32_t chunk = (rem > SDHCI_ADMA2_PAGE_SIZE) ? SDHCI_ADMA2_PAGE_SIZE : rem;
        void *pv = host->adma_pages_virt[idx];
        uint64_t pp = host->adma_pages_phys[idx];

        if (is_write) {
            memcpy(pv, data->buf + off, chunk);
            arch_flush_dcache(pv, chunk);
        } else {
            arch_flush_inval_dcache(pv, chunk);
        }

        uint16_t attr = (uint16_t)(SDHCI_ADMA2_DESC_VALID | SDHCI_ADMA2_DESC_ACT_TRAN);
        if (rem <= SDHCI_ADMA2_PAGE_SIZE)
            attr |= SDHCI_ADMA2_DESC_END;

        descs[idx].attr = attr;
        descs[idx].len = (uint16_t)chunk;
        descs[idx].addr_lo = (uint32_t)(pp & 0xFFFFFFFFULL);
        descs[idx].addr_hi = (uint32_t)(pp >> 32);

        off += chunk;
        rem -= chunk;
        idx++;
    }

    arch_flush_dcache(descs, (size_t)idx * sizeof(struct sdhci_adma2_desc64));
    arch_dma_mb();

    uint16_t hc2 = sdhci_r16(host, SDHCI_HOST_CONTROL2);
    hc2 &= (uint16_t)~SDHCI_CTRL2_HOST_VER4;
    sdhci_w16(host, SDHCI_HOST_CONTROL2, hc2);

    uint8_t ctrl = sdhci_r8(host, SDHCI_HOST_CONTROL);
    ctrl = (uint8_t)((ctrl & ~SDHCI_CTRL_DMA_MASK) | SDHCI_CTRL_ADMA64);
    sdhci_w8(host, SDHCI_HOST_CONTROL, ctrl);

    sdhci_w32(host, SDHCI_ADMA_ADDRESS_LO, (uint32_t)(host->adma_desc_phys & 0xFFFFFFFFULL));
    sdhci_w32(host, SDHCI_ADMA_ADDRESS_HI, (uint32_t)(host->adma_desc_phys >> 32));
    return idx;
}

static int sdhci_adma2_wait_complete(struct sdhci_host *host,
                                     struct sdhci_data *data,
                                     bool *adma_err_out)
{
    if (adma_err_out)
        *adma_err_out = false;

    uint64_t start = sdhci_now(host);
    uint32_t iters = 0;
    for (;;) {
        uint32_t st = sdhci_r32(host, SDHCI_INT_STATUS);
        if ((st & SDHCI_INT_ADMA_ERROR) != 0u) {
            if (adma_err_out)
                *adma_err_out = true;
            return -EIO;
        }
        if ((st & SDHCI_INT_ALL_ERR_MASK) != 0u)
            return sdhci_err_status_to_errno(st);
        if ((st & SDHCI_INT_DATA_END) != 0u) {
            sdhci_w32(host, SDHCI_INT_STATUS, SDHCI_INT_DATA_END);
            break;
        }
        if (sdhci_timed_out(host, start, SDHCI_DATA_TIMEOUT_MS, &iters))
            return -ETIMEDOUT;
        sdhci_wait_step(host, iters);
    }

    if ((data->flags & SDHCI_DATA_READ) != 0u) {
        uint32_t total = data->block_size * data->block_count;
        uint32_t rem = total;
        uint32_t off = 0u;
        uint32_t idx = 0u;
        while (rem > 0u) {
            uint32_t chunk = (rem > SDHCI_ADMA2_PAGE_SIZE) ? SDHCI_ADMA2_PAGE_SIZE : rem;
            arch_inval_dcache(host->adma_pages_virt[idx], chunk);
            memcpy(data->buf + off, host->adma_pages_virt[idx], chunk);
            off += chunk;
            rem -= chunk;
            idx++;
        }
    }
    return 0;
}

int sdhci_send_cmd(struct sdhci_host *host, struct sdhci_cmd *cmd,
                   struct sdhci_data *data)
{
    if (!host || !host->ops || !cmd)
        return -EINVAL;
    if (data) {
        if (!data->buf || data->block_size == 0u || data->block_count == 0u)
            return -EINVAL;
        if (data->block_count > SDHCI_MAX_BLOCKS_PER_XFER)
            return -EINVAL;
        bool is_r = (data->flags & SDHCI_DATA_READ) != 0u;
        bool is_w = (data->flags & SDHCI_DATA_WRITE) != 0u;
        if (is_r == is_w)
            return -EINVAL;
    }

    uint32_t resp_type = cmd->flags & SDHCI_CMD_FLAG_RESP_MASK;
    bool is_r1b = (resp_type == SDHCI_CMD_FLAG_RESP_R1B);

    uint32_t inhibit = SDHCI_CMD_INHIBIT;
    if (data || is_r1b)
        inhibit |= SDHCI_DATA_INHIBIT;

    int rc = sdhci_wait_inhibit_clear(host, inhibit);
    if (rc != 0) {
        sdhci_recover_error(host);
        return rc;
    }

    /* Clear residual CMD state when needed (deferred after init/error on
     * sdhci-msm-v5, with self-healing fallback if a skipped reset fails). */
    bool did_cmd_reset = false;
    if ((host->quirks & SDHCI_QUIRK_RESET_CMD_BEFORE_SEND) != 0u) {
        bool need_reset = host->cmd_reset_always || host->cmd_reset_pending ||
                          ((sdhci_r32(host, SDHCI_INT_STATUS) & SDHCI_INT_ALL_ERR_MASK) != 0u) ||
                          ((sdhci_r32(host, SDHCI_PRESENT_STATE) & SDHCI_CMD_INHIBIT) != 0u);
        if (need_reset) {
            (void)sdhci_reset(host, SDHCI_RESET_CMD);
            host->cmd_reset_pending = false;
            did_cmd_reset = true;
        }
    }
    sdhci_w32(host, SDHCI_INT_STATUS, 0xFFFFFFFFu);

    uint16_t xfer_mode = 0u;
    if (data || is_r1b)
        sdhci_w8(host, SDHCI_TIMEOUT_CONTROL, 0x0Eu);

    bool using_adma2 = false;
    if (data) {
        using_adma2 = sdhci_can_use_adma2(host, data);
        if (using_adma2) {
            (void)sdhci_adma2_prepare(host, data);
            xfer_mode |= SDHCI_TRNS_DMA;
        }
        sdhci_w16(host, SDHCI_BLOCK_SIZE, (uint16_t)(data->block_size & 0x0FFFu));
        sdhci_w16(host, SDHCI_BLOCK_COUNT, (uint16_t)data->block_count);
        if ((data->flags & SDHCI_DATA_READ) != 0u)
            xfer_mode |= SDHCI_TRNS_READ;
        if (data->block_count > 1u)
            xfer_mode |= (uint16_t)(SDHCI_TRNS_MULTI | SDHCI_TRNS_BLK_CNT_EN);
        sdhci_w16(host, SDHCI_TRANSFER_MODE, xfer_mode);
    } else {
        sdhci_w16(host, SDHCI_TRANSFER_MODE, 0u);
    }

    uint16_t cmd_flags = 0u;
    switch (resp_type) {
    case SDHCI_CMD_FLAG_RESP_NONE:
        cmd_flags = SDHCI_CMD_RESP_NONE;
        break;
    case SDHCI_CMD_FLAG_RESP_R1:
    case SDHCI_CMD_FLAG_RESP_R6:
    case SDHCI_CMD_FLAG_RESP_R7:
        cmd_flags = (uint16_t)(SDHCI_CMD_RESP_SHORT | SDHCI_CMD_CRC | SDHCI_CMD_INDEX);
        break;
    case SDHCI_CMD_FLAG_RESP_R1B:
        cmd_flags = (uint16_t)(SDHCI_CMD_RESP_SHORT_BUSY | SDHCI_CMD_CRC | SDHCI_CMD_INDEX);
        break;
    case SDHCI_CMD_FLAG_RESP_R2:
        cmd_flags = (uint16_t)(SDHCI_CMD_RESP_LONG | SDHCI_CMD_CRC);
        break;
    case SDHCI_CMD_FLAG_RESP_R3:
        cmd_flags = SDHCI_CMD_RESP_SHORT;
        break;
    default:
        return -EINVAL;
    }

    if (data)
        cmd_flags |= SDHCI_CMD_DATA;

    sdhci_w32(host, SDHCI_ARGUMENT, cmd->arg);
    sdhci_w16(host, SDHCI_COMMAND, SDHCI_MAKE_CMD(cmd->opcode, cmd_flags));

    /* Wait for CMD_COMPLETE */
    uint64_t start = sdhci_now(host);
    uint32_t iters = 0;
    for (;;) {
        uint32_t st = sdhci_r32(host, SDHCI_INT_STATUS);
        if ((st & SDHCI_INT_ALL_ERR_MASK) != 0u) {
            bool early_adma_err = using_adma2 && ((st & SDHCI_INT_ADMA_ERROR) != 0u);
            rc = sdhci_err_status_to_errno(st);
            sdhci_recover_error(host);
            if (early_adma_err) {
                host->use_adma2 = false;
                host->adma_fallback_count++;
                uint8_t ctrl = sdhci_r8(host, SDHCI_HOST_CONTROL);
                ctrl &= (uint8_t)~SDHCI_CTRL_DMA_MASK;
                sdhci_w8(host, SDHCI_HOST_CONTROL, ctrl);
                log_warn("[sdhci] ADMA2 error on cmd%u, falling back to PIO\n",
                         (unsigned)cmd->opcode);
                return sdhci_send_cmd(host, cmd, data);
            }
            if ((host->quirks & SDHCI_QUIRK_RESET_CMD_BEFORE_SEND) != 0u &&
                !did_cmd_reset && !host->cmd_reset_always &&
                (st & SDHCI_INT_CMD_ERR_MASK) != 0u) {
                host->cmd_reset_always = true;
                return sdhci_send_cmd(host, cmd, data);
            }
            return rc;
        }
        if ((st & SDHCI_INT_RESPONSE) != 0u) {
            sdhci_w32(host, SDHCI_INT_STATUS, SDHCI_INT_RESPONSE);
            break;
        }
        if (sdhci_timed_out(host, start, SDHCI_CMD_TIMEOUT_MS, &iters)) {
            sdhci_recover_error(host);
            if ((host->quirks & SDHCI_QUIRK_RESET_CMD_BEFORE_SEND) != 0u &&
                !did_cmd_reset && !host->cmd_reset_always) {
                host->cmd_reset_always = true;
                return sdhci_send_cmd(host, cmd, data);
            }
            return -ETIMEDOUT;
        }
        sdhci_delay_us(host, SDHCI_POLL_STEP_US);
    }

    /* Capture response */
    if (resp_type == SDHCI_CMD_FLAG_RESP_R2) {
        cmd->resp[0] = sdhci_r32(host, SDHCI_RESPONSE_0);
        cmd->resp[1] = sdhci_r32(host, SDHCI_RESPONSE_1);
        cmd->resp[2] = sdhci_r32(host, SDHCI_RESPONSE_2);
        cmd->resp[3] = sdhci_r32(host, SDHCI_RESPONSE_3);
    } else if (resp_type != SDHCI_CMD_FLAG_RESP_NONE) {
        cmd->resp[0] = sdhci_r32(host, SDHCI_RESPONSE_0);
        cmd->resp[1] = 0u;
        cmd->resp[2] = 0u;
        cmd->resp[3] = 0u;
    }

    /* R1b busy-wait (when no data phase): wait for TRANSFER_COMPLETE + DAT0 high */
    if (is_r1b && !data) {
        start = sdhci_now(host);
        iters = 0;
        for (;;) {
            uint32_t st = sdhci_r32(host, SDHCI_INT_STATUS);
            if ((st & SDHCI_INT_ALL_ERR_MASK) != 0u) {
                rc = sdhci_err_status_to_errno(st);
                sdhci_recover_error(host);
                return rc;
            }
            if ((st & SDHCI_INT_DATA_END) != 0u) {
                sdhci_w32(host, SDHCI_INT_STATUS, SDHCI_INT_DATA_END);
                break;
            }
            if (sdhci_timed_out(host, start, SDHCI_BUSY_TIMEOUT_MS, &iters)) {
                sdhci_recover_error(host);
                return -ETIMEDOUT;
            }
            sdhci_wait_step(host, iters);
        }

        start = sdhci_now(host);
        iters = 0;
        while ((sdhci_r32(host, SDHCI_PRESENT_STATE) & SDHCI_DAT0_LINE_LEVEL) == 0u) {
            if (sdhci_timed_out(host, start, SDHCI_BUSY_TIMEOUT_MS, &iters)) {
                sdhci_recover_error(host);
                return -ETIMEDOUT;
            }
            sdhci_wait_step(host, iters);
        }
    }

    if (data) {
        if (using_adma2) {
            bool adma_err = false;
            rc = sdhci_adma2_wait_complete(host, data, &adma_err);
            if (rc != 0) {
                sdhci_recover_error(host);
                if (adma_err) {
                    /* Permanently fall back to PIO on ADMA_ERROR and retry */
                    host->use_adma2 = false;
                    host->adma_fallback_count++;
                    uint8_t ctrl = sdhci_r8(host, SDHCI_HOST_CONTROL);
                    ctrl &= (uint8_t)~SDHCI_CTRL_DMA_MASK;
                    sdhci_w8(host, SDHCI_HOST_CONTROL, ctrl);
                    log_warn("[sdhci] ADMA2 error on cmd%u, falling back to PIO\n",
                             (unsigned)cmd->opcode);
                    return sdhci_send_cmd(host, cmd, data);
                }
                return rc;
            }
        } else {
            rc = sdhci_pio_transfer(host, data);
            if (rc != 0) {
                sdhci_recover_error(host);
                return rc;
            }
        }
    }

    return 0;
}
