/* @os01-test
 * id: test_sdhci
 * layer: host
 * subsystem: drivers
 * timing: strict
 * tier: pr
 * link: sdhci
 * scenarios: [driver.storage.sdhci]
 */
#include "test_framework.h"
#include <driver/sdhci.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

struct fake_sdhci {
    uint32_t regs[0x100 / 4];
    uint8_t reset_history[16];
    uint32_t reset_count;
    uint32_t vendor_reset_calls;
    uint32_t vendor_clock_calls;
    uint32_t vendor_clock_last;
    uint32_t vendor_1v8_calls;
    uint64_t now;
    uint32_t pio_read_words[256];
    uint32_t pio_read_idx;
    uint32_t pio_write_words[256];
    uint32_t pio_write_idx;
    bool inject_cmd_timeout;
    bool inject_r1b_dat0_delay;
    uint32_t dat0_polls_left;
    bool inject_data_avail_on_cmd;
    bool inject_space_avail_on_cmd;
    uint16_t last_xfer_mode;
    uint16_t last_cmd;
};

static uint32_t fake_r32(void *ctx, uint32_t off)
{
    struct fake_sdhci *f = ctx;
    if (off == SDHCI_BUFFER_DATA_PORT) {
        if (f->pio_read_idx < 256u)
            return f->pio_read_words[f->pio_read_idx++];
        return 0u;
    }
    if (off == SDHCI_PRESENT_STATE && f->inject_r1b_dat0_delay) {
        if (f->dat0_polls_left > 0u) {
            f->dat0_polls_left--;
            return f->regs[off / 4u] & ~SDHCI_DAT0_LINE_LEVEL;
        }
        return f->regs[off / 4u] | SDHCI_DAT0_LINE_LEVEL;
    }
    return f->regs[off / 4u];
}

static uint16_t fake_r16(void *ctx, uint32_t off)
{
    struct fake_sdhci *f = ctx;
    uint32_t v = f->regs[off / 4u];
    return (uint16_t)((v >> ((off & 2u) * 8u)) & 0xFFFFu);
}

static uint8_t fake_r8(void *ctx, uint32_t off)
{
    struct fake_sdhci *f = ctx;
    uint32_t v = f->regs[off / 4u];
    return (uint8_t)((v >> ((off & 3u) * 8u)) & 0xFFu);
}

static void fake_w32(void *ctx, uint32_t off, uint32_t val)
{
    struct fake_sdhci *f = ctx;
    if (off == SDHCI_BUFFER_DATA_PORT) {
        if (f->pio_write_idx < 256u)
            f->pio_write_words[f->pio_write_idx++] = val;
        return;
    }
    if (off == SDHCI_INT_STATUS) {
        f->regs[off / 4u] &= ~val;
        return;
    }
    f->regs[off / 4u] = val;
}

static void fake_w16(void *ctx, uint32_t off, uint16_t val)
{
    struct fake_sdhci *f = ctx;
    uint32_t shift = (off & 2u) * 8u;
    f->regs[off / 4u] = (f->regs[off / 4u] & ~(0xFFFFu << shift)) | ((uint32_t)val << shift);

    if (off == SDHCI_CLOCK_CONTROL && (val & SDHCI_CLOCK_INT_EN) != 0u) {
        uint16_t stable = (uint16_t)(val | SDHCI_CLOCK_INT_STABLE);
        f->regs[off / 4u] = (f->regs[off / 4u] & ~(0xFFFFu << shift)) | ((uint32_t)stable << shift);
    } else if (off == SDHCI_TRANSFER_MODE) {
        f->last_xfer_mode = val;
    } else if (off == SDHCI_COMMAND) {
        f->last_cmd = val;
        if (f->inject_cmd_timeout) {
            f->regs[SDHCI_INT_STATUS / 4u] |= SDHCI_INT_ERROR | SDHCI_INT_TIMEOUT;
        } else {
            f->regs[SDHCI_INT_STATUS / 4u] |= SDHCI_INT_RESPONSE;
            if ((val & 0x03u) == SDHCI_CMD_RESP_SHORT_BUSY)
                f->regs[SDHCI_INT_STATUS / 4u] |= SDHCI_INT_DATA_END;
            if ((val & SDHCI_CMD_DATA) != 0u) {
                if (f->inject_data_avail_on_cmd)
                    f->regs[SDHCI_INT_STATUS / 4u] |= SDHCI_INT_DATA_AVAIL | SDHCI_INT_DATA_END;
                if (f->inject_space_avail_on_cmd)
                    f->regs[SDHCI_INT_STATUS / 4u] |= SDHCI_INT_SPACE_AVAIL | SDHCI_INT_DATA_END;
            }
        }
    }
}

