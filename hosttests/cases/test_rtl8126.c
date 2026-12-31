/* @os01-test
 * id: test_rtl8126
 * layer: host
 * subsystem: net
 * timing: strict
 * tier: pr
 * link: rtl8126
 * scenarios: [driver.net.rtl8126]
 */
#include <driver/rtl8126.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "test_framework.h"

#define MOCK_MMIO_SIZE 0x5000U

struct mock_rtl8126 {
    uint8_t regs[MOCK_MMIO_SIZE];
    uint32_t reset_reads_remaining;
    bool return_ff;
    bool chip_cmd_stuck;
    uint32_t tx_poll_count;
    uint32_t w1c_cleared;
};

static uint8_t mock_r8(void *ctx, uint32_t off)
{
    struct mock_rtl8126 *m = (struct mock_rtl8126 *)ctx;
    if (m->return_ff || off >= MOCK_MMIO_SIZE) {
        return 0xFFU;
    }
    if (off == RTL8126_REG_CHIP_CMD && m->reset_reads_remaining > 0U) {
        m->reset_reads_remaining--;
        if (m->reset_reads_remaining == 0U) {
            m->regs[RTL8126_REG_CHIP_CMD] &= (uint8_t)(~RTL8126_CMD_RESET);
        }
    }
    return m->regs[off];
}

static void mock_w8(void *ctx, uint32_t off, uint8_t val)
{
    struct mock_rtl8126 *m = (struct mock_rtl8126 *)ctx;
    if (off >= MOCK_MMIO_SIZE) {
        return;
    }
    if (off == RTL8126_REG_CHIP_CMD && m->chip_cmd_stuck) {
        return;
    }
    if (off == RTL8126_REG_TX_POLL && (val & RTL8126_TX_POLL_NPQ) != 0U) {
        m->tx_poll_count++;
    }
    m->regs[off] = val;
}

static uint16_t mock_r16(void *ctx, uint32_t off)
{
    struct mock_rtl8126 *m = (struct mock_rtl8126 *)ctx;
    if (m->return_ff || off + 2U > MOCK_MMIO_SIZE) {
        return 0xFFFFU;
    }
    uint16_t v = 0U;
    memcpy(&v, &m->regs[off], sizeof(v));
    return v;
}

static void mock_w16(void *ctx, uint32_t off, uint16_t val)
{
    struct mock_rtl8126 *m = (struct mock_rtl8126 *)ctx;
    if (off + 2U > MOCK_MMIO_SIZE) {
        return;
    }
    memcpy(&m->regs[off], &val, sizeof(val));
}

static uint32_t mock_r32(void *ctx, uint32_t off)
{
    struct mock_rtl8126 *m = (struct mock_rtl8126 *)ctx;
    if (m->return_ff || off + 4U > MOCK_MMIO_SIZE) {
        return 0xFFFFFFFFU;
    }
    uint32_t v = 0U;
    memcpy(&v, &m->regs[off], sizeof(v));
    return v;
}

static void mock_w32(void *ctx, uint32_t off, uint32_t val)
{
    struct mock_rtl8126 *m = (struct mock_rtl8126 *)ctx;
    if (off + 4U > MOCK_MMIO_SIZE) {
        return;
    }
    if (off == RTL8126_REG_INTR_STATUS) {
        uint32_t cur = mock_r32(ctx, off);
        m->w1c_cleared |= (cur & val);
        cur &= ~val;
        memcpy(&m->regs[off], &cur, sizeof(cur));
        return;
    }
    memcpy(&m->regs[off], &val, sizeof(val));
}

static void mock_udelay(void *ctx, uint32_t us)
{
    (void)ctx;
    (void)us;
}

struct rx_capture {
    uint32_t count;
    uint16_t last_len;
    uint8_t last_data[RTL8126_BUF_SIZE];
};

static int capture_rx(void *ctx, const uint8_t *frame, uint16_t len)
{
    struct rx_capture *cap = (struct rx_capture *)ctx;
    cap->count++;
    cap->last_len = len;
    if (len <= sizeof(cap->last_data)) {
        memcpy(cap->last_data, frame, len);
    }
    return 0;
}

static struct rtl8126_desc s_tx_ring[RTL8126_NUM_TX_DESC];
static struct rtl8126_desc s_rx_ring[RTL8126_NUM_RX_DESC];
static uint8_t s_tx_bufs[RTL8126_NUM_TX_DESC][RTL8126_BUF_SIZE];
static uint8_t s_rx_bufs[RTL8126_NUM_RX_DESC][RTL8126_BUF_SIZE];

