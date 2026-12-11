/* kernel/driver/tc956x_net.c — Qualcomm QPS615 / Toshiba TC9564 (TC956x) PCIe NIC driver */
#include <driver/tc956x_net.h>
#include <driver/dwxgmac.h>
#include <net/device.h>
#include <device/device.h>
#include <arch/cache.h>
#include <errno.h>
#include <log/log.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef OS01_HOST_TEST
#include <arch/io.h>
#include <arch/pci.h>
#include <bus/pci/pci.h>
#include <bus/pci/driver.h>
#include <memory/memory.h>
#include <memory/pmm.h>
#include <time/delay.h>
#include <time/timekeeping.h>
#endif

#define TC956X_MAX_CHIPS            4U
#define TC956X_PMA_TIMEOUT_US       50000U
#define TC956X_GPIO_RESET_LOW_US    15000U
#define TC956X_GPIO_RESET_WAIT_US   70000U
#define TC956X_DMA_LIMIT_PA         (1ULL << 36) /* 64 GiB TAMAP window */

struct tc956x_chip {
    bool in_use;
    bool pf0_ready;
    uint16_t domain;
    uint8_t bus;
    uint8_t slot;
    uint8_t active_ports;
    uint8_t rev_id;
    struct tc956x_bus_ops sfr0_ops;
    void *sfr0_ctx;
};

struct tc956x_port {
    struct tc956x_bus_ops ops;
    void *ops_ctx;
    struct tc956x_chip *chip;
    struct dwxgmac_dev *mac;
    uint32_t port_idx;
    uint8_t phy_addr;
    bool phy_found;
    uint32_t speed_mbps;
    bool full_duplex;
    bool link_up;
};

static struct tc956x_chip s_tc956x_chips[TC956X_MAX_CHIPS];

#ifdef OS01_HOST_TEST
void tc956x_reset_chip_registry_for_test(void)
{
    memset(s_tc956x_chips, 0, sizeof(s_tc956x_chips));
}
#endif

/* ── MMIO Helpers ──────────────────────────────────────────────────────── */

static inline uint32_t tc_b0_r32(const struct tc956x_port *p, uint32_t off)
{
    return p->ops.bar0_read32(p->ops_ctx, off);
}

static inline void tc_b0_w32(const struct tc956x_port *p, uint32_t off, uint32_t val)
{
    p->ops.bar0_write32(p->ops_ctx, off, val);
}

static inline uint32_t tc_b4_r32(const struct tc956x_port *p, uint32_t off)
{
    return p->ops.bar4_read32(p->ops_ctx, off);
}

static inline void tc_b4_w32(const struct tc956x_port *p, uint32_t off, uint32_t val)
{
    p->ops.bar4_write32(p->ops_ctx, off, val);
}

/* Global clock/reset (0x1000..0x1010) and GPIO (0x1200..0x1214) live on PF0 BAR4 */
static inline uint32_t tc_sfr0_r32(const struct tc956x_port *p, uint32_t off)
{
    if (p->chip && p->chip->sfr0_ops.bar4_read32)
        return p->chip->sfr0_ops.bar4_read32(p->chip->sfr0_ctx, off);
    return tc_b4_r32(p, off);
}

static inline void tc_sfr0_w32(const struct tc956x_port *p, uint32_t off, uint32_t val)
{
    if (p->chip && p->chip->sfr0_ops.bar4_write32) {
        p->chip->sfr0_ops.bar4_write32(p->chip->sfr0_ctx, off, val);
        return;
    }
    tc_b4_w32(p, off, val);
}

static inline void tc_udelay(const struct tc956x_port *p, uint32_t us)
{
    if (p->ops.udelay)
        p->ops.udelay(p->ops_ctx, us);
}

/* ── Shared Chip Table (PF0 -> PF1 Coordination) ───────────────────────── */

static struct tc956x_chip *tc_find_chip(uint16_t domain, uint8_t bus, uint8_t slot)
{
    for (uint32_t i = 0U; i < TC956X_MAX_CHIPS; i++) {
        if (s_tc956x_chips[i].in_use &&
            s_tc956x_chips[i].domain == domain &&
            s_tc956x_chips[i].bus == bus &&
            s_tc956x_chips[i].slot == slot)
            return &s_tc956x_chips[i];
    }
    return NULL;
}

static struct tc956x_chip *tc_alloc_chip(uint16_t domain, uint8_t bus, uint8_t slot)
{
    struct tc956x_chip *c = tc_find_chip(domain, bus, slot);
    if (c)
        return c;
    for (uint32_t i = 0U; i < TC956X_MAX_CHIPS; i++) {
        if (!s_tc956x_chips[i].in_use) {
            memset(&s_tc956x_chips[i], 0, sizeof(s_tc956x_chips[i]));
            s_tc956x_chips[i].in_use = true;
            s_tc956x_chips[i].domain = domain;
            s_tc956x_chips[i].bus = bus;
            s_tc956x_chips[i].slot = slot;
            return &s_tc956x_chips[i];
        }
    }
    return NULL;
}

