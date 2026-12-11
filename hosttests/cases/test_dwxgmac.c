/* @os01-test
 * id: test_dwxgmac
 * layer: host
 * subsystem: net
 * timing: strict
 * tier: pr
 * link: dwxgmac
 * scenarios: [net.driver.dwxgmac]
 */
#include "test_framework.h"
#include <driver/dwxgmac.h>
#include <net/device.h>
#include <device/device.h>
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>


/* Required by net_runtime.h / kernel/net/device.c host test mocks */
int fake_pbuf_free_calls = 0;
err_t ethernet_input(struct pbuf *p, struct netif *netif)
{
    (void)netif;
    if (p)
        pbuf_free(p);
    return ERR_OK;
}

#define FAKE_TAMAP_OFFSET UINT64_C(0x1000000000)

struct fake_xgmac_hw {
    uint32_t regs[0x4000U / 4U];
    bool swr_stuck;
    bool stop_stuck;

    /* MDIO mock */
    uint16_t mdio_c22_regs[32][32];
    uint16_t mdio_c45_last_val;
    uint32_t last_mdio_addr;
    uint32_t last_mdio_data;
    uint32_t last_mdio_c22p;

    /* DMA page tracking */
    uint32_t alloc_count;
    uint32_t free_count;
    uint64_t next_pa;
    void *pages_va[256];
    uint64_t pages_pa[256];
    uint32_t page_total;

    /* Sync & time tracking */
    uint32_t sync_to_dev;
    uint32_t sync_from_prep;
    uint32_t sync_from_done;
    uint64_t now_ms_val;
    uint32_t link_poll_calls;
};

static uint32_t fake_r32(void *ctx, uint32_t off)
{
    struct fake_xgmac_hw *hw = (struct fake_xgmac_hw *)ctx;
    if (off >= sizeof(hw->regs))
        return 0U;
    return hw->regs[off / 4U];
}

static void fake_w32(void *ctx, uint32_t off, uint32_t val)
{
    struct fake_xgmac_hw *hw = (struct fake_xgmac_hw *)ctx;
    if (off >= sizeof(hw->regs))
        return;

    if (off == XGMAC_DMA_MODE && (val & XGMAC_DMA_MODE_SWR) != 0U) {
        hw->regs[off / 4U] = hw->swr_stuck ? val : (val & ~XGMAC_DMA_MODE_SWR);
        return;
    }

    if (off == XGMAC_MDIO_DATA && (val & XGMAC_MDIO_DATA_BUSY) != 0U) {
        hw->last_mdio_addr = hw->regs[XGMAC_MDIO_ADDR / 4U];
        hw->last_mdio_data = val;
        hw->last_mdio_c22p = hw->regs[XGMAC_MDIO_C22P / 4U];
        uint8_t phy = (uint8_t)((hw->last_mdio_addr >> XGMAC_MDIO_ADDR_PA_SHIFT) & 0x1FU);
        uint16_t reg = (uint16_t)(hw->last_mdio_addr & 0xFFFFU);
        bool is_c22 = ((hw->last_mdio_c22p & (1U << phy)) != 0U);
        uint32_t cmd = val & (3U << XGMAC_MDIO_DATA_CMD_SHIFT);
        uint16_t out_val = (uint16_t)(val & 0xFFFFU);
        if (is_c22 && reg < 32U) {
            if (cmd == XGMAC_MDIO_DATA_CMD_WRITE)
                hw->mdio_c22_regs[phy][reg] = out_val;
            else if (cmd == XGMAC_MDIO_DATA_CMD_READ)
                out_val = hw->mdio_c22_regs[phy][reg];
        } else if (!is_c22) {
            if (cmd == XGMAC_MDIO_DATA_CMD_WRITE)
                hw->mdio_c45_last_val = out_val;
            else if (cmd == XGMAC_MDIO_DATA_CMD_READ)
                out_val = hw->mdio_c45_last_val;
        }
        hw->regs[off / 4U] = (val & ~XGMAC_MDIO_DATA_BUSY & ~0xFFFFU) | (uint32_t)out_val;
        return;
    }

    hw->regs[off / 4U] = val;
    if (off == XGMAC_DMA_CH_TX_CONTROL(0) || off == XGMAC_DMA_CH_RX_CONTROL(0)) {
        if (hw->stop_stuck)
            hw->regs[XGMAC_DMA_DEBUG_STATUS0 / 4U] = 0x00000101U;
        else
            hw->regs[XGMAC_DMA_DEBUG_STATUS0 / 4U] = 0U;
    }
}