static void fake_w8(void *ctx, uint32_t off, uint8_t val)
{
    struct fake_sdhci *f = ctx;
    if (off == SDHCI_SOFTWARE_RESET) {
        if (f->reset_count < 16u)
            f->reset_history[f->reset_count++] = val;
        /* Auto-clear reset bits on write */
        uint32_t shift = (off & 3u) * 8u;
        f->regs[off / 4u] &= ~(0xFFu << shift);
        return;
    }
    uint32_t shift = (off & 3u) * 8u;
    f->regs[off / 4u] = (f->regs[off / 4u] & ~(0xFFu << shift)) | ((uint32_t)val << shift);
}

static void fake_udelay(void *ctx, uint32_t us)
{
    struct fake_sdhci *f = ctx;
    f->now += (us >= 1000u) ? (us / 1000u) : 1u;
}

static uint64_t fake_now_ms(void *ctx)
{
    struct fake_sdhci *f = ctx;
    return f->now;
}

static const struct sdhci_host_ops fake_ops = {
    .read8 = fake_r8,
    .read16 = fake_r16,
    .read32 = fake_r32,
    .write8 = fake_w8,
    .write16 = fake_w16,
    .write32 = fake_w32,
    .udelay = fake_udelay,
    .now_ms = fake_now_ms,
};

static int vendor_reset_cb(struct sdhci_host *host, uint8_t mask)
{
    struct fake_sdhci *f = host->io_ctx;
    f->vendor_reset_calls++;
    if (f->reset_count < 16u)
        f->reset_history[f->reset_count++] = mask;
    return 0;
}

static int vendor_clock_cb(struct sdhci_host *host, uint32_t freq_hz)
{
    struct fake_sdhci *f = host->io_ctx;
    f->vendor_clock_calls++;
    f->vendor_clock_last = freq_hz;
    return 0;
}

static int vendor_1v8_cb(struct sdhci_host *host)
{
    struct fake_sdhci *f = host->io_ctx;
    f->vendor_1v8_calls++;
    return 0;
}

static const struct sdhci_vendor_ops fake_vendor_ops = {
    .reset = vendor_reset_cb,
    .set_clock = vendor_clock_cb,
    .prepare_1v8_takeover = vendor_1v8_cb,
};

static void test_clock_and_caps_zero_fail_closed(void)
{
    struct fake_sdhci f;
    memset(&f, 0, sizeof(f));
    struct sdhci_host host;
    memset(&host, 0, sizeof(host));
    host.ops = &fake_ops;
    host.io_ctx = &f;

    /* CAPABILITIES[15:8] == 0 with no vendor_ops->set_clock must return -ENOTSUP */
    f.regs[SDHCI_CAPABILITIES / 4u] = 0u;
    assert_eq(sdhci_init(&host), 0);
    assert_eq(sdhci_set_clock(&host, 400000u), -ENOTSUP);

    /* With CAPABILITIES[15:8] = 200 MHz, standard divider succeeds */
    f.regs[SDHCI_CAPABILITIES / 4u] = (200u << SDHCI_CAP_BASE_CLK_SHIFT);
    assert_eq(sdhci_init(&host), 0);
    assert_eq(sdhci_set_clock(&host, 25000000u), 0);
    assert_eq(host.clock_hz, 25000000u);

    /* With vendor_ops->set_clock, CAPABILITIES[15:8] == 0 is delegated cleanly */
    f.regs[SDHCI_CAPABILITIES / 4u] = 0u;
    host.vendor_ops = &fake_vendor_ops;
    assert_eq(sdhci_set_clock(&host, 400000u), 0);
    assert_eq(f.vendor_clock_calls, 1u);
    assert_eq(f.vendor_clock_last, 400000u);
}