/* ── BAR0 TAMAP (64 GiB Inbound Translation: 0x10_0000_0000 -> 0x0) ────── */

static void tc956x_configure_tamap(const struct tc956x_port *p)
{
    uint32_t base0 = TC956X_ATR_AXI4_SLV0_BASE;

    /* Entry 0: AXI 0x0000_0010_0000_0000 -> PCIe 0x0000_0000_0000_0000 (64 GiB) */
    tc_b0_w32(p, base0 + TC956X_ATR_SRC_ADDR_PARAM,
              (TC956X_ATR_SIZE_64G << TC956X_ATR_SIZE_SHIFT) | TC956X_ATR_IMPL);
    tc_b0_w32(p, base0 + TC956X_ATR_SRC_ADDR_UPPER,
              (uint32_t)(TC956X_TAMAP_DMA_OFFSET >> 32));
    tc_b0_w32(p, base0 + TC956X_ATR_TRSL_ADDR_LOWER, 0U);
    tc_b0_w32(p, base0 + TC956X_ATR_TRSL_ADDR_UPPER, 0U);
    tc_b0_w32(p, base0 + TC956X_ATR_TRSL_PARAM, 0U);

    /* Clear entries 1..3 */
    for (uint32_t i = 1U; i < TC956X_ATR_ENTRY_COUNT; i++) {
        uint32_t b = TC956X_ATR_AXI4_SLV0_BASE + i * TC956X_ATR_ENTRY_STRIDE;
        tc_b0_w32(p, b + TC956X_ATR_SRC_ADDR_PARAM, 0U);
        tc_b0_w32(p, b + TC956X_ATR_SRC_ADDR_UPPER, 0U);
        tc_b0_w32(p, b + TC956X_ATR_TRSL_ADDR_LOWER, 0U);
        tc_b0_w32(p, b + TC956X_ATR_TRSL_ADDR_UPPER, 0U);
        tc_b0_w32(p, b + TC956X_ATR_TRSL_PARAM, 0U);
    }
    (void)tc_b0_r32(p, base0 + TC956X_ATR_SRC_ADDR_PARAM);
}

/* ── Chip-Level SFR Initialization (PF0 Only) ──────────────────────────── */

static void tc956x_chip_sfr_init(struct tc956x_port *p)
{
    uint32_t ncid = tc_b4_r32(p, TC956X_NCID);
    p->chip->rev_id = (uint8_t)(ncid & 0xFFU);

    /* NIC_POLL mode: keep MSIGEN clock-gated and in reset instead of writing 0xF000.
     * Also enable chip-level PLL / SGMII / REFCLKO / SRAM clocks in CLKCTRL0 without
     * touching those clock-gate bits in RSTCTRL0. */
    uint32_t clk0 = tc_b4_r32(p, TC956X_CLKCTRL0);
    clk0 |= (TC956X_RST0_SRAM | TC956X_RST0_PLL | TC956X_RST0_SGMII | TC956X_RST0_REFCLKO);
    clk0 &= ~TC956X_RST0_MSIGEN;
    tc_b4_w32(p, TC956X_CLKCTRL0, clk0);

    uint32_t rst0 = tc_b4_r32(p, TC956X_RSTCTRL0);
    rst0 |= TC956X_RST0_MSIGEN;
    tc_b4_w32(p, TC956X_RSTCTRL0, rst0);
    tc_udelay(p, 1000U);
}

/* ── EMAC_CTL & PMATOP Initialization ──────────────────────────────────── */

static uint32_t tc956x_speed_to_sp_sel(uint32_t speed_mbps)
{
    if (speed_mbps == 2500U)
        return TC956X_EMAC_CTL_SP_2500M;
    if (speed_mbps == 100U)
        return TC956X_EMAC_CTL_SP_100M;
    if (speed_mbps == 10U)
        return TC956X_EMAC_CTL_SP_10M;
    return TC956X_EMAC_CTL_SP_1000M;
}

static void tc956x_set_emac_ctl(const struct tc956x_port *p, uint32_t speed_mbps)
{
    uint32_t ctl_off = TC956X_EMAC_CTL(p->port_idx);
    uint32_t val = tc_b4_r32(p, ctl_off);
    val &= ~(TC956X_EMAC_CTL_SP_MASK | (0x3U << 4) | TC956X_EMAC_CTL_INV_SIG_DET);
    val |= tc956x_speed_to_sp_sel(speed_mbps);
    val |= TC956X_EMAC_CTL_PHY_PCS | TC956X_EMAC_CTL_LPIHWCLKEN;
    tc_b4_w32(p, ctl_off, val);
}

