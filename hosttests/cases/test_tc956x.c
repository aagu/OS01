/* @os01-test
 * id: test_tc956x
 * layer: host
 * subsystem: net
 * timing: strict
 * tier: pr
 * link: tc956x
 * scenarios: [net.driver.tc956x]
 */
#include "test_framework.h"
#include <driver/tc956x_net.h>
#include <driver/dwxgmac.h>
#include <net/device.h>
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

struct fake_tc956x_hw {
    uint32_t bar0[0x1000U / 4U];
    uint32_t bar4[0x54000U / 4U];

    /* Event sequence tracking */
    uint32_t seq;
    uint32_t emac_ctl_seq[2];
    uint32_t pma_first_seq[2];
    uint32_t xpcs_unreset_seq[2];
    uint32_t gpio_low_seq[2];
    uint32_t gpio_high_seq[2];
    bool gpio_en_out[2];

    /* XPCS indirect register bank per port (MMD 0x1F) */
    uint32_t xpcs_vp[2];
    uint16_t xpcs_bmcr[2];
    uint16_t xpcs_dig_ctrl1[2];
    uint16_t xpcs_an_ctrl[2];
    uint16_t xpcs_an_intr_sts[2];
    bool xpcs_an_intr_cleared[2];

    /* QCA8081 MDIO mock per port */
    uint16_t phy_regs[2][32][32];

    /* DMA page tracking */
    uint64_t next_pa;
    uint32_t alloc_count;
    uint32_t free_count;
};

static uint32_t tc_fake_bar0_r32(void *ctx, uint32_t off)
{
    struct fake_tc956x_hw *hw = (struct fake_tc956x_hw *)ctx;
    if (off >= sizeof(hw->bar0))
        return 0U;
    return hw->bar0[off / 4U];
}

static void tc_fake_bar0_w32(void *ctx, uint32_t off, uint32_t val)
{
    struct fake_tc956x_hw *hw = (struct fake_tc956x_hw *)ctx;
    if (off >= sizeof(hw->bar0))
        return;
    hw->bar0[off / 4U] = val;
}

static uint32_t tc_fake_bar4_r32(void *ctx, uint32_t off)
{
    struct fake_tc956x_hw *hw = (struct fake_tc956x_hw *)ctx;
    if (off >= sizeof(hw->bar4))
        return 0U;

    /* XPCS indirect read */
    for (uint32_t p = 0U; p < 2U; p++) {
        uint32_t xb = TC956X_DWMAC_BASE(p) + TC956X_XPCS_OFF;
        if (off >= xb && off < xb + 0x400U && off != xb + TC956X_XPCS_VIEWPORT_SEL) {
            uint32_t csr = (hw->xpcs_vp[p] << 8) | ((off - xb) >> 2);
            uint16_t reg = (uint16_t)(csr & 0xFFFFU);
            if (reg == XPCS_MII_BMCR)
                return hw->xpcs_bmcr[p];
            if (reg == XPCS_VR_MII_DIG_CTRL1)
                return hw->xpcs_dig_ctrl1[p];
            if (reg == XPCS_VR_MII_AN_CTRL)
                return hw->xpcs_an_ctrl[p];
            if (reg == XPCS_VR_MII_AN_INTR_STS)
                return hw->xpcs_an_intr_sts[p];
            return 0U;
        }
    }
    return hw->bar4[off / 4U];
}

