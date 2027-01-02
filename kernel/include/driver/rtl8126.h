/* kernel/include/driver/rtl8126.h — Realtek RTL8126 5GbE PCIe NIC driver */
#ifndef _DRIVER_RTL8126_H
#define _DRIVER_RTL8126_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* PCI IDs */
#define RTL8126_VENDOR_ID           0x10ECU
#define RTL8126_DEVICE_ID           0x8126U
#define RTL8126_MMIO_SIZE           0x10000ULL /* 64 KiB BAR2 */

/* Ring geometry (16-byte descriptors, 256-byte ring alignment required by HW) */
#define RTL8126_NUM_TX_DESC         64U
#define RTL8126_NUM_RX_DESC         64U
#define RTL8126_BUF_SIZE            2048U
#define RTL8126_MTU_DEFAULT         1500U
#define RTL8126_MAX_FRAME_SIZE      1536U

/* Register offsets (BAR2 MMIO, verified against Linux r8169_main.c for RTL8125/8126) */
#define RTL8126_REG_MAC0            0x00U  /* 32-bit MAC bytes 0..3 */
#define RTL8126_REG_MAC4            0x04U  /* 16-bit MAC bytes 4..5 */
#define RTL8126_REG_MAR0            0x08U  /* 32-bit Multicast filter low */
#define RTL8126_REG_MAR4            0x0CU  /* 32-bit Multicast filter high */
#define RTL8126_REG_TX_DESC_LO      0x20U  /* 32-bit Normal Priority TX ring PA low */
#define RTL8126_REG_TX_DESC_HI      0x24U  /* 32-bit Normal Priority TX ring PA high */
#define RTL8126_REG_TXH_DESC_LO     0x28U  /* 32-bit High Priority TX ring PA low */
#define RTL8126_REG_TXH_DESC_HI     0x2CU  /* 32-bit High Priority TX ring PA high */
#define RTL8126_REG_INT_CFG0        0x34U  /* 8-bit  INT_CFG0_8125 */
#define RTL8126_REG_CHIP_CMD        0x37U  /* 8-bit  ChipCmd */
#define RTL8126_REG_INTR_MASK       0x38U  /* 32-bit IntrMask_8125 */
#define RTL8126_REG_INTR_STATUS     0x3CU  /* 32-bit IntrStatus_8125 (W1C) */
#define RTL8126_REG_TX_CONFIG       0x40U  /* 32-bit TxConfig */
#define RTL8126_REG_RX_CONFIG       0x44U  /* 32-bit RxConfig */
#define RTL8126_REG_CFG9346         0x50U  /* 8-bit  Cfg9346 (0xC0 unlock / 0x00 lock) */
#define RTL8126_REG_PHY_STATUS      0x6CU  /* 16-bit PHYstatus */
#define RTL8126_REG_TX_POLL         0x90U  /* 8-bit  TxPoll_8125 */
#define RTL8126_REG_RX_MAX_SIZE     0xDAU  /* 16-bit RxMaxSize */
#define RTL8126_REG_CPLUS_CMD       0xE0U  /* 16-bit CPlusCmd */
#define RTL8126_REG_INTR_MITIGATE   0xE2U  /* 16-bit IntrMitigate */
#define RTL8126_REG_RX_DESC_LO      0xE4U  /* 32-bit RX ring PA low */
#define RTL8126_REG_RX_DESC_HI      0xE8U  /* 32-bit RX ring PA high */
#define RTL8126_REG_MAX_TX_PKT_SIZE 0xECU  /* 8-bit  MaxTxPacketSize (units of 128 B) */
#define RTL8126_REG_RSS_CTRL        0x4500U /* 32-bit RSS_CTRL_8125 */
#define RTL8126_REG_Q_NUM_CTRL      0x4800U /* 16-bit Q_NUM_CTRL_8125 */

/* ChipCmd (0x37) bits */
#define RTL8126_CMD_RESET           0x10U
#define RTL8126_CMD_RX_ENB          0x08U
#define RTL8126_CMD_TX_ENB          0x04U

/* Cfg9346 (0x50) values */
#define RTL8126_CFG9346_LOCK        0x00U
#define RTL8126_CFG9346_UNLOCK      0xC0U

/* INT_CFG0_8125 (0x34) bits */
#define RTL8126_INT_CFG0_ENABLE     0x01U
#define RTL8126_INT_CFG0_CLKREQEN   0x08U

/* IntrMask_8125 / IntrStatus_8125 (0x38 / 0x3C) bits */
#define RTL8126_INTR_RX_OK          (1U << 0)
#define RTL8126_INTR_RX_ERR         (1U << 1)
#define RTL8126_INTR_TX_OK          (1U << 2)
#define RTL8126_INTR_TX_ERR         (1U << 3)
#define RTL8126_INTR_RX_UNAVAIL     (1U << 4)
#define RTL8126_INTR_LINK_CHG       (1U << 5)
#define RTL8126_INTR_RX_FIFO_OVF    (1U << 6)
#define RTL8126_INTR_TX_UNAVAIL     (1U << 7)
#define RTL8126_INTR_SYS_ERR        (1U << 15)
#define RTL8126_INTR_DEFAULT_MASK   (RTL8126_INTR_RX_OK | RTL8126_INTR_RX_ERR | \
                                     RTL8126_INTR_TX_OK | RTL8126_INTR_TX_ERR | \
                                     RTL8126_INTR_RX_UNAVAIL | RTL8126_INTR_LINK_CHG)

