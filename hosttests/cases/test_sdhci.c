/* @os01-test
 * id: test_sdhci
 * layer: host
 * subsystem: storage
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

int main(void)
{
    test_clock_and_caps_zero_fail_closed();
    test_1v8_takeover_and_broken_cd_quirk();
    test_r1b_busy_wait_and_error_recovery();
    test_unaligned_pio_read_write();
    printf("passed=%d failed=%d\n", __test_stats.passed, __test_stats.failed); return __test_stats.failed ? 1 : 0;
}