static void test_1v8_takeover_and_broken_cd_quirk(void)
{
    struct fake_sdhci f;
    memset(&f, 0, sizeof(f));
    struct sdhci_host host;
    memset(&host, 0, sizeof(host));
    host.ops = &fake_ops;
    host.vendor_ops = &fake_vendor_ops;
    host.io_ctx = &f;
    host.takeover_1v8 = true;

    /* Card detect bit 0: without quirk -> false; with quirk -> true */
    assert_true(!sdhci_card_present(&host));
    host.quirks |= SDHCI_QUIRK_BROKEN_CARD_DETECTION;
    assert_true(sdhci_card_present(&host));

    assert_eq(sdhci_init(&host), 0);
    assert_eq(f.vendor_1v8_calls, 1u);
    assert_eq(f.vendor_reset_calls, 1u);
    /* Must NOT issue RESET_ALL in 1.8V takeover mode */
    assert_eq(f.reset_history[0], (uint8_t)(SDHCI_RESET_CMD | SDHCI_RESET_DATA));
}

static void test_r1b_busy_wait_and_error_recovery(void)
{
    struct fake_sdhci f;
    memset(&f, 0, sizeof(f));
    f.inject_r1b_dat0_delay = true;
    f.dat0_polls_left = 3u;

    struct sdhci_host host;
    memset(&host, 0, sizeof(host));
    host.ops = &fake_ops;
    host.io_ctx = &f;
    assert_eq(sdhci_init(&host), 0);

    struct sdhci_cmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.opcode = 7u;
    cmd.arg = 0x12340000u;
    cmd.flags = SDHCI_CMD_FLAG_RESP_R1B;
    assert_eq(sdhci_send_cmd(&host, &cmd, NULL), 0);
    assert_eq(f.dat0_polls_left, 0u);

    /* Timeout error must auto-reset CMD + DATA */
    f.reset_count = 0u;
    f.inject_cmd_timeout = true;
    assert_eq(sdhci_send_cmd(&host, &cmd, NULL), -ETIMEDOUT);
    assert_eq(f.reset_count, 2u);
    assert_eq(f.reset_history[0], SDHCI_RESET_CMD);
    assert_eq(f.reset_history[1], SDHCI_RESET_DATA);
}

static void test_unaligned_pio_read_write(void)
{
    struct fake_sdhci f;
    memset(&f, 0, sizeof(f));
    for (uint32_t i = 0; i < 128u; i++)
        f.pio_read_words[i] = 0x11223300u | i;
    f.inject_data_avail_on_cmd = true;

    struct sdhci_host host;
    memset(&host, 0, sizeof(host));
    host.ops = &fake_ops;
    host.io_ctx = &f;
    assert_eq(sdhci_init(&host), 0);

    /* Deliberately misalign buffer by +1 byte */
    uint8_t raw_buf[516];
    memset(raw_buf, 0xAA, sizeof(raw_buf));
    uint8_t *unaligned = raw_buf + 1;

    struct sdhci_cmd cmd = { .opcode = 17u, .arg = 0u, .flags = SDHCI_CMD_FLAG_RESP_R1 };
    struct sdhci_data data = {
        .buf = unaligned,
        .block_size = 512u,
        .block_count = 1u,
        .flags = SDHCI_DATA_READ,
    };
    assert_eq(sdhci_send_cmd(&host, &cmd, &data), 0);
    assert_eq(f.last_xfer_mode & SDHCI_TRNS_DMA, 0u);
    assert_eq(raw_buf[0], 0xAAu);
    assert_eq(unaligned[0], 0x00u);
    assert_eq(unaligned[1], 0x33u);
    assert_eq(unaligned[2], 0x22u);
    assert_eq(unaligned[3], 0x11u);
    assert_eq(unaligned[508], 0x7Fu);

    /* Write back from unaligned buffer */
    f.inject_data_avail_on_cmd = false;
    f.inject_space_avail_on_cmd = true;
    cmd.opcode = 24u;
    data.flags = SDHCI_DATA_WRITE;
    assert_eq(sdhci_send_cmd(&host, &cmd, &data), 0);
    assert_eq(f.pio_write_idx, 128u);
    assert_eq(f.pio_write_words[0], 0x11223300u);
    assert_eq(f.pio_write_words[127], 0x1122337Fu);
}


struct adma2_fake_env {
    uint32_t regs[0x100 / 4];
    uint8_t pages[17][SDHCI_ADMA2_PAGE_SIZE];
    uint64_t page_phys[17];
    uint32_t alloc_idx;
    uint32_t free_count;
    uint8_t card_mem[65536];
    bool inject_adma_err_once;
    uint32_t pio_read_off;
    uint32_t pio_total;
    uint64_t now;
};