static int tc956x_pma_init(const struct tc956x_port *p)
{
    uint32_t rst_off = (p->port_idx == 0U) ? TC956X_RSTCTRL0 : TC956X_RSTCTRL1;
    uint32_t pma_base = TC956X_DWMAC_BASE(p->port_idx) + TC956X_PMATOP_OFF;

    /* Keep PMA in reset while programming PMATOP configuration registers */
    uint32_t rst = tc_sfr0_r32(p, rst_off);
    rst |= TC956X_MAC_RST_PMA;
    tc_sfr0_w32(p, rst_off, rst);
    tc_udelay(p, 10U);

    /* Global CML PM config */
    tc_b4_w32(p, pma_base + TC956X_PMA_CML_GL_PM_CFG0, 0x00000000U);

    /* 5 lane groups: refclk resistor/termination enable (0) + common config */
    for (uint32_t i = 0U; i < TC956X_PMA_LANE_GROUPS; i++) {
        tc_b4_w32(p, pma_base + TC956X_PMA_HWT_REFCK_R_EN(i), 0x00000000U);
        tc_b4_w32(p, pma_base + TC956X_PMA_HWT_REFCK_TERM_EN(i), 0x00000000U);
        tc_b4_w32(p, pma_base + TC956X_PMA_COMM_CFG_0_1(i), TC956X_PMA_COMM_CFG_VAL);
    }

    /* Release PMA reset after PMATOP configuration */
    rst = tc_sfr0_r32(p, rst_off) & ~TC956X_MAC_RST_PMA;
    tc_sfr0_w32(p, rst_off, rst);

    /* Poll EMAC_CTL.EMAC_INIT_DONE (bit 21), guarding against 0xFFFFFFFF */
    uint32_t ctl_off = TC956X_EMAC_CTL(p->port_idx);
    for (uint32_t waited = 0U; waited < TC956X_PMA_TIMEOUT_US; waited += 100U) {
        uint32_t ctl = tc_b4_r32(p, ctl_off);
        if (ctl == 0xFFFFFFFFU)
            return -EIO;
        if ((ctl & TC956X_EMAC_CTL_INIT_DONE) != 0U)
            return 0;
        tc_udelay(p, 100U);
    }
    return -ETIMEDOUT;
}

/* ── Synopsys XPCS Indirect Viewport (EMAC + 0x3A00) ───────────────────── */

static uint16_t tc956x_xpcs_read(const struct tc956x_port *p, uint8_t dev, uint16_t reg)
{
    uint32_t xpcs_base = TC956X_DWMAC_BASE(p->port_idx) + TC956X_XPCS_OFF;
    uint32_t csr = ((uint32_t)dev << 16) | (uint32_t)reg;
    tc_b4_w32(p, xpcs_base + TC956X_XPCS_VIEWPORT_SEL, (csr >> 8) & 0x1FFFU);
    return (uint16_t)(tc_b4_r32(p, xpcs_base + ((csr & 0xFFU) << 2)) & 0xFFFFU);
}

static void tc956x_xpcs_write(const struct tc956x_port *p, uint8_t dev, uint16_t reg, uint16_t val)
{
    uint32_t xpcs_base = TC956X_DWMAC_BASE(p->port_idx) + TC956X_XPCS_OFF;
    uint32_t csr = ((uint32_t)dev << 16) | (uint32_t)reg;
    tc_b4_w32(p, xpcs_base + TC956X_XPCS_VIEWPORT_SEL, (csr >> 8) & 0x1FFFU);
    tc_b4_w32(p, xpcs_base + ((csr & 0xFFU) << 2), (uint32_t)val);
}

static void tc956x_xpcs_select_non_10gr(const struct tc956x_port *p)
{
    uint16_t ctrl2 = tc956x_xpcs_read(p, XPCS_MMD_PCS, XPCS_SR_XS_PCS_CTRL2);
    ctrl2 = (uint16_t)((ctrl2 & ~XPCS_PCS_TYPE_SEL_MASK) | XPCS_PCS_TYPE_NON_10GR);
    tc956x_xpcs_write(p, XPCS_MMD_PCS, XPCS_SR_XS_PCS_CTRL2, ctrl2);
}

static void tc956x_xpcs_config_sgmii(const struct tc956x_port *p)
{
    tc956x_xpcs_select_non_10gr(p);

    uint16_t bmcr = tc956x_xpcs_read(p, XPCS_MMD_VEND2, XPCS_MII_BMCR);
    if ((bmcr & XPCS_BMCR_ANENABLE) != 0U) {
        bmcr &= (uint16_t)~XPCS_BMCR_ANENABLE;
        tc956x_xpcs_write(p, XPCS_MMD_VEND2, XPCS_MII_BMCR, bmcr);
    }

    uint16_t an_ctrl = tc956x_xpcs_read(p, XPCS_MMD_VEND2, XPCS_VR_MII_AN_CTRL);
    an_ctrl &= (uint16_t)~(XPCS_AN_CTRL_PCS_MODE_MASK | XPCS_AN_CTRL_TX_CONFIG);
    an_ctrl |= XPCS_AN_CTRL_PCS_SGMII;
    tc956x_xpcs_write(p, XPCS_MMD_VEND2, XPCS_VR_MII_AN_CTRL, an_ctrl);

    uint16_t dig1 = tc956x_xpcs_read(p, XPCS_MMD_VEND2, XPCS_VR_MII_DIG_CTRL1);
    dig1 &= (uint16_t)~XPCS_DIG_CTRL1_2G5_EN;
    dig1 |= XPCS_DIG_CTRL1_MAC_AUTO_SW;
    tc956x_xpcs_write(p, XPCS_MMD_VEND2, XPCS_VR_MII_DIG_CTRL1, dig1);

    tc956x_xpcs_write(p, XPCS_MMD_VEND2, XPCS_VR_MII_AN_INTR_STS, 0U);

    bmcr |= (uint16_t)(XPCS_BMCR_ANENABLE | XPCS_BMCR_ANRESTART);
    tc956x_xpcs_write(p, XPCS_MMD_VEND2, XPCS_MII_BMCR, bmcr);
}