static int fake_dma_alloc(void *ctx, void **va_out, uint64_t *pa_out)
{
    struct fake_xgmac_hw *hw = (struct fake_xgmac_hw *)ctx;
    void *mem = calloc(1U, 4096U);
    if (!mem)
        return -ENOMEM;
    uint64_t pa = hw->next_pa;
    hw->next_pa += 0x1000ULL;
    if (hw->page_total < 256U) {
        hw->pages_va[hw->page_total] = mem;
        hw->pages_pa[hw->page_total] = pa;
        hw->page_total++;
    }
    hw->alloc_count++;
    *va_out = mem;
    *pa_out = pa;
    return 0;
}

static void fake_dma_free(void *ctx, void *va, uint64_t pa)
{
    struct fake_xgmac_hw *hw = (struct fake_xgmac_hw *)ctx;
    (void)pa;
    hw->free_count++;
    free(va);
}

static void fake_dma_sync(void *ctx, void *va, size_t len, enum dwxgmac_dma_sync_dir dir)
{
    struct fake_xgmac_hw *hw = (struct fake_xgmac_hw *)ctx;
    (void)va;
    (void)len;
    if (dir == DWXGMAC_DMA_TO_DEVICE)
        hw->sync_to_dev++;
    else if (dir == DWXGMAC_DMA_FROM_DEVICE_PREPARE)
        hw->sync_from_prep++;
    else
        hw->sync_from_done++;
}

static uint64_t fake_xlat(void *ctx, uint64_t pa)
{
    (void)ctx;
    return pa + FAKE_TAMAP_OFFSET;
}

static void fake_udelay(void *ctx, uint32_t us)
{
    (void)ctx;
    (void)us;
}

static uint64_t fake_now_ms(void *ctx)
{
    struct fake_xgmac_hw *hw = (struct fake_xgmac_hw *)ctx;
    return hw->now_ms_val;
}

static void fake_link_poll(void *ctx, struct dwxgmac_dev *mac)
{
    struct fake_xgmac_hw *hw = (struct fake_xgmac_hw *)ctx;
    (void)mac;
    hw->link_poll_calls++;
}

static const struct dwxgmac_platform_ops s_fake_ops = {
    .reg_read32 = fake_r32,
    .reg_write32 = fake_w32,
    .dma_alloc_page = fake_dma_alloc,
    .dma_free_page = fake_dma_free,
    .dma_sync = fake_dma_sync,
    .dma_addr_xlat = fake_xlat,
    .udelay = fake_udelay,
    .now_ms = fake_now_ms,
    .link_poll = fake_link_poll,
};

static void *lookup_va_by_dma(const struct fake_xgmac_hw *hw, uint64_t dma_addr)
{
    uint64_t pa = dma_addr - FAKE_TAMAP_OFFSET;
    uint64_t page_pa = pa & ~0xFFFULL;
    uint64_t off = pa & 0xFFFULL;
    for (uint32_t i = 0U; i < hw->page_total; i++) {
        if (hw->pages_pa[i] == page_pa)
            return (uint8_t *)hw->pages_va[i] + off;
    }
    return NULL;
}

static void hw_init_default(struct fake_xgmac_hw *hw)
{
    memset(hw, 0, sizeof(*hw));
    hw->next_pa = 0x80000000ULL;
    hw->now_ms_val = 1000ULL;
    net_device_init();
}

