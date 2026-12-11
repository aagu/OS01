/* kernel/include/driver/tc956x_net.h — Qualcomm QPS615 / Toshiba TC956x PCIe NIC driver */
#ifndef _DRIVER_TC956X_NET_H
#define _DRIVER_TC956X_NET_H

#include <driver/dwxgmac.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct device;
struct tc956x_port;

/* ── PCI Identity & DMA Translation ────────────────────────────────────── */
#define TC956X_VENDOR_ID            0x1179U
#define TC956X_DEVICE_ID            0x0220U
#define TC956X_TAMAP_DMA_OFFSET     0x0000001000000000ULL

/* ── BAR0: PCIe Bridge Config (TAMAP / ATR_AXI4_SLV0) ──────────────────── */
#define TC956X_ATR_AXI4_SLV0_BASE   0x0800U
#define TC956X_ATR_ENTRY_STRIDE     0x0020U
#define TC956X_ATR_ENTRY_COUNT      4U
#define TC956X_ATR_SRC_ADDR_PARAM   0x00U
#define TC956X_ATR_SRC_ADDR_UPPER   0x04U
#define TC956X_ATR_TRSL_ADDR_LOWER  0x08U
#define TC956X_ATR_TRSL_ADDR_UPPER  0x0CU
#define TC956X_ATR_TRSL_PARAM       0x10U
#define TC956X_ATR_IMPL             (1U << 0)
#define TC956X_ATR_SIZE_SHIFT       1U
#define TC956X_ATR_SIZE_64G         35U /* 2^(35+1) = 64 GiB */

/* ── BAR4: SFR / GPIO / MSIGEN / DWMAC / XPCS / PMATOP ─────────────────── */
#define TC956X_NCID                 0x0000U
#define TC956X_CLKCTRL0             0x1004U
#define TC956X_RSTCTRL0             0x1008U
#define TC956X_CLKCTRL1             0x100CU
#define TC956X_RSTCTRL1             0x1010U

/* Chip-level reset bits in RSTCTRL0 */
#define TC956X_RST0_MCU             (1U << 0)
#define TC956X_RST0_MCU1            (1U << 1)
#define TC956X_RST0_INTC            (1U << 4)
#define TC956X_RST0_SRAM            (1U << 13)
#define TC956X_RST0_UART0           (1U << 16)
#define TC956X_RST0_MSIGEN          (1U << 18)
#define TC956X_RST0_PLL             (1U << 24)
#define TC956X_RST0_SGMII           (1U << 25)
#define TC956X_RST0_REFCLKO         (1U << 26)

/* Per-MAC reset bits in RSTCTRL0 (port 0) / RSTCTRL1 (port 1) */
#define TC956X_MAC_RST_MAC          (1U << 7)
#define TC956X_MAC_RST_PMA          (1U << 30)
#define TC956X_MAC_RST_XPCS         (1U << 31)

/* Per-MAC clock enable bits in CLKCTRL0 (port 0) / CLKCTRL1 (port 1) */
#define TC956X_MAC_CLK_TX           (1U << 7)
#define TC956X_MAC_CLK_RX           (1U << 14)
#define TC956X_MAC_CLK_RMII         (1U << 15)
#define TC956X_MAC_CLK_125M         (1U << 29)
#define TC956X_MAC_CLK_312_5M       (1U << 30)
#define TC956X_MAC_CLK_ALL          (1U << 31)
#define TC956X_MAC_CLK_ENABLE_MASK  (TC956X_MAC_CLK_TX | TC956X_MAC_CLK_RX | \
                                     TC956X_MAC_CLK_ALL)

/* EMAC_CTL per port */
#define TC956X_EMAC_CTL(p)          (0x1070U + 4U * (p))
#define TC956X_EMAC_CTL_SP_MASK     0x0000000FU
#define TC956X_EMAC_CTL_SP_2500M    4U
#define TC956X_EMAC_CTL_SP_1000M    5U
#define TC956X_EMAC_CTL_SP_100M     6U
#define TC956X_EMAC_CTL_SP_10M      7U
#define TC956X_EMAC_CTL_PHY_PCS     (1U << 4)
#define TC956X_EMAC_CTL_INV_SIG_DET (1U << 6)
#define TC956X_EMAC_CTL_LPIHWCLKEN  (1U << 8)
#define TC956X_EMAC_CTL_INIT_DONE   (1U << 21)

/* Internal GPIO block (BAR4 + 0x1200) */
#define TC956X_GPIO_BASE            0x1200U
#define TC956X_GPIO_IN0             (TC956X_GPIO_BASE + 0x00U)
#define TC956X_GPIO_EN0             (TC956X_GPIO_BASE + 0x08U) /* 0=output, 1=input */
#define TC956X_GPIO_OUT0            (TC956X_GPIO_BASE + 0x10U)

/* MSIGEN per port (keep masked in NIC_POLL mode) */
#define TC956X_MSIGEN_BASE(p)       (0xF000U + 0x100U * (p))
#define TC956X_MSIGEN_OUT_EN(p)     (TC956X_MSIGEN_BASE(p) + 0x00U)