static void tc_fake_bar4_w32(void *ctx, uint32_t off, uint32_t val)
{
    struct fake_tc956x_hw *hw = (struct fake_tc956x_hw *)ctx;
    if (off >= sizeof(hw->bar4))
        return;

    /* Track EMAC_CTL writes */
    for (uint32_t p = 0U; p < 2U; p++) {
        if (off == TC956X_EMAC_CTL(p)) {
            if (hw->emac_ctl_seq[p] == 0U)
                hw->emac_ctl_seq[p] = ++hw->seq;
            hw->bar4[off / 4U] = val | TC956X_EMAC_CTL_INIT_DONE;
            return;
        }
    }

    /* Track RSTCTRL0/1 XPCS release */
    if (off == TC956X_RSTCTRL0 && (val & TC956X_MAC_RST_XPCS) == 0U &&
        hw->xpcs_unreset_seq[0] == 0U && hw->pma_first_seq[0] != 0U) {
        hw->xpcs_unreset_seq[0] = ++hw->seq;
    }
    if (off == TC956X_RSTCTRL1 && (val & TC956X_MAC_RST_XPCS) == 0U &&
        hw->xpcs_unreset_seq[1] == 0U && hw->pma_first_seq[1] != 0U) {
        hw->xpcs_unreset_seq[1] = ++hw->seq;
    }

    /* Track GPIO EN0 / OUT0 */
    if (off == TC956X_GPIO_EN0) {
        if ((val & 1U) == 0U) hw->gpio_en_out[0] = true;
        if ((val & 2U) == 0U) hw->gpio_en_out[1] = true;
    }
    if (off == TC956X_GPIO_OUT0) {
        for (uint32_t p = 0U; p < 2U; p++) {
            uint32_t bit = 1U << p;
            if ((val & bit) == 0U && hw->gpio_low_seq[p] == 0U && hw->gpio_en_out[p])
                hw->gpio_low_seq[p] = ++hw->seq;
            if ((val & bit) != 0U && hw->gpio_low_seq[p] != 0U && hw->gpio_high_seq[p] == 0U)
                hw->gpio_high_seq[p] = ++hw->seq;
        }
    }

    /* Track PMATOP, XPCS, and XGMAC per-port registers */
    for (uint32_t p = 0U; p < 2U; p++) {
        uint32_t mac_base = TC956X_DWMAC_BASE(p);
        uint32_t xpcs_base = mac_base + TC956X_XPCS_OFF;
        uint32_t pma_base = mac_base + TC956X_PMATOP_OFF;

        if (off >= pma_base && off < pma_base + 0x2000U) {
            if (hw->pma_first_seq[p] == 0U)
                hw->pma_first_seq[p] = ++hw->seq;
            hw->bar4[off / 4U] = val;
            return;
        }
        if (off == xpcs_base + TC956X_XPCS_VIEWPORT_SEL) {
            hw->xpcs_vp[p] = val;
            return;
        }
        if (off >= xpcs_base && off < xpcs_base + 0x400U) {
            uint32_t csr = (hw->xpcs_vp[p] << 8) | ((off - xpcs_base) >> 2);
            uint16_t reg = (uint16_t)(csr & 0xFFFFU);
            if (reg == XPCS_MII_BMCR)
                hw->xpcs_bmcr[p] = (uint16_t)val;
            else if (reg == XPCS_VR_MII_DIG_CTRL1)
                hw->xpcs_dig_ctrl1[p] = (uint16_t)val;
            else if (reg == XPCS_VR_MII_AN_CTRL)
                hw->xpcs_an_ctrl[p] = (uint16_t)val;
            else if (reg == XPCS_VR_MII_AN_INTR_STS) {
                hw->xpcs_an_intr_sts[p] = (uint16_t)val;
                if (val == 0U)
                    hw->xpcs_an_intr_cleared[p] = true;
            }
            return;
        }
        if (off == mac_base + XGMAC_DMA_MODE && (val & XGMAC_DMA_MODE_SWR) != 0U) {
            hw->bar4[off / 4U] = val & ~XGMAC_DMA_MODE_SWR;
            return;
        }
        if (off == mac_base + XGMAC_MDIO_DATA && (val & XGMAC_MDIO_DATA_BUSY) != 0U) {
            uint32_t addr = hw->bar4[(mac_base + XGMAC_MDIO_ADDR) / 4U];
            uint8_t phy = (uint8_t)((addr >> XGMAC_MDIO_ADDR_PA_SHIFT) & 0x1FU);
            uint8_t reg = (uint8_t)(addr & 0x1FU);
            uint32_t cmd = val & (3U << XGMAC_MDIO_DATA_CMD_SHIFT);
            uint16_t out = (uint16_t)(val & 0xFFFFU);
            if (cmd == XGMAC_MDIO_DATA_CMD_WRITE)
                hw->phy_regs[p][phy][reg] = out;
            else if (cmd == XGMAC_MDIO_DATA_CMD_READ)
                out = hw->phy_regs[p][phy][reg];
            hw->bar4[off / 4U] = (val & ~XGMAC_MDIO_DATA_BUSY & ~0xFFFFU) | (uint32_t)out;
            return;
        }
    }

    hw->bar4[off / 4U] = val;
}

static int tc_fake_dma_alloc(void *ctx, void **va_out, uint64_t *pa_out)
{
    struct fake_tc956x_hw *hw = (struct fake_tc956x_hw *)ctx;
    void *mem = calloc(1U, 4096U);
    if (!mem)
        return -ENOMEM;
    *va_out = mem;
    *pa_out = hw->next_pa;
    hw->next_pa += 0x1000ULL;
    hw->alloc_count++;
    return 0;
}

static void tc_fake_dma_free(void *ctx, void *va, uint64_t pa)
{
    struct fake_tc956x_hw *hw = (struct fake_tc956x_hw *)ctx;
    (void)pa;
    hw->free_count++;
    free(va);
}

static void tc_fake_udelay(void *ctx, uint32_t us) { (void)ctx; (void)us; }
static uint64_t tc_fake_now_ms(void *ctx) { (void)ctx; return 1000ULL; }

