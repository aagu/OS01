/* kernel/include/driver/dwxgmac.h — Synopsys DesignWare XGMAC v3.01a core driver */
#ifndef _DRIVER_DWXGMAC_H
#define _DRIVER_DWXGMAC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct device;
struct net_device;
struct dwxgmac_dev;

/* ── Ring & Buffer Geometry ────────────────────────────────────────────── */
#define DWXGMAC_RING_SIZE        64U
#define DWXGMAC_RING_MASK        (DWXGMAC_RING_SIZE - 1U)
#define DWXGMAC_BUF_SIZE         2048U
#define DWXGMAC_BUFS_PER_PAGE    2U
#define DWXGMAC_BUF_PAGES        (DWXGMAC_RING_SIZE / DWXGMAC_BUFS_PER_PAGE)
#define DWXGMAC_LINE_BYTES       64U
#define DWXGMAC_DESCS_PER_LINE   4U
#define DWXGMAC_NUM_LINES        (DWXGMAC_RING_SIZE / DWXGMAC_DESCS_PER_LINE)
#define DWXGMAC_FRAME_MIN        14U
#define DWXGMAC_FRAME_MAX        1522U

/* ── Synopsys XGMAC v3.01a MAC Register Offsets ────────────────────────── */
#define XGMAC_TX_CONFIG          0x0000U
#define XGMAC_RX_CONFIG          0x0004U
#define XGMAC_PACKET_FILTER      0x0008U
#define XGMAC_RXQ_CTRL0          0x00A0U
#define XGMAC_INT_STATUS         0x00B0U
#define XGMAC_INT_EN             0x00B4U
#define XGMAC_VERSION            0x0110U
#define XGMAC_HW_FEATURE0        0x011CU
#define XGMAC_HW_FEATURE1        0x0120U
#define XGMAC_MDIO_ADDR          0x0200U
#define XGMAC_MDIO_DATA          0x0204U
#define XGMAC_MDIO_C22P          0x0220U
#define XGMAC_ADDR0_HIGH         0x0300U
#define XGMAC_ADDR0_LOW          0x0304U

/* XGMAC_TX_CONFIG bits */
#define XGMAC_TX_CONFIG_TE          (1U << 0)
#define XGMAC_TX_CONFIG_JD          (1U << 16)
#define XGMAC_TX_CONFIG_SS_SHIFT    29U
#define XGMAC_TX_CONFIG_SS_MASK     (0x7U << XGMAC_TX_CONFIG_SS_SHIFT)
#define XGMAC_TX_CONFIG_SS_2500     (2U << XGMAC_TX_CONFIG_SS_SHIFT)
#define XGMAC_TX_CONFIG_SS_1000     (3U << XGMAC_TX_CONFIG_SS_SHIFT)
#define XGMAC_TX_CONFIG_SS_100      (4U << XGMAC_TX_CONFIG_SS_SHIFT)
#define XGMAC_TX_CONFIG_SS_10       (7U << XGMAC_TX_CONFIG_SS_SHIFT)

/* XGMAC_RX_CONFIG bits */
#define XGMAC_RX_CONFIG_RE          (1U << 0)
#define XGMAC_RX_CONFIG_ACS         (1U << 1)
#define XGMAC_RX_CONFIG_CST         (1U << 2)
#define XGMAC_RX_CONFIG_WD          (1U << 7)

/* XGMAC_PACKET_FILTER bits */
#define XGMAC_PKT_FILTER_PR         (1U << 0)
#define XGMAC_PKT_FILTER_PM         (1U << 4)
#define XGMAC_PKT_FILTER_RA         (1U << 31)

/* XGMAC_RXQ_CTRL0 bits */
#define XGMAC_RXQ_CTRL0_RXQ0EN_DCB  0x2U

/* XGMAC MDIO bits */
#define XGMAC_MDIO_ADDR_PA_SHIFT    16U
#define XGMAC_MDIO_ADDR_DA_SHIFT    21U
#define XGMAC_MDIO_DATA_GD_MASK     0xFFFFU
#define XGMAC_MDIO_DATA_CMD_SHIFT   16U
#define XGMAC_MDIO_DATA_CMD_WRITE   (1U << XGMAC_MDIO_DATA_CMD_SHIFT)
#define XGMAC_MDIO_DATA_CMD_READ    (3U << XGMAC_MDIO_DATA_CMD_SHIFT)
#define XGMAC_MDIO_DATA_SADDR       (1U << 18)
#define XGMAC_MDIO_DATA_CR_SHIFT    19U
#define XGMAC_MDIO_DATA_BUSY        (1U << 22)