static void test_init_registers_and_tamap(void)
{
    struct fake_xgmac_hw hw;
    hw_init_default(&hw);

    struct dwxgmac_config cfg = {
        .name = "xg0",
        .mac = { 0x02U, 0x11U, 0x22U, 0x33U, 0x44U, 0x55U },
        .dcache_line_size = 64U,
        .ops = &s_fake_ops,
        .ops_ctx = &hw,
    };

    struct dwxgmac_dev *mac = NULL;
    assert_eq(0, dwxgmac_init(&mac, &cfg));
    assert_true(mac != NULL);

    /* Verify critical XGMAC v3.01a registers */
    assert_eq(XGMAC_RXQ_CTRL0_RXQ0EN_DCB, hw.regs[XGMAC_RXQ_CTRL0 / 4U]);
    assert_eq(0U, hw.regs[XGMAC_INT_EN / 4U]);
    assert_eq(0U, hw.regs[XGMAC_DMA_CH_INT_EN(0) / 4U]);
    assert_eq((DWXGMAC_RING_SIZE - 1U) | XGMAC_DMA_CH_RX_OWRQ_3,
              hw.regs[XGMAC_DMA_CH_RxDESC_RING_LEN(0) / 4U]);
    assert_eq(XGMAC_DMA_CH_RX_PBL_8 | (DWXGMAC_BUF_SIZE << 1) | XGMAC_DMA_CH_RX_SR,
              hw.regs[XGMAC_DMA_CH_RX_CONTROL(0) / 4U]);

    /* Verify TAMAP +0x10_0000_0000ULL high 32 bits in ring base registers */
    uint64_t rx_ring_dma = ((uint64_t)hw.regs[XGMAC_DMA_CH_RxDESC_HADDR(0) / 4U] << 32) |
                           (uint64_t)hw.regs[XGMAC_DMA_CH_RxDESC_LADDR(0) / 4U];
    assert_eq(0x80000000ULL + FAKE_TAMAP_OFFSET, rx_ring_dma);

    /* Verify initial RX sentinel: 0..59 OWN=1, 60..63 OWN=0, tail=&desc[60] */
    struct dwxgmac_desc *rx_ring = (struct dwxgmac_desc *)lookup_va_by_dma(&hw, rx_ring_dma);
    assert_true(rx_ring != NULL);
    for (uint32_t i = 0U; i < 60U; i++)
        assert_true((rx_ring[i].des3 & XGMAC_RDES3_OWN) != 0U);
    for (uint32_t i = 60U; i < 64U; i++)
        assert_eq(0U, rx_ring[i].des3 & XGMAC_RDES3_OWN);
    assert_eq((uint32_t)((rx_ring_dma + 60U * 16U) & 0xFFFFFFFFULL),
              hw.regs[XGMAC_DMA_CH_RxDESC_TAIL_LPTR(0) / 4U]);

    assert_eq(0, dwxgmac_stop(mac));
    assert_eq(hw.alloc_count, hw.free_count);
    free(mac);
}