static void setup_dev(struct rtl8126_core *dev, struct mock_rtl8126 *mock)
{
    memset(dev, 0, sizeof(*dev));
    memset(mock, 0, sizeof(*mock));

    dev->ops.read8 = mock_r8;
    dev->ops.write8 = mock_w8;
    dev->ops.read16 = mock_r16;
    dev->ops.write16 = mock_w16;
    dev->ops.read32 = mock_r32;
    dev->ops.write32 = mock_w32;
    dev->ops.udelay = mock_udelay;
    dev->ops_ctx = mock;

    dev->tx_ring = s_tx_ring;
    dev->tx_ring_dma = 0x0000000180001000ULL;
    dev->rx_ring = s_rx_ring;
    dev->rx_ring_dma = 0x0000000180002000ULL;
    for (uint32_t i = 0U; i < RTL8126_NUM_TX_DESC; i++) {
        dev->tx_bufs[i] = s_tx_bufs[i];
        dev->tx_buf_dmas[i] = 0x0000000180100000ULL + (uint64_t)i * RTL8126_BUF_SIZE;
    }
    for (uint32_t i = 0U; i < RTL8126_NUM_RX_DESC; i++) {
        dev->rx_bufs[i] = s_rx_bufs[i];
        dev->rx_buf_dmas[i] = 0x0000000180200000ULL + (uint64_t)i * RTL8126_BUF_SIZE;
    }

    /* Seed MAC = 02:10:ec:81:26:01 and 5GbE full-duplex link up. */
    mock->regs[0] = 0x02U;
    mock->regs[1] = 0x10U;
    mock->regs[2] = 0xECU;
    mock->regs[3] = 0x81U;
    mock->regs[4] = 0x26U;
    mock->regs[5] = 0x01U;
    uint16_t phy = RTL8126_PHY_LINK_STATUS | RTL8126_PHY_FULL_DUPLEX | RTL8126_PHY_5000M;
    mock_w16(mock, RTL8126_REG_PHY_STATUS, phy);
    mock->reset_reads_remaining = 2U;
}

static void test_init_rings_and_mac(void)
{
    struct rtl8126_core dev;
    struct mock_rtl8126 mock;
    setup_dev(&dev, &mock);

    assert_eq(0, rtl8126_core_init_hw(&dev));
    const uint8_t expected_mac[6] = { 0x02, 0x10, 0xEC, 0x81, 0x26, 0x01 };
    assert_eq(0, memcmp(dev.mac, expected_mac, 6));
    assert_true(dev.link_up);
    assert_eq(5000U, dev.speed_mbps);
    assert_true(dev.full_duplex);
    assert_eq(0x80001000U, mock_r32(&mock, RTL8126_REG_TX_DESC_LO));
    assert_eq(0x00000001U, mock_r32(&mock, RTL8126_REG_TX_DESC_HI));
    assert_eq(0x80002000U, mock_r32(&mock, RTL8126_REG_RX_DESC_LO));
    assert_eq(0x00000001U, mock_r32(&mock, RTL8126_REG_RX_DESC_HI));
    assert_eq(RTL8126_CFG9346_LOCK, mock_r8(&mock, RTL8126_REG_CFG9346));
    assert_eq(RTL8126_DESC_OWN | RTL8126_DESC_EOR,
              s_rx_ring[RTL8126_NUM_RX_DESC - 1U].opts1 & (RTL8126_DESC_OWN | RTL8126_DESC_EOR));
    assert_true((s_tx_ring[RTL8126_NUM_TX_DESC - 1U].opts1 & RTL8126_DESC_EOR) != 0U);
}