/* ── MTL Register Offsets ──────────────────────────────────────────────── */
#define XGMAC_MTL_OPMODE            0x1000U
#define XGMAC_MTL_RXQ_DMA_MAP0      0x1030U
#define XGMAC_MTL_TXQ_OPMODE(q)     (0x1100U + 0x80U * (q))
#define XGMAC_MTL_RXQ_OPMODE(q)     (0x1140U + 0x80U * (q))

/* MTL_TXQ_OPMODE bits */
#define XGMAC_MTL_TXQ_TSF           (1U << 1)
#define XGMAC_MTL_TXQ_TXQEN_EN      (2U << 2)
#define XGMAC_MTL_TXQ_TQS_SHIFT     16U
/* 8 KiB FIFO = 32 * 256 B => (32 - 1) = 31 */
#define XGMAC_MTL_TXQ_TQS_8K        (31U << XGMAC_MTL_TXQ_TQS_SHIFT)

/* MTL_RXQ_OPMODE bits */
#define XGMAC_MTL_RXQ_RSF           (1U << 5)
#define XGMAC_MTL_RXQ_RQS_SHIFT     16U
#define XGMAC_MTL_RXQ_RQS_8K        (31U << XGMAC_MTL_RXQ_RQS_SHIFT)

/* ── DMA Register Offsets ──────────────────────────────────────────────── */
#define XGMAC_DMA_MODE              0x3000U
#define XGMAC_DMA_SYSBUS_MODE       0x3004U
#define XGMAC_DMA_DEBUG_STATUS0     0x3020U
#define XGMAC_DMA_CH_CONTROL(c)     (0x3100U + 0x80U * (c))
#define XGMAC_DMA_CH_TX_CONTROL(c)  (0x3104U + 0x80U * (c))
#define XGMAC_DMA_CH_RX_CONTROL(c)  (0x3108U + 0x80U * (c))
#define XGMAC_DMA_CH_TxDESC_HADDR(c) (0x3110U + 0x80U * (c))
#define XGMAC_DMA_CH_TxDESC_LADDR(c) (0x3114U + 0x80U * (c))
#define XGMAC_DMA_CH_RxDESC_HADDR(c) (0x3118U + 0x80U * (c))
#define XGMAC_DMA_CH_RxDESC_LADDR(c) (0x311CU + 0x80U * (c))
#define XGMAC_DMA_CH_TxDESC_TAIL_LPTR(c) (0x3124U + 0x80U * (c))
#define XGMAC_DMA_CH_RxDESC_TAIL_LPTR(c) (0x312CU + 0x80U * (c))
#define XGMAC_DMA_CH_TxDESC_RING_LEN(c)  (0x3130U + 0x80U * (c))
#define XGMAC_DMA_CH_RxDESC_RING_LEN(c)  (0x3134U + 0x80U * (c))
#define XGMAC_DMA_CH_INT_EN(c)      (0x3138U + 0x80U * (c))
#define XGMAC_DMA_CH_STATUS(c)      (0x3160U + 0x80U * (c))

/* DMA_MODE / DMA_SYSBUS_MODE bits */
#define XGMAC_DMA_MODE_SWR          (1U << 0)
#define XGMAC_DMA_SYSBUS_UNDEF      (1U << 0)
#define XGMAC_DMA_SYSBUS_BLEN4      (1U << 1)
#define XGMAC_DMA_SYSBUS_BLEN8      (1U << 2)
#define XGMAC_DMA_SYSBUS_BLEN16     (1U << 3)
#define XGMAC_DMA_SYSBUS_EAME       (1U << 11)
#define XGMAC_DMA_SYSBUS_AAL        (1U << 12)
#define XGMAC_DMA_SYSBUS_RD_OSR_LMT (15U << 16)
#define XGMAC_DMA_SYSBUS_WR_OSR_LMT (15U << 24)

/* DMA_DEBUG_STATUS0 bits (Channel 0 TPS0 / RPS0) */
#define XGMAC_DMA_DBG_RPS0_MASK     0x0000000FU
#define XGMAC_DMA_DBG_TPS0_MASK     0x00000F00U