static void tc956x_xpcs_config_2500basex(const struct tc956x_port *p)
{
    tc956x_xpcs_select_non_10gr(p);

    uint16_t dig1 = tc956x_xpcs_read(p, XPCS_MMD_VEND2, XPCS_VR_MII_DIG_CTRL1);
    dig1 |= XPCS_DIG_CTRL1_2G5_EN;
    dig1 &= (uint16_t)~XPCS_DIG_CTRL1_MAC_AUTO_SW;
    tc956x_xpcs_write(p, XPCS_MMD_VEND2, XPCS_VR_MII_DIG_CTRL1, dig1);

    uint16_t bmcr = tc956x_xpcs_read(p, XPCS_MMD_VEND2, XPCS_MII_BMCR);
    bmcr &= (uint16_t)~(XPCS_BMCR_ANENABLE | XPCS_BMCR_SPEED100);
    bmcr |= XPCS_BMCR_SPEED1000;
    tc956x_xpcs_write(p, XPCS_MMD_VEND2, XPCS_MII_BMCR, bmcr);
}

static void tc956x_xpcs_set_mode(const struct tc956x_port *p, uint32_t speed_mbps)
{
    if (speed_mbps == 2500U)
        tc956x_xpcs_config_2500basex(p);
    else
        tc956x_xpcs_config_sgmii(p);
}

/* ── Internal GPIO PHY Reset (GPIO 0 = Port 0, GPIO 1 = Port 1) ────────── */

static void tc956x_gpio_reset_phy(const struct tc956x_port *p)
{
    uint32_t bit = (1U << p->port_idx);

    /* Assert active-low output value BEFORE enabling output driver (EN0=0) */
    uint32_t out = tc_sfr0_r32(p, TC956X_GPIO_OUT0);
    out &= ~bit;
    tc_sfr0_w32(p, TC956X_GPIO_OUT0, out);

    uint32_t en = tc_sfr0_r32(p, TC956X_GPIO_EN0);
    en &= ~bit;
    tc_sfr0_w32(p, TC956X_GPIO_EN0, en);
    tc_sfr0_w32(p, TC956X_GPIO_OUT0, out);
    tc_udelay(p, TC956X_GPIO_RESET_LOW_US);

    /* Deassert reset and wait 70 ms for QCA8081 MDIO ready */
    out |= bit;
    tc_sfr0_w32(p, TC956X_GPIO_OUT0, out);
    tc_udelay(p, TC956X_GPIO_RESET_WAIT_US);
}

/* ── QCA8081 PHY Probe & Link State Machine ────────────────────────────── */

static bool tc956x_probe_phy_at(struct tc956x_port *p, uint8_t addr)
{
    int id1 = dwxgmac_mdio_read_c22(p->mac, addr, QCA8081_MII_PHYSID1);
    int id2 = dwxgmac_mdio_read_c22(p->mac, addr, QCA8081_MII_PHYSID2);
    if (id1 < 0 || id2 < 0)
        return false;
    if ((uint16_t)id1 == QCA8081_PHYID1 &&
        (((uint16_t)id2 & QCA8081_PHYID2_MASK) == QCA8081_PHYID2_VAL)) {
        p->phy_addr = addr;
        p->phy_found = true;
        return true;
    }
    return false;
}

static bool tc956x_detect_qca8081(struct tc956x_port *p)
{
    if (tc956x_probe_phy_at(p, QCA8081_DEFAULT_PHY_ADDR))
        return true;
    for (uint8_t addr = 0U; addr < 32U; addr++) {
        if (addr == QCA8081_DEFAULT_PHY_ADDR)
            continue;
        if (tc956x_probe_phy_at(p, addr))
            return true;
    }
    return false;
}