/* DWMAC / XPCS / PMATOP per port */
#define TC956X_DWMAC_BASE(p)        (0x40000U + 0x8000U * (p))
#define TC956X_XPCS_OFF             0x3A00U
#define TC956X_XPCS_VIEWPORT_SEL    0x03FCU
#define TC956X_PMATOP_OFF           0x4000U

/* PMATOP register offsets relative to DWMAC_BASE + PMATOP_OFF */
#define TC956X_PMA_CML_GL_PM_CFG0   0x01B8U
#define TC956X_PMA_HWT_REFCK_R_EN(i)    (0x1080U + 0x14U * (i))
#define TC956X_PMA_HWT_REFCK_TERM_EN(i) (0x1090U + 0x14U * (i))
#define TC956X_PMA_COMM_CFG_0_1(i)      (0x1888U + 0x08U * (i))
#define TC956X_PMA_COMM_CFG_VAL         ((0xF7U << 9) | (1U << 8) | 0x04U)
#define TC956X_PMA_LANE_GROUPS          5U

/* ── Synopsys XPCS Indirect Registers (MMD = 0x03 / 0x1F) ──────────────── */
#define XPCS_MMD_PCS                0x03U
#define XPCS_SR_XS_PCS_CTRL2        0x0007U
#define XPCS_PCS_TYPE_SEL_MASK      0x000FU
#define XPCS_PCS_TYPE_NON_10GR      0x0001U
#define XPCS_MMD_VEND2              0x1FU
#define XPCS_MII_BMCR               0x0000U
#define XPCS_BMCR_SPEED1000         (1U << 6)
#define XPCS_BMCR_ANRESTART         (1U << 9)
#define XPCS_BMCR_ANENABLE          (1U << 12)
#define XPCS_BMCR_SPEED100          (1U << 13)
#define XPCS_VR_MII_DIG_CTRL1       0x8000U
#define XPCS_DIG_CTRL1_2G5_EN       (1U << 2)
#define XPCS_DIG_CTRL1_MAC_AUTO_SW  (1U << 9)
#define XPCS_VR_MII_AN_CTRL         0x8001U
#define XPCS_AN_CTRL_PCS_MODE_MASK  (0x3U << 1)
#define XPCS_AN_CTRL_PCS_SGMII      (0x2U << 1)
#define XPCS_AN_CTRL_TX_CONFIG      (1U << 3)
#define XPCS_VR_MII_AN_INTR_STS     0x8002U

/* ── Qualcomm QCA8081 2.5G PHY Registers ───────────────────────────────── */
#define QCA8081_DEFAULT_PHY_ADDR    0x1CU
#define QCA8081_PHYID1              0x004DU
#define QCA8081_PHYID2_MASK         0xFFF0U
#define QCA8081_PHYID2_VAL          0xD100U
#define QCA8081_MII_BMSR            0x01U
#define QCA8081_MII_PHYSID1         0x02U
#define QCA8081_MII_PHYSID2         0x03U
#define QCA8081_BMSR_LSTATUS        (1U << 2)
#define QCA8081_SPEC_STATUS         0x11U
#define QCA8081_SS_SPEED_SHIFT      7U
#define QCA8081_SS_SPEED_MASK       0x7U
#define QCA8081_SS_SPEED_10M        0U
#define QCA8081_SS_SPEED_100M       1U
#define QCA8081_SS_SPEED_1000M      2U
#define QCA8081_SS_SPEED_2500M      4U
#define QCA8081_SS_LINK             (1U << 10)
#define QCA8081_SS_RESOLVED         (1U << 11)
#define QCA8081_SS_DUPLEX           (1U << 13)

/* ── Injectable Bus Ops (Used by Both PCI Production & Host Tests) ─────── */
struct tc956x_bus_ops {
    uint32_t (*bar0_read32)(void *ctx, uint32_t offset);
    void (*bar0_write32)(void *ctx, uint32_t offset, uint32_t val);
    uint32_t (*bar4_read32)(void *ctx, uint32_t offset);
    void (*bar4_write32)(void *ctx, uint32_t offset, uint32_t val);
    int (*dma_alloc_page)(void *ctx, void **va_out, uint64_t *pa_out);
    void (*dma_free_page)(void *ctx, void *va, uint64_t pa);
    void (*dma_sync)(void *ctx, void *va, size_t len, enum dwxgmac_dma_sync_dir dir);
    void (*udelay)(void *ctx, uint32_t us);
    uint64_t (*now_ms)(void *ctx);
};

struct tc956x_port_config {
    uint16_t domain;
    uint8_t bus;
    uint8_t slot;
    uint8_t fn;
    uint32_t dcache_line_size;
    struct device *parent;
    const struct tc956x_bus_ops *ops;
    void *ops_ctx;
};

int tc956x_probe_port(struct tc956x_port **out, const struct tc956x_port_config *cfg);
int tc956x_remove_port(struct tc956x_port *port);
void tc956x_poll_link(struct tc956x_port *port);

struct dwxgmac_dev *tc956x_port_mac(struct tc956x_port *port);
uint8_t tc956x_port_phy_addr(const struct tc956x_port *port);
uint32_t tc956x_port_speed(const struct tc956x_port *port);
bool tc956x_port_link_up(const struct tc956x_port *port);

#ifdef OS01_HOST_TEST
void tc956x_reset_chip_registry_for_test(void);
#endif

#endif /* _DRIVER_TC956X_NET_H */