/* DMA_CH_CONTROL / TX / RX bits */
#define XGMAC_DMA_CH_CTRL_PBLX8     (1U << 16)
#define XGMAC_DMA_CH_TX_ST          (1U << 0)
#define XGMAC_DMA_CH_TX_PBL_SHIFT   16U
#define XGMAC_DMA_CH_TX_PBL_8       (8U << XGMAC_DMA_CH_TX_PBL_SHIFT)
#define XGMAC_DMA_CH_RX_SR          (1U << 0)
#define XGMAC_DMA_CH_RX_RBSZ_SHIFT  1U
#define XGMAC_DMA_CH_RX_PBL_SHIFT   16U
#define XGMAC_DMA_CH_RX_PBL_8       (8U << XGMAC_DMA_CH_RX_PBL_SHIFT)
#define XGMAC_DMA_CH_RX_OWRQ_SHIFT  24U
#define XGMAC_DMA_CH_RX_OWRQ_3      (3U << XGMAC_DMA_CH_RX_OWRQ_SHIFT)

/* ── 16-Byte Normal Descriptor Format (XGMAC v3.01a) ───────────────────── */
struct dwxgmac_desc {
    uint32_t des0;
    uint32_t des1;
    uint32_t des2;
    uint32_t des3;
};
_Static_assert(sizeof(struct dwxgmac_desc) == 16U, "dwxgmac_desc must be 16 bytes");

/* TX Normal Read Descriptor bits */
#define XGMAC_TDES2_HL_B1L_MASK     0x00003FFFU
#define XGMAC_TDES2_IOC             (1U << 31)
#define XGMAC_TDES3_FL_MASK         0x00007FFFU
#define XGMAC_TDES3_LD              (1U << 28)
#define XGMAC_TDES3_FD              (1U << 29)
#define XGMAC_TDES3_OWN             (1U << 31)

/* RX Normal Read / Write-back Descriptor bits */
#define XGMAC_RDES3_PL_MASK         0x00003FFFU
#define XGMAC_RDES3_ES              (1U << 15)
#define XGMAC_RDES3_LD              (1U << 28)
#define XGMAC_RDES3_FD              (1U << 29)
#define XGMAC_RDES3_IOC             (1U << 30)
#define XGMAC_RDES3_OWN             (1U << 31)

/* ── Platform Ops & Configuration ──────────────────────────────────────── */
enum dwxgmac_dma_sync_dir {
    DWXGMAC_DMA_TO_DEVICE = 0,
    DWXGMAC_DMA_FROM_DEVICE_PREPARE = 1,
    DWXGMAC_DMA_FROM_DEVICE_DONE = 2,
};

struct dwxgmac_platform_ops {
    uint32_t (*reg_read32)(void *ctx, uint32_t offset);
    void (*reg_write32)(void *ctx, uint32_t offset, uint32_t val);
    int (*dma_alloc_page)(void *ctx, void **va_out, uint64_t *pa_out);
    void (*dma_free_page)(void *ctx, void *va, uint64_t pa);
    void (*dma_sync)(void *ctx, void *va, size_t len, enum dwxgmac_dma_sync_dir dir);
    uint64_t (*dma_addr_xlat)(void *ctx, uint64_t pa);
    void (*udelay)(void *ctx, uint32_t us);
    uint64_t (*now_ms)(void *ctx);
    void (*link_poll)(void *ctx, struct dwxgmac_dev *mac);
};

struct dwxgmac_config {
    const char *name;
    uint8_t mac[6];
    uint32_t dcache_line_size;
    struct device *parent;
    const struct dwxgmac_platform_ops *ops;
    void *ops_ctx;
};

struct dwxgmac_stats {
    uint64_t tx_packets;
    uint64_t tx_drops;
    uint64_t rx_packets;
    uint64_t rx_drops;
    uint32_t rx_refills;
};

/* ── Core Lifecycle & Control API ──────────────────────────────────────── */
int dwxgmac_init(struct dwxgmac_dev **out, const struct dwxgmac_config *cfg);
int dwxgmac_stop(struct dwxgmac_dev *mac);
void dwxgmac_set_speed(struct dwxgmac_dev *mac, uint32_t speed_mbps, bool full_duplex);
void dwxgmac_set_link(struct dwxgmac_dev *mac, bool up);

int dwxgmac_mdio_read_c22(struct dwxgmac_dev *mac, uint8_t phy, uint8_t reg);
int dwxgmac_mdio_write_c22(struct dwxgmac_dev *mac, uint8_t phy, uint8_t reg, uint16_t val);
int dwxgmac_mdio_read_c45(struct dwxgmac_dev *mac, uint8_t phy, uint8_t mmd, uint16_t reg);
int dwxgmac_mdio_write_c45(struct dwxgmac_dev *mac, uint8_t phy, uint8_t mmd, uint16_t reg, uint16_t val);

struct net_device *dwxgmac_netdev(struct dwxgmac_dev *mac);
const struct dwxgmac_stats *dwxgmac_get_stats(const struct dwxgmac_dev *mac);

#endif /* _DRIVER_DWXGMAC_H */