static uint32_t adma_r32(void *ctx, uint32_t off)
{
    struct adma2_fake_env *e = ctx;
    if (off == SDHCI_BUFFER_DATA_PORT) {
        uint32_t w = 0u;
        if (e->pio_read_off < e->pio_total) {
            memcpy(&w, e->card_mem + e->pio_read_off, 4u);
            e->pio_read_off += 4u;
            if (e->pio_read_off >= e->pio_total)
                e->regs[SDHCI_INT_STATUS / 4u] |= SDHCI_INT_DATA_END;
        }
        return w;
    }
    if (off == SDHCI_INT_STATUS) {
        uint32_t st = e->regs[off / 4u];
        if (e->pio_read_off < e->pio_total)
            st |= SDHCI_INT_DATA_AVAIL;
        return st;
    }
    if (off == SDHCI_PRESENT_STATE)
        return SDHCI_DAT0_LINE_LEVEL;
    return e->regs[off / 4u];
}

static uint16_t adma_r16(void *ctx, uint32_t off)
{
    uint32_t v = adma_r32(ctx, off & ~3u);
    return (uint16_t)((v >> ((off & 2u) * 8u)) & 0xFFFFu);
}

static uint8_t adma_r8(void *ctx, uint32_t off)
{
    uint32_t v = adma_r32(ctx, off & ~3u);
    return (uint8_t)((v >> ((off & 3u) * 8u)) & 0xFFu);
}

static void *adma_phys_to_virt(struct adma2_fake_env *e, uint64_t pa)
{
    for (uint32_t i = 0; i < 17u; i++) {
        if (e->page_phys[i] == pa)
            return e->pages[i];
    }
    return NULL;
}

static void adma_exec_cmd(struct adma2_fake_env *e)
{
    uint16_t tm = adma_r16(e, SDHCI_TRANSFER_MODE);
    uint32_t blk_sz = adma_r16(e, SDHCI_BLOCK_SIZE) & 0x0FFFu;
    uint32_t blk_cnt = adma_r16(e, SDHCI_BLOCK_COUNT);
    bool is_read = (tm & SDHCI_TRNS_READ) != 0u;
    e->regs[SDHCI_INT_STATUS / 4u] |= SDHCI_INT_RESPONSE;

    if ((tm & SDHCI_TRNS_DMA) != 0u) {
        if (e->inject_adma_err_once) {
            e->inject_adma_err_once = false;
            e->regs[SDHCI_INT_STATUS / 4u] |= SDHCI_INT_ADMA_ERROR | SDHCI_INT_ERROR;
            return;
        }
        uint64_t dpa = ((uint64_t)e->regs[SDHCI_ADMA_ADDRESS_HI / 4u] << 32) |
                       (uint64_t)e->regs[SDHCI_ADMA_ADDRESS_LO / 4u];
        struct sdhci_adma2_desc64 *descs = adma_phys_to_virt(e, dpa);
        assert_true(descs != NULL);
        uint32_t off = 0u;
        for (uint32_t i = 0; i < 16u; i++) {
            assert_true((descs[i].attr & SDHCI_ADMA2_DESC_VALID) != 0u);
            assert_eq(descs[i].attr & (3u << 4), SDHCI_ADMA2_DESC_ACT_TRAN);
            uint64_t pa = ((uint64_t)descs[i].addr_hi << 32) | (uint64_t)descs[i].addr_lo;
            void *pv = adma_phys_to_virt(e, pa);
            assert_true(pv != NULL);
            uint32_t len = descs[i].len ? descs[i].len : 65536u;
            if (is_read)
                memcpy(pv, e->card_mem + off, len);
            else
                memcpy(e->card_mem + off, pv, len);
            off += len;
            if ((descs[i].attr & SDHCI_ADMA2_DESC_END) != 0u)
                break;
        }
        assert_eq(off, blk_sz * blk_cnt);
        e->regs[SDHCI_INT_STATUS / 4u] |= SDHCI_INT_DATA_END;
    } else if (is_read) {
        e->pio_read_off = 0u;
        e->pio_total = blk_sz * blk_cnt;
    }
}

static void adma_w32(void *ctx, uint32_t off, uint32_t val)
{
    struct adma2_fake_env *e = ctx;
    if (off == SDHCI_INT_STATUS) {
        e->regs[off / 4u] &= ~val;
        return;
    }
    e->regs[off / 4u] = val;
}