void tc956x_poll_link(struct tc956x_port *p)
{
    if (!p || !p->mac || !p->phy_found)
        return;

    bool prev_link = p->link_up;

    /* Double-read BMSR to clear latched link-down bit */
    (void)dwxgmac_mdio_read_c22(p->mac, p->phy_addr, QCA8081_MII_BMSR);
    int bmsr = dwxgmac_mdio_read_c22(p->mac, p->phy_addr, QCA8081_MII_BMSR);
    int ss = dwxgmac_mdio_read_c22(p->mac, p->phy_addr, QCA8081_SPEC_STATUS);
    if (bmsr < 0 || ((uint16_t)bmsr & QCA8081_BMSR_LSTATUS) == 0U) {
        p->link_up = false;
        dwxgmac_set_link(p->mac, false);
        if (prev_link) {
            log_info("[tc956x] port %u link down (bmsr=%04x)\n",
                     p->port_idx, (unsigned int)(bmsr & 0xFFFF));
        }
        return;
    }

    if (ss < 0 || (((uint16_t)ss & (QCA8081_SS_LINK | QCA8081_SS_RESOLVED)) !=
                   (QCA8081_SS_LINK | QCA8081_SS_RESOLVED))) {
        p->link_up = false;
        dwxgmac_set_link(p->mac, false);
        if (prev_link) {
            log_info("[tc956x] port %u link down (ss=%04x)\n",
                     p->port_idx, (unsigned int)(ss & 0xFFFF));
        }
        return;
    }

    uint32_t speed_code = ((uint32_t)ss >> QCA8081_SS_SPEED_SHIFT) & QCA8081_SS_SPEED_MASK;
    uint32_t speed = 1000U;
    if (speed_code == QCA8081_SS_SPEED_2500M)
        speed = 2500U;
    else if (speed_code == QCA8081_SS_SPEED_100M)
        speed = 100U;
    else if (speed_code == QCA8081_SS_SPEED_10M)
        speed = 10U;
    else if (speed_code != QCA8081_SS_SPEED_1000M) {
        p->link_up = false;
        dwxgmac_set_link(p->mac, false);
        return;
    }

    bool full_duplex = (((uint16_t)ss & QCA8081_SS_DUPLEX) != 0U);
    if (speed != p->speed_mbps || full_duplex != p->full_duplex) {
        uint32_t clk_off = (p->port_idx == 0U) ? TC956X_CLKCTRL0 : TC956X_CLKCTRL1;
        uint32_t rst_off = (p->port_idx == 0U) ? TC956X_RSTCTRL0 : TC956X_RSTCTRL1;
        uint32_t clk = tc_sfr0_r32(p, clk_off);
        clk &= ~(TC956X_MAC_CLK_125M | TC956X_MAC_CLK_312_5M);
        tc_sfr0_w32(p, clk_off, clk);

        uint32_t rst = tc_sfr0_r32(p, rst_off) | TC956X_MAC_RST_XPCS;
        tc_sfr0_w32(p, rst_off, rst);

        tc956x_set_emac_ctl(p, speed);
        (void)tc956x_pma_init(p);

        rst = tc_sfr0_r32(p, rst_off) & ~TC956X_MAC_RST_XPCS;
        tc_sfr0_w32(p, rst_off, rst);
        tc_udelay(p, 1000U);

        tc956x_xpcs_set_mode(p, speed);
        dwxgmac_set_speed(p->mac, speed, full_duplex);
        p->speed_mbps = speed;
        p->full_duplex = full_duplex;
    }

    p->link_up = true;
    dwxgmac_set_link(p->mac, true);
    if (!prev_link) {
        log_info("[tc956x] port %u link up (%uM %s)\n",
                 p->port_idx, speed, full_duplex ? "FD" : "HD");
    }
}

/* ── dwxgmac_platform_ops Bridge ───────────────────────────────────────── */

static uint32_t tc_xgmac_r32(void *ctx, uint32_t off)
{
    struct tc956x_port *p = (struct tc956x_port *)ctx;
    return tc_b4_r32(p, TC956X_DWMAC_BASE(p->port_idx) + off);
}

static void tc_xgmac_w32(void *ctx, uint32_t off, uint32_t val)
{
    struct tc956x_port *p = (struct tc956x_port *)ctx;
    tc_b4_w32(p, TC956X_DWMAC_BASE(p->port_idx) + off, val);
}

static int tc_xgmac_dma_alloc(void *ctx, void **va_out, uint64_t *pa_out)
{
    struct tc956x_port *p = (struct tc956x_port *)ctx;
    return p->ops.dma_alloc_page(p->ops_ctx, va_out, pa_out);
}

static void tc_xgmac_dma_free(void *ctx, void *va, uint64_t pa)
{
    struct tc956x_port *p = (struct tc956x_port *)ctx;
    p->ops.dma_free_page(p->ops_ctx, va, pa);
}

static void tc_xgmac_dma_sync(void *ctx, void *va, size_t len, enum dwxgmac_dma_sync_dir dir)
{
    struct tc956x_port *p = (struct tc956x_port *)ctx;
    if (p->ops.dma_sync)
        p->ops.dma_sync(p->ops_ctx, va, len, dir);
}

static uint64_t tc_xgmac_dma_xlat(void *ctx, uint64_t pa)
{
    (void)ctx;
    return pa + TC956X_TAMAP_DMA_OFFSET;
}

static void tc_xgmac_udelay(void *ctx, uint32_t us)
{
    struct tc956x_port *p = (struct tc956x_port *)ctx;
    tc_udelay(p, us);
}

static uint64_t tc_xgmac_now_ms(void *ctx)
{
    struct tc956x_port *p = (struct tc956x_port *)ctx;
    return p->ops.now_ms ? p->ops.now_ms(p->ops_ctx) : 0ULL;
}