static void test_rx_sentinel_rotation_wraparound(void)
{
    struct fake_xgmac_hw hw;
    hw_init_default(&hw);

    struct dwxgmac_config cfg = {
        .name = "xg1",
        .mac = { 0x02U, 0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU },
        .dcache_line_size = 64U,
        .ops = &s_fake_ops,
        .ops_ctx = &hw,
    };

    struct dwxgmac_dev *mac = NULL;
    assert_eq(0, dwxgmac_init(&mac, &cfg));
    struct net_device *ndev = dwxgmac_netdev(mac);

    uint64_t rx_ring_dma = ((uint64_t)hw.regs[XGMAC_DMA_CH_RxDESC_HADDR(0) / 4U] << 32) |
                           (uint64_t)hw.regs[XGMAC_DMA_CH_RxDESC_LADDR(0) / 4U];
    struct dwxgmac_desc *rx_ring = (struct dwxgmac_desc *)lookup_va_by_dma(&hw, rx_ring_dma);
    assert_true(rx_ring != NULL);

    /* Simulate 140 incoming packets (> 2 full 64-slot wraparounds) */
    uint32_t hw_idx = 0U;
    for (uint32_t pkt = 0U; pkt < 140U; pkt++) {
        assert_true((rx_ring[hw_idx].des3 & XGMAC_RDES3_OWN) != 0U);
        uint64_t buf_dma = ((uint64_t)rx_ring[hw_idx].des1 << 32) | (uint64_t)rx_ring[hw_idx].des0;
        uint8_t *buf = (uint8_t *)lookup_va_by_dma(&hw, buf_dma);
        assert_true(buf != NULL);
        memset(buf, (int)(pkt & 0xFFU), 64U);
        rx_ring[hw_idx].des3 = XGMAC_RDES3_FD | XGMAC_RDES3_LD | 64U; /* OWN cleared by DMA */
        hw_idx = (hw_idx + 1U) & DWXGMAC_RING_MASK;

        unsigned n = ndev->ops->poll_rx(ndev, 4U);
        assert_eq(1U, n);

        /* Verify sentinel line always has 4 descriptors with OWN=0 */
        uint32_t tail_off = (hw.regs[XGMAC_DMA_CH_RxDESC_TAIL_LPTR(0) / 4U] -
                             (uint32_t)(rx_ring_dma & 0xFFFFFFFFULL)) / 16U;
        assert_eq(0U, tail_off & 3U);
        for (uint32_t s = 0U; s < 4U; s++)
            assert_eq(0U, rx_ring[(tail_off + s) & DWXGMAC_RING_MASK].des3 & XGMAC_RDES3_OWN);
    }

    const struct dwxgmac_stats *st = dwxgmac_get_stats(mac);
    assert_eq(140ULL, st->rx_packets);
    assert_eq(35U, st->rx_refills); /* 140 / 4 = 35 line rotations */

    assert_eq(0, dwxgmac_stop(mac));
    free(mac);
}

static void test_tx_cache_line_isolation_and_reclaim(void)
{
    struct fake_xgmac_hw hw;
    hw_init_default(&hw);

    struct dwxgmac_config cfg = {
        .name = "xg2",
        .mac = { 0x02U, 0x01U, 0x02U, 0x03U, 0x04U, 0x05U },
        .dcache_line_size = 64U,
        .ops = &s_fake_ops,
        .ops_ctx = &hw,
    };

    struct dwxgmac_dev *mac = NULL;
    assert_eq(0, dwxgmac_init(&mac, &cfg));
    struct net_device *ndev = dwxgmac_netdev(mac);

    uint64_t tx_ring_dma = ((uint64_t)hw.regs[XGMAC_DMA_CH_TxDESC_HADDR(0) / 4U] << 32) |
                           (uint64_t)hw.regs[XGMAC_DMA_CH_TxDESC_LADDR(0) / 4U];
    struct dwxgmac_desc *tx_ring = (struct dwxgmac_desc *)lookup_va_by_dma(&hw, tx_ring_dma);
    assert_true(tx_ring != NULL);

    struct pbuf *p = fake_pbuf_alloc(64U);
    assert_true(p != NULL);
    memset(p->payload, 0x5A, 64U);

    /* First TX into slot 0 (line 0) succeeds */
    assert_eq(0, ndev->ops->xmit(ndev, p));
    assert_true((tx_ring[0].des3 & XGMAC_TDES3_OWN) != 0U);

    /* Second TX into slot 1 (same 64 B line 0) MUST return -EBUSY while slot 0 is DMA-owned */
    assert_eq(-EBUSY, ndev->ops->xmit(ndev, p));

    /* DMA finishes slot 0 */
    tx_ring[0].des3 &= ~XGMAC_TDES3_OWN;

    /* Next TX reclaims slot 0 and succeeds into slot 1 */
    assert_eq(0, ndev->ops->xmit(ndev, p));
    assert_true((tx_ring[1].des3 & XGMAC_TDES3_OWN) != 0U);

    pbuf_free(p);
    assert_eq(0, dwxgmac_stop(mac));
    free(mac);
}