static void adma_w16(void *ctx, uint32_t off, uint16_t val)
{
    struct adma2_fake_env *e = ctx;
    uint32_t idx = off / 4u;
    uint32_t shift = (off & 2u) * 8u;
    e->regs[idx] = (e->regs[idx] & ~(0xFFFFu << shift)) | ((uint32_t)val << shift);
    if (off == SDHCI_COMMAND)
        adma_exec_cmd(e);
}

static void adma_w8(void *ctx, uint32_t off, uint8_t val)
{
    struct adma2_fake_env *e = ctx;
    if (off == SDHCI_SOFTWARE_RESET) {
        e->regs[SDHCI_CLOCK_CONTROL / 4u] &= ~(0xFFu << 24);
        return;
    }
    uint32_t idx = off / 4u;
    uint32_t shift = (off & 3u) * 8u;
    e->regs[idx] = (e->regs[idx] & ~(0xFFu << shift)) | ((uint32_t)val << shift);
}

static int adma_alloc_page(void *ctx, void **virt_out, uint64_t *phys_out)
{
    struct adma2_fake_env *e = ctx;
    if (e->alloc_idx >= 17u)
        return -ENOMEM;
    uint32_t i = e->alloc_idx++;
    /* Use >4 GiB physical addresses to verify 64-bit addr_hi/addr_lo encoding */
    e->page_phys[i] = 0x0000000280000000ULL + (uint64_t)i * 0x1000ULL;
    *virt_out = e->pages[i];
    *phys_out = e->page_phys[i];
    return 0;
}

static void adma_free_page(void *ctx, void *virt, uint64_t phys)
{
    struct adma2_fake_env *e = ctx;
    (void)virt;
    (void)phys;
    e->free_count++;
}

static void adma_udelay(void *ctx, uint32_t us) { ((struct adma2_fake_env *)ctx)->now += (us ? 1u : 0u); }
static uint64_t adma_now_ms(void *ctx) { return ((struct adma2_fake_env *)ctx)->now; }

static const struct sdhci_host_ops adma_fake_ops = {
    .read8 = adma_r8, .read16 = adma_r16, .read32 = adma_r32,
    .write8 = adma_w8, .write16 = adma_w16, .write32 = adma_w32,
    .udelay = adma_udelay, .now_ms = adma_now_ms,
    .alloc_dma_page = adma_alloc_page, .free_dma_page = adma_free_page,
};