static void tc_xgmac_link_poll(void *ctx, struct dwxgmac_dev *mac)
{
    struct tc956x_port *p = (struct tc956x_port *)ctx;
    (void)mac;
    tc956x_poll_link(p);
}

static const struct dwxgmac_platform_ops s_tc_xgmac_ops = {
    .reg_read32 = tc_xgmac_r32,
    .reg_write32 = tc_xgmac_w32,
    .dma_alloc_page = tc_xgmac_dma_alloc,
    .dma_free_page = tc_xgmac_dma_free,
    .dma_sync = tc_xgmac_dma_sync,
    .dma_addr_xlat = tc_xgmac_dma_xlat,
    .udelay = tc_xgmac_udelay,
    .now_ms = tc_xgmac_now_ms,
    .link_poll = tc_xgmac_link_poll,
};

/* ── Port Lifecycle (Core Probe / Remove) ──────────────────────────────── */

int tc956x_probe_port(struct tc956x_port **out, const struct tc956x_port_config *cfg)
{
    if (!out || !cfg || !cfg->ops || cfg->fn > 1U ||
        !cfg->ops->bar4_read32 || !cfg->ops->bar4_write32 ||
        !cfg->ops->dma_alloc_page || !cfg->ops->dma_free_page)
        return -EINVAL;
    if (cfg->fn == 0U && (!cfg->ops->bar0_read32 || !cfg->ops->bar0_write32))
        return -EINVAL;

    *out = NULL;

    struct tc956x_chip *chip = NULL;
    if (cfg->fn == 0U) {
        chip = tc_alloc_chip(cfg->domain, cfg->bus, cfg->slot);
        if (!chip)
            return -ENOMEM;
    } else {
        chip = tc_find_chip(cfg->domain, cfg->bus, cfg->slot);
        if (!chip || !chip->pf0_ready)
            return -ENODEV;
    }

    struct tc956x_port *p = (struct tc956x_port *)calloc(1U, sizeof(*p));
    if (!p)
        return -ENOMEM;

    p->ops = *cfg->ops;
    p->ops_ctx = cfg->ops_ctx;
    p->chip = chip;
    p->port_idx = cfg->fn;
    p->speed_mbps = 1000U;
    p->full_duplex = true;

    /* PF0 performs chip-wide TAMAP + SFR initialization */
    if (cfg->fn == 0U) {
        chip->sfr0_ops = *cfg->ops;
        chip->sfr0_ctx = cfg->ops_ctx;
        tc956x_configure_tamap(p);
        uint32_t ncid = tc_b4_r32(p, TC956X_NCID);
        if (ncid == 0xFFFFFFFFU) {
            free(p);
            return -EIO;
        }
        tc956x_chip_sfr_init(p);
        chip->pf0_ready = true;
    }

    /* 1. Enable per-MAC clocks (MSIGEN kept clock-gated/in reset in NIC_POLL) */
    uint32_t clk_off = (p->port_idx == 0U) ? TC956X_CLKCTRL0 : TC956X_CLKCTRL1;
    uint32_t rst_off = (p->port_idx == 0U) ? TC956X_RSTCTRL0 : TC956X_RSTCTRL1;
    uint32_t clk_mask = TC956X_MAC_CLK_ENABLE_MASK |
                        ((p->port_idx == 1U) ? TC956X_MAC_CLK_RMII : 0U);
    uint32_t clk = (tc_sfr0_r32(p, clk_off) & ~(TC956X_MAC_CLK_125M | TC956X_MAC_CLK_312_5M)) | clk_mask;
    tc_sfr0_w32(p, clk_off, clk);

    /* 2. Dragon Q8B 1G Quirk: Program EMAC_CTL (SP_SEL=1000M) BEFORE pma_init & XPCS release */
    tc956x_set_emac_ctl(p, 1000U);

    /* 3. Release MAC reset (keep PMA + XPCS in reset; pma_init releases PMA after config) */
    uint32_t rst = tc_sfr0_r32(p, rst_off);
    rst &= ~TC956X_MAC_RST_MAC;
    rst |= TC956X_MAC_RST_PMA | TC956X_MAC_RST_XPCS;
    tc_sfr0_w32(p, rst_off, rst);
    tc_udelay(p, 1000U);

    /* 4. Initialize PMATOP (while PMA reset asserted, then release) and wait for EMAC_INIT_DONE */
    int rc = tc956x_pma_init(p);
    if (rc != 0) {
        free(p);
        return rc;
    }

    /* 5. Release XPCS reset and configure default SGMII mode */
    rst = tc_sfr0_r32(p, rst_off) & ~TC956X_MAC_RST_XPCS;
    tc_sfr0_w32(p, rst_off, rst);
    tc_udelay(p, 1000U);
    tc956x_xpcs_config_sgmii(p);

    /* 6. Reset external QCA8081 PHY via internal GPIO 0/1 */
    tc956x_gpio_reset_phy(p);

    /* 7. Initialize Synopsys XGMAC v3.01a core (guard against dead BAR4) */
    if (tc_b4_r32(p, TC956X_NCID) == 0xFFFFFFFFU) {
        free(p);
        return -EIO;
    }
    char ifname[NET_DEVICE_NAME_MAX];
    snprintf(ifname, sizeof(ifname), "eth%u", p->port_idx);

    struct dwxgmac_config mac_cfg;
    memset(&mac_cfg, 0, sizeof(mac_cfg));
    mac_cfg.name = ifname;
    mac_cfg.mac[0] = 0x02U;
    mac_cfg.mac[1] = 0x95U;
    mac_cfg.mac[2] = 0x64U;
    mac_cfg.mac[3] = cfg->bus;
    mac_cfg.mac[4] = cfg->slot;
    mac_cfg.mac[5] = cfg->fn;
    mac_cfg.dcache_line_size = cfg->dcache_line_size;
    mac_cfg.parent = cfg->parent;
    mac_cfg.ops = &s_tc_xgmac_ops;
    mac_cfg.ops_ctx = p;

    rc = dwxgmac_init(&p->mac, &mac_cfg);
    if (rc != 0) {
        free(p);
        return rc;
    }

    /* 9. Detect QCA8081 PHY and run initial link check */
    if (tc956x_detect_qca8081(p))
        tc956x_poll_link(p);

    chip->active_ports++;
    *out = p;
    return 0;
}