static void test_mdio_c22_c45_and_saddr(void)
{
    struct fake_xgmac_hw hw;
    hw_init_default(&hw);
    hw.mdio_c22_regs[0x1C][0x02] = 0x004DU;
    hw.mdio_c22_regs[0x1C][0x03] = 0xD101U;

    struct dwxgmac_config cfg = {
        .name = "xg3",
        .mac = { 0x02U, 0x10U, 0x20U, 0x30U, 0x40U, 0x50U },
        .dcache_line_size = 64U,
        .ops = &s_fake_ops,
        .ops_ctx = &hw,
    };

    struct dwxgmac_dev *mac = NULL;
    assert_eq(0, dwxgmac_init(&mac, &cfg));

    /* Clause 22 read */
    assert_eq(0x004D, dwxgmac_mdio_read_c22(mac, 0x1CU, 0x02U));
    assert_true((hw.last_mdio_data & XGMAC_MDIO_DATA_SADDR) != 0U);
    assert_true((hw.last_mdio_c22p & (1U << 0x1CU)) != 0U);

    /* Clause 22 write + readback */
    assert_eq(0, dwxgmac_mdio_write_c22(mac, 0x1CU, 0x10U, 0x1234U));
    assert_eq(0x1234, dwxgmac_mdio_read_c22(mac, 0x1CU, 0x10U));

    /* Clause 45 write + readback (C22P bit cleared) */
    assert_eq(0, dwxgmac_mdio_write_c45(mac, 0x1CU, 0x07U, 0x0020U, 0xABCDU));
    assert_eq(0U, hw.last_mdio_c22p & (1U << 0x1CU));
    assert_true((hw.last_mdio_data & XGMAC_MDIO_DATA_SADDR) != 0U);
    assert_eq(0xABCD, dwxgmac_mdio_read_c45(mac, 0x1CU, 0x07U, 0x0020U));

    assert_eq(0, dwxgmac_stop(mac));
    free(mac);
}

static void test_stop_unsafe_and_swr_timeout(void)
{
    struct fake_xgmac_hw hw;
    hw_init_default(&hw);
    hw.swr_stuck = true;

    struct dwxgmac_config cfg = {
        .name = "xg4",
        .mac = { 0x02U, 0x33U, 0x44U, 0x55U, 0x66U, 0x77U },
        .dcache_line_size = 64U,
        .ops = &s_fake_ops,
        .ops_ctx = &hw,
    };

    struct dwxgmac_dev *mac = NULL;
    assert_eq(-ETIMEDOUT, dwxgmac_init(&mac, &cfg));
    assert_true(mac == NULL);

    /* Now test stuck DMA on stop -> DEVICE_UNSAFE and DMA pages retained */
    hw_init_default(&hw);
    hw.stop_stuck = true;
    assert_eq(0, dwxgmac_init(&mac, &cfg));
    uint32_t allocs = hw.alloc_count;
    assert_true(allocs == 66U);
    assert_eq(DEVICE_UNSAFE, dwxgmac_stop(mac));
    assert_eq(0U, hw.free_count);

    /* Free leaked test pages manually so host test stays clean */
    for (uint32_t i = 0U; i < hw.page_total; i++)
        free(hw.pages_va[i]);
    free(mac);
}

TEST_LIST_BEGIN
    TEST_ENTRY(test_init_registers_and_tamap),
    TEST_ENTRY(test_rx_sentinel_rotation_wraparound),
    TEST_ENTRY(test_tx_cache_line_isolation_and_reclaim),
    TEST_ENTRY(test_mdio_c22_c45_and_saddr),
    TEST_ENTRY(test_stop_unsafe_and_swr_timeout),
TEST_LIST_END

int main(void)
{
    RUN_ALL_TESTS();
    return (__test_stats.failed == 0) ? 0 : 1;
}