static void test_adma2_12byte_descriptors_and_error_fallback(void)
{
    assert_eq(sizeof(struct sdhci_adma2_desc64), 12u);

    static struct adma2_fake_env env;
    memset(&env, 0, sizeof(env));
    env.regs[SDHCI_CAPABILITIES / 4u] =
        (50u << SDHCI_CAP_BASE_CLK_SHIFT) | SDHCI_CAP_ADMA2 | SDHCI_CAP_64BIT_BUS;
    /* Pre-set HOST_VER4 to verify sdhci_adma2_init clears it for 12-byte v3.0 mode */
    adma_w16(&env, SDHCI_HOST_CONTROL2, SDHCI_CTRL2_HOST_VER4);

    for (uint32_t i = 0; i < 5120u; i++)
        env.card_mem[i] = (uint8_t)((i * 13u + 5u) & 0xFFu);

    struct sdhci_host host;
    memset(&host, 0, sizeof(host));
    host.ops = &adma_fake_ops;
    host.io_ctx = &env;
    assert_eq(sdhci_init(&host), 0);
    assert_eq(sdhci_adma2_init(&host), 0);
    assert_true(host.use_adma2);
    assert_eq(host.adma_page_count, 16u);
    assert_eq(adma_r16(&env, SDHCI_HOST_CONTROL2) & SDHCI_CTRL2_HOST_VER4, 0u);
    assert_eq(adma_r8(&env, SDHCI_HOST_CONTROL) & SDHCI_CTRL_DMA_MASK, SDHCI_CTRL_ADMA64);

    /* Multi-page read: 10 blocks = 5120B (2 descriptors: 4096B + 1024B) */
    uint8_t rbuf[5120];
    memset(rbuf, 0, sizeof(rbuf));
    struct sdhci_cmd cmd = { .opcode = 18u, .arg = 0u, .flags = SDHCI_CMD_FLAG_RESP_R1 };
    struct sdhci_data data = {
        .buf = rbuf, .block_size = 512u, .block_count = 10u, .flags = SDHCI_DATA_READ
    };
    assert_eq(sdhci_send_cmd(&host, &cmd, &data), 0);
    assert_true(memcmp(rbuf, env.card_mem, 5120u) == 0);

    /* Verify 12-byte descriptor layout with >4GiB addresses */
    struct sdhci_adma2_desc64 *descs = (struct sdhci_adma2_desc64 *)host.adma_desc_virt;
    assert_eq(descs[0].len, 4096u);
    assert_eq(descs[0].addr_hi, 2u);
    assert_eq(descs[0].attr & SDHCI_ADMA2_DESC_END, 0u);
    assert_eq(descs[1].len, 1024u);
    assert_eq(descs[1].addr_hi, 2u);
    assert_true((descs[1].attr & SDHCI_ADMA2_DESC_END) != 0u);

    /* Multi-page write via ADMA2 */
    uint8_t wbuf[5120];
    for (uint32_t i = 0; i < sizeof(wbuf); i++)
        wbuf[i] = (uint8_t)(0x5Au ^ (i & 0xFFu));
    cmd.opcode = 25u;
    data.buf = wbuf;
    data.flags = SDHCI_DATA_WRITE;
    assert_eq(sdhci_send_cmd(&host, &cmd, &data), 0);
    assert_true(memcmp(env.card_mem, wbuf, 5120u) == 0);

    /* Inject ADMA_ERROR: must disable ADMA2, increment fallback counter, and retry via PIO */
    env.inject_adma_err_once = true;
    memset(rbuf, 0, sizeof(rbuf));
    cmd.opcode = 17u;
    data.buf = rbuf;
    data.block_count = 1u;
    data.flags = SDHCI_DATA_READ;
    assert_eq(sdhci_send_cmd(&host, &cmd, &data), 0);
    assert_true(!host.use_adma2);
    assert_eq(host.adma_fallback_count, 1u);
    assert_eq(adma_r8(&env, SDHCI_HOST_CONTROL) & SDHCI_CTRL_DMA_MASK, 0u);
    assert_true(memcmp(rbuf, wbuf, 512u) == 0);

    sdhci_adma2_fini(&host);
    assert_eq(env.free_count, 17u);
}

struct quirk_yield_env {
    uint32_t regs[0x100 / 4];
    uint32_t reset_cmd_count;
    uint32_t yield_count;
    uint32_t dat0_low_polls;
    bool inject_cmd_err_once;
    uint64_t now;
};

static uint32_t qy_r32(void *ctx, uint32_t off)
{
    struct quirk_yield_env *e = ctx;
    if (off == SDHCI_PRESENT_STATE) {
        if (e->dat0_low_polls > 0u) {
            e->dat0_low_polls--;
            return SDHCI_CARD_PRESENT;
        }
        return SDHCI_CARD_PRESENT | SDHCI_DAT0_LINE_LEVEL;
    }
    return e->regs[off / 4u];
}

static uint16_t qy_r16(void *ctx, uint32_t off)
{
    uint32_t v = qy_r32(ctx, off & ~3u);
    return (uint16_t)((v >> ((off & 2u) * 8u)) & 0xFFFFu);
}

static uint8_t qy_r8(void *ctx, uint32_t off)
{
    uint32_t v = qy_r32(ctx, off & ~3u);
    return (uint8_t)((v >> ((off & 3u) * 8u)) & 0xFFu);
}

static void qy_w32(void *ctx, uint32_t off, uint32_t val)
{
    struct quirk_yield_env *e = ctx;
    if (off == SDHCI_INT_STATUS) {
        e->regs[off / 4u] &= ~val;
        return;
    }
    e->regs[off / 4u] = val;
}

static void qy_w16(void *ctx, uint32_t off, uint16_t val)
{
    struct quirk_yield_env *e = ctx;
    uint32_t shift = (off & 2u) * 8u;
    e->regs[off / 4u] = (e->regs[off / 4u] & ~(0xFFFFu << shift)) | ((uint32_t)val << shift);
    if (off == SDHCI_COMMAND) {
        if (e->inject_cmd_err_once) {
            e->inject_cmd_err_once = false;
            e->regs[SDHCI_INT_STATUS / 4u] |= SDHCI_INT_ERROR | SDHCI_INT_TIMEOUT;
        } else {
            e->regs[SDHCI_INT_STATUS / 4u] |= SDHCI_INT_RESPONSE | SDHCI_INT_DATA_END;
        }
    }
}