static const struct tc956x_bus_ops s_fake_bus_ops = {
    .bar0_read32 = tc_fake_bar0_r32,
    .bar0_write32 = tc_fake_bar0_w32,
    .bar4_read32 = tc_fake_bar4_r32,
    .bar4_write32 = tc_fake_bar4_w32,
    .dma_alloc_page = tc_fake_dma_alloc,
    .dma_free_page = tc_fake_dma_free,
    .dma_sync = NULL,
    .udelay = tc_fake_udelay,
    .now_ms = tc_fake_now_ms,
};

static void tc_hw_init(struct fake_tc956x_hw *hw)
{
    memset(hw, 0, sizeof(*hw));
    hw->next_pa = 0x80000000ULL;
    hw->bar4[TC956X_NCID / 4U] = 0x00000001U;
    hw->bar4[TC956X_GPIO_EN0 / 4U] = 0xFFFFFFFFU;
    hw->bar4[TC956X_GPIO_OUT0 / 4U] = 0xFFFFFFFFU;
    hw->bar4[TC956X_RSTCTRL0 / 4U] = 0xFFFFFFFFU;
    hw->bar4[TC956X_RSTCTRL1 / 4U] = 0xFFFFFFFFU;

    /* Populate QCA8081 at default address 0x1c on both ports, 1000M full-duplex */
    for (uint32_t p = 0U; p < 2U; p++) {
        hw->phy_regs[p][QCA8081_DEFAULT_PHY_ADDR][QCA8081_MII_PHYSID1] = QCA8081_PHYID1;
        hw->phy_regs[p][QCA8081_DEFAULT_PHY_ADDR][QCA8081_MII_PHYSID2] = 0xD101U;
        hw->phy_regs[p][QCA8081_DEFAULT_PHY_ADDR][QCA8081_MII_BMSR] = QCA8081_BMSR_LSTATUS;
        hw->phy_regs[p][QCA8081_DEFAULT_PHY_ADDR][QCA8081_SPEC_STATUS] =
            QCA8081_SS_LINK | QCA8081_SS_RESOLVED | QCA8081_SS_DUPLEX |
            (QCA8081_SS_SPEED_1000M << QCA8081_SS_SPEED_SHIFT);
    }
    net_device_init();
    tc956x_reset_chip_registry_for_test();
}

static void test_pf1_before_pf0_rejected(void)
{
    struct fake_tc956x_hw *hw = (struct fake_tc956x_hw *)calloc(1U, sizeof(*hw));
    assert_true(hw != NULL);
    tc_hw_init(hw);

    struct tc956x_port_config cfg = {
        .domain = 0U, .bus = 5U, .slot = 0U, .fn = 1U,
        .dcache_line_size = 64U,
        .ops = &s_fake_bus_ops,
        .ops_ctx = hw,
    };
    struct tc956x_port *port1 = NULL;
    assert_eq(-ENODEV, tc956x_probe_port(&port1, &cfg));
    assert_true(port1 == NULL);
    free(hw);
}