int tc956x_remove_port(struct tc956x_port *p)
{
    if (!p)
        return -EINVAL;

    int rc = 0;
    if (p->mac) {
        rc = dwxgmac_stop(p->mac);
        if (rc != DEVICE_UNSAFE) {
            free(p->mac);
            p->mac = NULL;
        }
    }

    if (p->chip && p->chip->active_ports > 0U) {
        p->chip->active_ports--;
        if (p->chip->active_ports == 0U && p->port_idx == 0U)
            p->chip->in_use = false;
    }

    if (rc != DEVICE_UNSAFE)
        free(p);
    return rc;
}

struct dwxgmac_dev *tc956x_port_mac(struct tc956x_port *p)
{
    return p ? p->mac : NULL;
}

uint8_t tc956x_port_phy_addr(const struct tc956x_port *p)
{
    return p ? p->phy_addr : 0xFFU;
}

uint32_t tc956x_port_speed(const struct tc956x_port *p)
{
    return p ? p->speed_mbps : 0U;
}

bool tc956x_port_link_up(const struct tc956x_port *p)
{
    return p ? p->link_up : false;
}

/* ── Production PCI Driver Binding ─────────────────────────────────────── */
#ifndef OS01_HOST_TEST

struct tc956x_pci_ctx {
    struct pci_device *pdev;
    volatile uint8_t *bar0;
    volatile uint8_t *bar4;
    struct tc956x_port *port;
};

static uint32_t tc_pci_bar0_r32(void *ctx, uint32_t off)
{
    struct tc956x_pci_ctx *pc = (struct tc956x_pci_ctx *)ctx;
    return arch_readl(pc->bar0 + off);
}

static void tc_pci_bar0_w32(void *ctx, uint32_t off, uint32_t val)
{
    struct tc956x_pci_ctx *pc = (struct tc956x_pci_ctx *)ctx;
    arch_writel(pc->bar0 + off, val);
}

static uint32_t tc_pci_bar4_r32(void *ctx, uint32_t off)
{
    struct tc956x_pci_ctx *pc = (struct tc956x_pci_ctx *)ctx;
    return arch_readl(pc->bar4 + off);
}

static void tc_pci_bar4_w32(void *ctx, uint32_t off, uint32_t val)
{
    struct tc956x_pci_ctx *pc = (struct tc956x_pci_ctx *)ctx;
    arch_writel(pc->bar4 + off, val);
}

static int tc_pci_dma_alloc(void *ctx, void **va_out, uint64_t *pa_out)
{
    (void)ctx;
    uint64_t pa = alloc_4k_page_in_range(0ULL, TC956X_DMA_LIMIT_PA);
    if (pa == 0ULL)
        return -ENOMEM;
    *pa_out = pa;
    *va_out = Phy_To_Virt(pa);
    return 0;
}

static void tc_pci_dma_free(void *ctx, void *va, uint64_t pa)
{
    (void)ctx;
    (void)va;
    if (pa != 0ULL)
        free_4k_page(pa);
}

static void tc_pci_dma_sync(void *ctx, void *va, size_t len, enum dwxgmac_dma_sync_dir dir)
{
    (void)ctx;
    if (dir == DWXGMAC_DMA_TO_DEVICE)
        arch_flush_dcache(va, len);
    else if (dir == DWXGMAC_DMA_FROM_DEVICE_PREPARE)
        arch_flush_inval_dcache(va, len);
    else
        arch_inval_dcache(va, len);
}

static void tc_pci_udelay(void *ctx, uint32_t us)
{
    (void)ctx;
    udelay(us);
}

static uint64_t tc_pci_now_ms(void *ctx)
{
    (void)ctx;
    return timekeeping_real_ns() / 1000000ULL;
}