static void test_tx_rx_and_irq_w1c(void)
{
    struct rtl8126_core dev;
    struct mock_rtl8126 mock;
    setup_dev(&dev, &mock);

    assert_eq(0, rtl8126_core_init_hw(&dev));
    rtl8126_core_enable_irq(&dev, true);
    assert_true((mock_r8(&mock, RTL8126_REG_INT_CFG0) & RTL8126_INT_CFG0_ENABLE) != 0U);
    assert_eq(RTL8126_INTR_DEFAULT_MASK, mock_r32(&mock, RTL8126_REG_INTR_MASK));

    /* Transmit a short 42-byte ARP frame -> must be zero-padded to 60 bytes. */
    uint8_t tx_pkt[42];
    memset(tx_pkt, 0xAB, sizeof(tx_pkt));
    assert_eq(0, rtl8126_core_tx_frame(&dev, tx_pkt, sizeof(tx_pkt)));
    assert_eq(1U, mock.tx_poll_count);
    assert_eq(RTL8126_DESC_OWN | RTL8126_DESC_FS | RTL8126_DESC_LS | 60U, s_tx_ring[0].opts1);
    assert_eq(0xABU, s_tx_bufs[0][41]);
    assert_eq(0x00U, s_tx_bufs[0][42]);
    assert_eq(0x00U, s_tx_bufs[0][59]);

    /* Simulate hardware completing RX descriptor 0 with 64-byte frame (60 + 4 FCS). */
    for (uint32_t i = 0U; i < 60U; i++) {
        s_rx_bufs[0][i] = (uint8_t)(i ^ 0x5AU);
    }
    s_rx_ring[0].opts1 = 64U;

    /* Simulate RX_OK + LINK_CHG interrupt -> verify W1C + link refresh. */
    uint32_t pending = RTL8126_INTR_RX_OK | RTL8126_INTR_LINK_CHG;
    memcpy(&mock.regs[RTL8126_REG_INTR_STATUS], &pending, sizeof(pending));
    mock_w16(&mock, RTL8126_REG_PHY_STATUS,
             RTL8126_PHY_LINK_STATUS | RTL8126_PHY_FULL_DUPLEX | RTL8126_PHY_2500M);
    assert_eq(pending, rtl8126_core_handle_irq(&dev));
    assert_eq(0U, mock_r32(&mock, RTL8126_REG_INTR_STATUS));
    assert_eq(2500U, dev.speed_mbps);
    assert_eq(1ULL, dev.irq_count);

    struct rx_capture cap;
    memset(&cap, 0, sizeof(cap));
    assert_eq(1U, rtl8126_core_poll_rx(&dev, 16U, capture_rx, &cap));
    assert_eq(1U, cap.count);
    assert_eq(60U, cap.last_len);
    assert_eq(0x5AU, cap.last_data[0]);
    assert_true((s_rx_ring[0].opts1 & RTL8126_DESC_OWN) != 0U);

    rtl8126_core_stop(&dev);
    assert_eq(0U, mock_r32(&mock, RTL8126_REG_INTR_MASK));
    assert_eq(0U, mock_r8(&mock, RTL8126_REG_CHIP_CMD));
}

static void test_reset_timeout_and_dead_mmio(void)
{
    struct rtl8126_core dev;
    struct mock_rtl8126 mock;
    setup_dev(&dev, &mock);

    mock.return_ff = true;
    assert_eq(-EIO, rtl8126_core_reset(&dev));

    mock.return_ff = false;
    mock.reset_reads_remaining = 1000000U;
    assert_eq(-ETIMEDOUT, rtl8126_core_reset(&dev));
}

static void test_stop_timeout_reports_unsafe(void)
{
    struct rtl8126_core dev;
    struct mock_rtl8126 mock;
    setup_dev(&dev, &mock);

    assert_eq(0, rtl8126_core_init_hw(&dev));
    mock.chip_cmd_stuck = true;
    assert_eq(1 /* DEVICE_UNSAFE */, rtl8126_core_stop(&dev));
    /* Repeated stop keeps reporting unsafe so callers retain DMA. */
    assert_eq(1 /* DEVICE_UNSAFE */, rtl8126_core_stop(&dev));

    setup_dev(&dev, &mock);
    assert_eq(0, rtl8126_core_init_hw(&dev));
    mock.return_ff = true;
    assert_eq(1 /* DEVICE_UNSAFE */, rtl8126_core_stop(&dev));
}

static void test_speed_decode(void)
{
    assert_eq(0U, rtl8126_core_decode_speed_mbps(0U));
    assert_eq(10U, rtl8126_core_decode_speed_mbps(RTL8126_PHY_LINK_STATUS | RTL8126_PHY_10M));
    assert_eq(100U, rtl8126_core_decode_speed_mbps(RTL8126_PHY_LINK_STATUS | RTL8126_PHY_100M));
    assert_eq(1000U, rtl8126_core_decode_speed_mbps(RTL8126_PHY_LINK_STATUS | RTL8126_PHY_1000M));
    assert_eq(2500U, rtl8126_core_decode_speed_mbps(RTL8126_PHY_LINK_STATUS | RTL8126_PHY_2500M));
    assert_eq(5000U, rtl8126_core_decode_speed_mbps(RTL8126_PHY_LINK_STATUS | RTL8126_PHY_5000M));
}

HOST_CASE(rtl8126, test_init_rings_and_mac, NULL, test_init_rings_and_mac, NULL);
HOST_CASE(rtl8126, test_tx_rx_and_irq_w1c, NULL, test_tx_rx_and_irq_w1c, NULL);
HOST_CASE(rtl8126, test_reset_timeout_and_dead_mmio, NULL, test_reset_timeout_and_dead_mmio, NULL);
HOST_CASE(rtl8126, test_stop_timeout_reports_unsafe, NULL, test_stop_timeout_reports_unsafe, NULL);
HOST_CASE(rtl8126, test_speed_decode, NULL, test_speed_decode, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