/* TxConfig (0x40) bits */
#define RTL8126_TX_IFG_NORMAL       (3U << 24)
#define RTL8126_TX_DMA_UNLIMITED    (7U << 8)
#define RTL8126_TX_AUTO_FIFO        (1U << 7)
#define RTL8126_TX_CONFIG_DEFAULT   (RTL8126_TX_IFG_NORMAL | RTL8126_TX_DMA_UNLIMITED | \
                                     RTL8126_TX_AUTO_FIFO)

/* RxConfig (0x44) bits */
#define RTL8126_RX_ACCEPT_PHYS      (1U << 1)
#define RTL8126_RX_ACCEPT_MULTICAST (1U << 2)
#define RTL8126_RX_ACCEPT_BROADCAST (1U << 3)
#define RTL8126_RX_DMA_UNLIMITED    (7U << 8)
#define RTL8126_RX_FIFO_NONE        (7U << 13)
#define RTL8126_RX_EARLY_OFF_V2     (1U << 11)
#define RTL8126_RX_FETCH_DFLT       (8U << 27)
#define RTL8126_RX_CONFIG_DEFAULT   (RTL8126_RX_ACCEPT_PHYS | \
                                     RTL8126_RX_ACCEPT_MULTICAST | \
                                     RTL8126_RX_ACCEPT_BROADCAST | \
                                     RTL8126_RX_DMA_UNLIMITED | \
                                     RTL8126_RX_FIFO_NONE | \
                                     RTL8126_RX_EARLY_OFF_V2 | \
                                     RTL8126_RX_FETCH_DFLT)

/* TxPoll_8125 (0x90) bits */
#define RTL8126_TX_POLL_NPQ         0x01U

/* PHYstatus (0x6C) bits (16-bit) */
#define RTL8126_PHY_FULL_DUPLEX     0x0001U
#define RTL8126_PHY_LINK_STATUS     0x0002U
#define RTL8126_PHY_10M             0x0004U
#define RTL8126_PHY_100M            0x0008U
#define RTL8126_PHY_1000M           0x0010U
#define RTL8126_PHY_2500M           0x0400U
#define RTL8126_PHY_5000M           0x1000U

/* 16-byte TX/RX descriptor format (little-endian) */
struct rtl8126_desc {
    uint32_t opts1;
    uint32_t opts2;
    uint64_t addr;
} __attribute__((packed, aligned(16)));

/* Descriptor opts1 bits */
#define RTL8126_DESC_OWN            (1U << 31)
#define RTL8126_DESC_EOR            (1U << 30)
#define RTL8126_DESC_FS             (1U << 29)
#define RTL8126_DESC_LS             (1U << 28)
#define RTL8126_DESC_RX_RES         (1U << 21)
#define RTL8126_DESC_RX_LEN_MASK    0x3FFFU
#define RTL8126_DESC_TX_LEN_MASK    0xFFFFU

/* Bus-neutral MMIO & delay abstraction for kernel PCI and host unit tests */
struct rtl8126_bus_ops {
    uint8_t  (*read8)(void *ctx, uint32_t off);
    void     (*write8)(void *ctx, uint32_t off, uint8_t val);
    uint16_t (*read16)(void *ctx, uint32_t off);
    void     (*write16)(void *ctx, uint32_t off, uint16_t val);
    uint32_t (*read32)(void *ctx, uint32_t off);
    void     (*write32)(void *ctx, uint32_t off, uint32_t val);
    void     (*udelay)(void *ctx, uint32_t us);
};

struct rtl8126_core {
    struct rtl8126_bus_ops ops;
    void *ops_ctx;

    struct rtl8126_desc *tx_ring;
    uint64_t tx_ring_dma;
    void *tx_bufs[RTL8126_NUM_TX_DESC];
    uint64_t tx_buf_dmas[RTL8126_NUM_TX_DESC];
    uint32_t tx_head;
    uint32_t tx_tail;

    struct rtl8126_desc *rx_ring;
    uint64_t rx_ring_dma;
    void *rx_bufs[RTL8126_NUM_RX_DESC];
    uint64_t rx_buf_dmas[RTL8126_NUM_RX_DESC];
    uint32_t rx_idx;

    uint8_t mac[6];
    uint32_t speed_mbps;
    bool full_duplex;
    bool link_up;
    bool irq_enabled;
    bool rx_unavail_masked;
    bool stopped;
    bool stop_unsafe;
    uint64_t irq_count;
    uint64_t rx_packets;
    uint64_t tx_packets;
    uint64_t rx_errors;
    uint64_t tx_drops;
};

typedef int (*rtl8126_rx_deliver_fn)(void *ctx, const uint8_t *frame, uint16_t len);

/* Bus-neutral core API (unit-tested on host and used by PCI frontend) */
int  rtl8126_core_reset(struct rtl8126_core *dev);
void rtl8126_core_read_mac(struct rtl8126_core *dev, uint8_t mac_out[6]);
int  rtl8126_core_init_hw(struct rtl8126_core *dev);
void rtl8126_core_enable_irq(struct rtl8126_core *dev, bool enable);
uint32_t rtl8126_core_handle_irq(struct rtl8126_core *dev);
bool rtl8126_core_update_link(struct rtl8126_core *dev);
uint32_t rtl8126_core_decode_speed_mbps(uint16_t phy_status);
int  rtl8126_core_tx_frame(struct rtl8126_core *dev, const uint8_t *frame, uint16_t len);
unsigned rtl8126_core_poll_rx(struct rtl8126_core *dev, unsigned budget,
                              rtl8126_rx_deliver_fn deliver, void *deliver_ctx);
/* Returns 0 once TX/RX are confirmed halted, or DEVICE_UNSAFE if the chip
 * does not respond (DMA pages must be retained in that case). */
int  rtl8126_core_stop(struct rtl8126_core *dev);

#endif /* _DRIVER_RTL8126_H */