static void test_pf0_pf1_tamap_quirk_gpio_and_speed_switch(void)
{
    struct fake_tc956x_hw *hw = (struct fake_tc956x_hw *)calloc(1U, sizeof(*hw));
    assert_true(hw != NULL);
    tc_hw_init(hw);

    struct tc956x_port_config cfg0 = {
        .domain = 0U, .bus = 5U, .slot = 0U, .fn = 0U,
        .dcache_line_size = 64U,
        .ops = &s_fake_bus_ops,
        .ops_ctx = hw,
    };
    struct tc956x_port *port0 = NULL;
    assert_eq(0, tc956x_probe_port(&port0, &cfg0));
    assert_true(port0 != NULL);

    /* 1. Verify BAR0 TAMAP Entry 0 = 64 GiB at 0x10_0000_0000 -> 0x0, Entries 1..3 cleared */
    uint32_t b0 = TC956X_ATR_AXI4_SLV0_BASE;
    assert_eq((TC956X_ATR_SIZE_64G << TC956X_ATR_SIZE_SHIFT) | TC956X_ATR_IMPL,
              hw->bar0[(b0 + TC956X_ATR_SRC_ADDR_PARAM) / 4U]);
    assert_eq(0x10U, hw->bar0[(b0 + TC956X_ATR_SRC_ADDR_UPPER) / 4U]);
    assert_eq(0U, hw->bar0[(b0 + TC956X_ATR_TRSL_ADDR_LOWER) / 4U]);
    assert_eq(0U, hw->bar0[(b0 + TC956X_ATR_TRSL_ADDR_UPPER) / 4U]);
    for (uint32_t i = 1U; i < TC956X_ATR_ENTRY_COUNT; i++) {
        uint32_t bi = b0 + i * TC956X_ATR_ENTRY_STRIDE;
        assert_eq(0U, hw->bar0[(bi + TC956X_ATR_SRC_ADDR_PARAM) / 4U]);
    }

    /* 2. Verify Dragon Q8B 1G quirk ordering: EMAC_CTL BEFORE PMATOP BEFORE XPCS unreset */
    assert_true(hw->emac_ctl_seq[0] > 0U);
    assert_true(hw->pma_first_seq[0] > hw->emac_ctl_seq[0]);
    assert_true(hw->xpcs_unreset_seq[0] > hw->pma_first_seq[0]);

    /* 3. Verify GPIO 0 active-low reset sequence */
    assert_true(hw->gpio_en_out[0]);
    assert_true(hw->gpio_low_seq[0] > 0U);
    assert_true(hw->gpio_high_seq[0] > hw->gpio_low_seq[0]);

    /* 4. Verify initial XPCS SGMII registers & QCA8081 1000M link up */
    assert_eq(QCA8081_DEFAULT_PHY_ADDR, tc956x_port_phy_addr(port0));
    assert_true(tc956x_port_link_up(port0));
    assert_eq(1000U, tc956x_port_speed(port0));
    assert_eq(XPCS_AN_CTRL_PCS_SGMII, hw->xpcs_an_ctrl[0] & (XPCS_AN_CTRL_PCS_MODE_MASK | XPCS_AN_CTRL_TX_CONFIG));
    assert_true((hw->xpcs_dig_ctrl1[0] & XPCS_DIG_CTRL1_MAC_AUTO_SW) != 0U);
    assert_eq(0U, hw->xpcs_dig_ctrl1[0] & XPCS_DIG_CTRL1_2G5_EN);
    assert_true(hw->xpcs_an_intr_cleared[0]);
    assert_true((hw->xpcs_bmcr[0] & XPCS_BMCR_ANENABLE) != 0U);

    /* 5. Dynamic switch to 2500M (QCA8081 bits[9:7] = 4) -> XPCS 2500BASE-X + EMAC_CTL SP_SEL=4 */
    hw->phy_regs[0][QCA8081_DEFAULT_PHY_ADDR][QCA8081_SPEC_STATUS] =
        QCA8081_SS_LINK | QCA8081_SS_RESOLVED | QCA8081_SS_DUPLEX |
        (QCA8081_SS_SPEED_2500M << QCA8081_SS_SPEED_SHIFT);
    tc956x_poll_link(port0);

    assert_eq(2500U, tc956x_port_speed(port0));
    assert_eq(TC956X_EMAC_CTL_SP_2500M, hw->bar4[TC956X_EMAC_CTL(0) / 4U] & TC956X_EMAC_CTL_SP_MASK);
    assert_true((hw->xpcs_dig_ctrl1[0] & XPCS_DIG_CTRL1_2G5_EN) != 0U);
    assert_eq(0U, hw->xpcs_dig_ctrl1[0] & XPCS_DIG_CTRL1_MAC_AUTO_SW);
    assert_eq(0U, hw->xpcs_bmcr[0] & (XPCS_BMCR_ANENABLE | XPCS_BMCR_SPEED100));
    assert_true((hw->xpcs_bmcr[0] & XPCS_BMCR_SPEED1000) != 0U);
    assert_eq(XGMAC_TX_CONFIG_SS_2500,
              hw->bar4[(TC956X_DWMAC_BASE(0) + XGMAC_TX_CONFIG) / 4U] & XGMAC_TX_CONFIG_SS_MASK);

    /* 6. Now probe PF1 (port 1) after PF0 -> succeeds with GPIO 1 and EMAC1 */
    struct tc956x_port_config cfg1 = cfg0;
    cfg1.fn = 1U;
    struct tc956x_port *port1 = NULL;
    assert_eq(0, tc956x_probe_port(&port1, &cfg1));
    assert_true(port1 != NULL);
    assert_true(hw->gpio_en_out[1]);
    assert_true(hw->gpio_high_seq[1] > hw->gpio_low_seq[1]);
    assert_true(tc956x_port_link_up(port1));
    assert_eq(1000U, tc956x_port_speed(port1));

    assert_eq(0, tc956x_remove_port(port1));
    assert_eq(0, tc956x_remove_port(port0));
    assert_eq(hw->alloc_count, hw->free_count);
    free(hw);
}

TEST_LIST_BEGIN
    TEST_ENTRY(test_pf1_before_pf0_rejected),
    TEST_ENTRY(test_pf0_pf1_tamap_quirk_gpio_and_speed_switch),
TEST_LIST_END

int main(void)
{
    RUN_ALL_TESTS();
    return (__test_stats.failed == 0) ? 0 : 1;
}