static void qy_w8(void *ctx, uint32_t off, uint8_t val)
{
    struct quirk_yield_env *e = ctx;
    if (off == SDHCI_SOFTWARE_RESET) {
        if ((val & SDHCI_RESET_CMD) != 0u)
            e->reset_cmd_count++;
        return;
    }
    uint32_t shift = (off & 3u) * 8u;
    e->regs[off / 4u] = (e->regs[off / 4u] & ~(0xFFu << shift)) | ((uint32_t)val << shift);
}

static void qy_udelay(void *ctx, uint32_t us)
{
    struct quirk_yield_env *e = ctx;
    e->now += (us >= 1000u) ? (us / 1000u) : 1u;
}

static uint64_t qy_now_ms(void *ctx)
{
    struct quirk_yield_env *e = ctx;
    return e->now;
}

static void qy_yield(void *ctx)
{
    struct quirk_yield_env *e = ctx;
    e->yield_count++;
}

static const struct sdhci_host_ops qy_ops = {
    .read8  = qy_r8,
    .read16 = qy_r16,
    .read32 = qy_r32,
    .write8  = qy_w8,
    .write16 = qy_w16,
    .write32 = qy_w32,
    .udelay = qy_udelay,
    .now_ms = qy_now_ms,
    .yield  = qy_yield,
};

static void test_high_speed_cmd_reset_quirk_and_yield(void)
{
    struct quirk_yield_env env;
    memset(&env, 0, sizeof(env));
    env.regs[SDHCI_CAPABILITIES / 4u] = (200u << SDHCI_CAP_BASE_CLK_SHIFT) | SDHCI_CAP_HIGHSPEED;

    struct sdhci_host host;
    memset(&host, 0, sizeof(host));
    host.ops = &qy_ops;
    host.io_ctx = &env;
    host.quirks = SDHCI_QUIRK_RESET_CMD_BEFORE_SEND;

    assert_eq(sdhci_init(&host), 0);
    assert_true(!host.high_speed);
    assert_eq(sdhci_set_high_speed(&host, true), 0);
    assert_true(host.high_speed);
    assert_true((qy_r8(&env, SDHCI_HOST_CONTROL) & SDHCI_CTRL_HISPD) != 0u);
    assert_eq(sdhci_set_high_speed(&host, false), 0);
    assert_true(!host.high_speed);
    assert_true((qy_r8(&env, SDHCI_HOST_CONTROL) & SDHCI_CTRL_HISPD) == 0u);

    /* First command after init performs deferred RESET_CMD */
    struct sdhci_cmd cmd = { .opcode = 13u, .arg = 0u, .flags = SDHCI_CMD_FLAG_RESP_R1 };
    assert_eq(sdhci_send_cmd(&host, &cmd, NULL), 0);
    assert_eq(env.reset_cmd_count, 1u);

    /* Subsequent healthy commands skip RESET_CMD */
    assert_eq(sdhci_send_cmd(&host, &cmd, NULL), 0);
    assert_eq(sdhci_send_cmd(&host, &cmd, NULL), 0);
    assert_eq(env.reset_cmd_count, 1u);

    /* Long R1b DAT0 busy wait triggers cooperative yield */
    env.dat0_low_polls = 10u;
    struct sdhci_cmd r1b = { .opcode = 12u, .arg = 0u, .flags = SDHCI_CMD_FLAG_RESP_R1B };
    assert_eq(sdhci_send_cmd(&host, &r1b, NULL), 0);
    assert_true(env.yield_count > 0u);

    /* Inject CMD timeout on a skipped-reset command: must self-heal, latch
     * cmd_reset_always, retry once with RESET_CMD, and succeed. */
    env.inject_cmd_err_once = true;
    uint32_t before_resets = env.reset_cmd_count;
    assert_eq(sdhci_send_cmd(&host, &cmd, NULL), 0);
    assert_true(host.cmd_reset_always);
    assert_true(env.reset_cmd_count > before_resets);
}

int main(void)
{
    test_clock_and_caps_zero_fail_closed();
    test_1v8_takeover_and_broken_cd_quirk();
    test_r1b_busy_wait_and_error_recovery();
    test_unaligned_pio_read_write();
    test_adma2_12byte_descriptors_and_error_fallback();
    test_high_speed_cmd_reset_quirk_and_yield();
    printf("passed=%d failed=%d\n", __test_stats.passed, __test_stats.failed); return __test_stats.failed ? 1 : 0;
}