static const struct tc956x_bus_ops s_tc_pci_bus_ops = {
    .bar0_read32 = tc_pci_bar0_r32,
    .bar0_write32 = tc_pci_bar0_w32,
    .bar4_read32 = tc_pci_bar4_r32,
    .bar4_write32 = tc_pci_bar4_w32,
    .dma_alloc_page = tc_pci_dma_alloc,
    .dma_free_page = tc_pci_dma_free,
    .dma_sync = tc_pci_dma_sync,
    .udelay = tc_pci_udelay,
    .now_ms = tc_pci_now_ms,
};

static int tc956x_pci_probe(struct pci_device *pdev, const struct pci_device_id *id)
{
    (void)id;
    if (!pdev || pdev->fn > 1U)
        return -ENODEV;

    if (!arch_pci_device_ready(pdev)) {
        log_warn("[tc956x] PCI BARs not pre-authorized for %04x:%02x:%02x.%u\n",
                 pdev->domain, pdev->bus, pdev->slot, pdev->fn);
        return -ENODEV;
    }

    uint32_t cmd_sts = 0U;
    int rc = pci_config_read32(pdev, 0x04, &cmd_sts);
    if (rc != 0)
        return rc;
    uint16_t cmd = (uint16_t)((cmd_sts & 0xFFFFU) | 0x0006U); /* Memory Space + Bus Master */
    (void)pci_config_write32(pdev, 0x04, (uint32_t)cmd);

    uint64_t bar0_pa = 0ULL, bar0_len = 0ULL;
    void *bar0_va = NULL;
    if (pdev->fn == 0U) {
        rc = pci_map_bar_mmio(pdev, 0, 0x4000ULL, &bar0_pa, &bar0_va, &bar0_len);
        if (rc != 0 || !bar0_va) {
            log_err("[tc956x] BAR0 map failed for %02x:%02x.%u (%d)\n",
                    pdev->bus, pdev->slot, pdev->fn, rc);
            return rc != 0 ? rc : -EIO;
        }
    }

    uint64_t bar4_pa = 0ULL, bar4_len = 0ULL;
    void *bar4_va = NULL;
    rc = pci_map_bar_mmio(pdev, 4, 0x100000ULL, &bar4_pa, &bar4_va, &bar4_len);
    if (rc != 0 || !bar4_va) {
        log_err("[tc956x] BAR4 map failed for %02x:%02x.%u (%d)\n",
                pdev->bus, pdev->slot, pdev->fn, rc);
        return rc != 0 ? rc : -EIO;
    }

    struct tc956x_pci_ctx *pc = (struct tc956x_pci_ctx *)calloc(1U, sizeof(*pc));
    if (!pc)
        return -ENOMEM;
    pc->pdev = pdev;
    pc->bar0 = (volatile uint8_t *)bar0_va;
    pc->bar4 = (volatile uint8_t *)bar4_va;

    struct tc956x_port_config cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.domain = pdev->domain;
    cfg.bus = pdev->bus;
    cfg.slot = pdev->slot;
    cfg.fn = pdev->fn;
    cfg.dcache_line_size = (uint32_t)arch_dcache_line_bytes();
    cfg.parent = &pdev->dev;
    cfg.ops = &s_tc_pci_bus_ops;
    cfg.ops_ctx = pc;

    rc = tc956x_probe_port(&pc->port, &cfg);
    if (rc != 0) {
        log_err("[tc956x] port %u probe failed (%d)\n", pdev->fn, rc);
        free(pc);
        return rc;
    }

    pdev->dev.driver_data = pc;
    log_info("[tc956x] %04x:%02x:%02x.%u online (phy=0x%02x speed=%uM link=%s)\n",
             pdev->domain, pdev->bus, pdev->slot, pdev->fn,
             tc956x_port_phy_addr(pc->port),
             tc956x_port_speed(pc->port),
             tc956x_port_link_up(pc->port) ? "up" : "down");
    return 0;
}

static void tc956x_pci_remove(struct pci_device *pdev)
{
    if (!pdev || !pdev->dev.driver_data)
        return;
    struct tc956x_pci_ctx *pc = (struct tc956x_pci_ctx *)pdev->dev.driver_data;
    pdev->dev.driver_data = NULL;
    int rc = tc956x_remove_port(pc->port);
    if (rc != DEVICE_UNSAFE)
        free(pc);
}

static const struct pci_device_id s_tc956x_pci_ids[] = {
    {
        .vendor = TC956X_VENDOR_ID,
        .device = TC956X_DEVICE_ID,
        .subvendor = PCI_ID_ANY,
        .subdevice = PCI_ID_ANY,
        .class_value = 0U,
        .class_mask = 0U,
    },
};

static struct pci_driver tc956x_pci_driver = {
    .name = "tc956x-net",
    .id_table = s_tc956x_pci_ids,
    .id_count = 1U,
    .probe = tc956x_pci_probe,
    .remove = tc956x_pci_remove,
    .shutdown = tc956x_pci_remove,
};

PCI_DRIVER_DECLARE(tc956x_pci_driver);

#endif /* !OS01_HOST_TEST */
