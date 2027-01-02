/* kernel/driver/rtl8126.c — Realtek RTL8126 5GbE (10ec:8126) PCIe NIC driver */
#include <driver/rtl8126.h>
#include <arch/cache.h>
#include <device/device.h>
#include <errno.h>
#include <string.h>

#ifndef OS01_HOST_TEST
#include <arch/barrier.h>
#include <arch/io.h>
#include <arch/pci.h>
#include <bus/pci/devres.h>
#include <bus/pci/driver.h>
#include <bus/pci/msi.h>
#include <bus/pci/pci.h>
#include <device/devres.h>
#include <ipc/mbox.h>
#include <log/log.h>
#include <lwip/pbuf.h>
#include <memory/memory.h>
#include <memory/pmm.h>
#include <net/device.h>
#include <stdio.h>
#include <time/delay.h>
#endif

#define RTL8126_RESET_TIMEOUT_US    50000U
#define RTL8126_RESET_STEP_US       100U
#define RTL8126_STOP_TIMEOUT_US     50000U
#define RTL8126_STOP_STEP_US        100U
#define RTL8126_MIN_ETH_FRAME       60U
#define RTL8126_ETH_FCS_LEN         4U

/* ── MMIO Helpers ──────────────────────────────────────────────────────── */

static inline uint8_t rtl_r8(const struct rtl8126_core *d, uint32_t off)
{
    return d->ops.read8(d->ops_ctx, off);
}

static inline void rtl_w8(const struct rtl8126_core *d, uint32_t off, uint8_t val)
{
    d->ops.write8(d->ops_ctx, off, val);
}

static inline uint16_t rtl_r16(const struct rtl8126_core *d, uint32_t off)
{
    return d->ops.read16(d->ops_ctx, off);
}

static inline void rtl_w16(const struct rtl8126_core *d, uint32_t off, uint16_t val)
{
    d->ops.write16(d->ops_ctx, off, val);
}

static inline uint32_t rtl_r32(const struct rtl8126_core *d, uint32_t off)
{
    return d->ops.read32(d->ops_ctx, off);
}

static inline void rtl_w32(const struct rtl8126_core *d, uint32_t off, uint32_t val)
{
    d->ops.write32(d->ops_ctx, off, val);
}

static inline void rtl_udelay(const struct rtl8126_core *d, uint32_t us)
{
    if (d->ops.udelay) {
        d->ops.udelay(d->ops_ctx, us);
    }
}

/* ── Bus-Neutral Core Logic ────────────────────────────────────────────── */

uint32_t rtl8126_core_decode_speed_mbps(uint16_t phy_status)
{
    if ((phy_status & RTL8126_PHY_LINK_STATUS) == 0U) {
        return 0U;
    }
    if ((phy_status & RTL8126_PHY_5000M) != 0U) {
        return 5000U;
    }
    if ((phy_status & RTL8126_PHY_2500M) != 0U) {
        return 2500U;
    }
    if ((phy_status & RTL8126_PHY_1000M) != 0U) {
        return 1000U;
    }
    if ((phy_status & RTL8126_PHY_100M) != 0U) {
        return 100U;
    }
    if ((phy_status & RTL8126_PHY_10M) != 0U) {
        return 10U;
    }
    return 0U;
}

int rtl8126_core_reset(struct rtl8126_core *dev)
{
    if (!dev || !dev->ops.read8 || !dev->ops.write8) {
        return -EINVAL;
    }

    /* Mask and clear interrupts before asserting software reset. */
    if (dev->ops.write32) {
        rtl_w32(dev, RTL8126_REG_INTR_MASK, 0U);
        rtl_w32(dev, RTL8126_REG_INTR_STATUS, 0xFFFFFFFFU);
    }

    rtl_w8(dev, RTL8126_REG_CHIP_CMD, RTL8126_CMD_RESET);
    for (uint32_t elapsed = 0U; elapsed < RTL8126_RESET_TIMEOUT_US; elapsed += RTL8126_RESET_STEP_US) {
        uint8_t cmd = rtl_r8(dev, RTL8126_REG_CHIP_CMD);
        if (cmd == 0xFFU) {
            return -EIO;
        }
        if ((cmd & RTL8126_CMD_RESET) == 0U) {
            return 0;
        }
        rtl_udelay(dev, RTL8126_RESET_STEP_US);
    }
    return -ETIMEDOUT;
}

void rtl8126_core_read_mac(struct rtl8126_core *dev, uint8_t mac_out[6])
{
    if (!dev || !mac_out) {
        return;
    }
    uint32_t mac0 = rtl_r32(dev, RTL8126_REG_MAC0);
    uint16_t mac4 = rtl_r16(dev, RTL8126_REG_MAC4);
    mac_out[0] = (uint8_t)(mac0 & 0xFFU);
    mac_out[1] = (uint8_t)((mac0 >> 8) & 0xFFU);
    mac_out[2] = (uint8_t)((mac0 >> 16) & 0xFFU);
    mac_out[3] = (uint8_t)((mac0 >> 24) & 0xFFU);
    mac_out[4] = (uint8_t)(mac4 & 0xFFU);
    mac_out[5] = (uint8_t)((mac4 >> 8) & 0xFFU);
}

static void rtl8126_init_rings(struct rtl8126_core *dev)
{
    memset(dev->tx_ring, 0, sizeof(struct rtl8126_desc) * RTL8126_NUM_TX_DESC);
    for (uint32_t i = 0U; i < RTL8126_NUM_TX_DESC; i++) {
        dev->tx_ring[i].opts1 = (i == RTL8126_NUM_TX_DESC - 1U) ? RTL8126_DESC_EOR : 0U;
        dev->tx_ring[i].opts2 = 0U;
        dev->tx_ring[i].addr = dev->tx_buf_dmas[i];
    }
    arch_flush_dcache(dev->tx_ring, sizeof(struct rtl8126_desc) * RTL8126_NUM_TX_DESC);

    memset(dev->rx_ring, 0, sizeof(struct rtl8126_desc) * RTL8126_NUM_RX_DESC);
    for (uint32_t i = 0U; i < RTL8126_NUM_RX_DESC; i++) {
        uint32_t opts1 = RTL8126_DESC_OWN | (RTL8126_BUF_SIZE & RTL8126_DESC_RX_LEN_MASK);
        if (i == RTL8126_NUM_RX_DESC - 1U) {
            opts1 |= RTL8126_DESC_EOR;
        }
        dev->rx_ring[i].opts1 = opts1;
        dev->rx_ring[i].opts2 = 0U;
        dev->rx_ring[i].addr = dev->rx_buf_dmas[i];
        if (dev->rx_bufs[i]) {
            arch_flush_inval_dcache(dev->rx_bufs[i], RTL8126_BUF_SIZE);
        }
    }
    arch_flush_dcache(dev->rx_ring, sizeof(struct rtl8126_desc) * RTL8126_NUM_RX_DESC);

    dev->tx_head = 0U;
    dev->tx_tail = 0U;
    dev->rx_idx = 0U;
}

int rtl8126_core_init_hw(struct rtl8126_core *dev)
{
    if (!dev || !dev->tx_ring || !dev->rx_ring) {
        return -EINVAL;
    }

    int rc = rtl8126_core_reset(dev);
    if (rc != 0) {
        return rc;
    }

    rtl8126_core_read_mac(dev, dev->mac);
    rtl8126_init_rings(dev);

    /* Unlock config registers for ring and MAC programming. */
    rtl_w8(dev, RTL8126_REG_CFG9346, RTL8126_CFG9346_UNLOCK);

    /* Single-queue mode: disable RSS and multi-queue redirection. */
    rtl_w32(dev, RTL8126_REG_RSS_CTRL, 0U);
    rtl_w16(dev, RTL8126_REG_Q_NUM_CTRL, 0U);

    /* Program 64-bit DMA ring base addresses. */
    rtl_w32(dev, RTL8126_REG_TX_DESC_LO, (uint32_t)(dev->tx_ring_dma & 0xFFFFFFFFULL));
    rtl_w32(dev, RTL8126_REG_TX_DESC_HI, (uint32_t)(dev->tx_ring_dma >> 32));
    rtl_w32(dev, RTL8126_REG_TXH_DESC_LO, 0U);
    rtl_w32(dev, RTL8126_REG_TXH_DESC_HI, 0U);
    rtl_w32(dev, RTL8126_REG_RX_DESC_LO, (uint32_t)(dev->rx_ring_dma & 0xFFFFFFFFULL));
    rtl_w32(dev, RTL8126_REG_RX_DESC_HI, (uint32_t)(dev->rx_ring_dma >> 32));

    /* Max RX/TX frame sizes (RX: 1536 B, TX: ceil(1536/128) = 12 => 0x0C, use 0x3B = jumbo-safe). */
    rtl_w16(dev, RTL8126_REG_RX_MAX_SIZE, RTL8126_MAX_FRAME_SIZE);
    rtl_w8(dev, RTL8126_REG_MAX_TX_PKT_SIZE, 0x3BU);

    /* Accept all multicast hashes (needed for IPv6/mDNS/broadcast) and clear CPlusCmd/IntrMitigate. */
    rtl_w32(dev, RTL8126_REG_MAR0, 0xFFFFFFFFU);
    rtl_w32(dev, RTL8126_REG_MAR4, 0xFFFFFFFFU);
    rtl_w16(dev, RTL8126_REG_CPLUS_CMD, 0U);
    rtl_w16(dev, RTL8126_REG_INTR_MITIGATE, 0U);

    /* Enable TX & RX before writing TxConfig/RxConfig (RTL8125/8126 sequence). */
    rtl_w8(dev, RTL8126_REG_CHIP_CMD, RTL8126_CMD_TX_ENB | RTL8126_CMD_RX_ENB);
    rtl_w32(dev, RTL8126_REG_TX_CONFIG, RTL8126_TX_CONFIG_DEFAULT);
    rtl_w32(dev, RTL8126_REG_RX_CONFIG, RTL8126_RX_CONFIG_DEFAULT);

    /* Keep interrupts masked until IRQ handler is registered. */
    rtl_w32(dev, RTL8126_REG_INTR_MASK, 0U);
    rtl_w32(dev, RTL8126_REG_INTR_STATUS, 0xFFFFFFFFU);

    /* Lock config registers. */
    rtl_w8(dev, RTL8126_REG_CFG9346, RTL8126_CFG9346_LOCK);

    dev->stopped = false;
    dev->stop_unsafe = false;
    dev->irq_enabled = false;
    (void)rtl8126_core_update_link(dev);
    return 0;
}

void rtl8126_core_enable_irq(struct rtl8126_core *dev, bool enable)
{
    if (!dev) {
        return;
    }
    if (enable) {
        /* Single-vector mode uses IntrMask_8125 (0x38) / IntrStatus_8125 (0x3C).
         * Keep INT_CFG0_ENABLE_8125 (BIT 0) cleared so the MAC does not divert
         * interrupts to the unconfigured multi-queue vector-mapping block (0x0D00). */
        uint8_t cfg0 = rtl_r8(dev, RTL8126_REG_INT_CFG0);
        cfg0 &= (uint8_t)(~(RTL8126_INT_CFG0_ENABLE | RTL8126_INT_CFG0_CLKREQEN));
        rtl_w8(dev, RTL8126_REG_INT_CFG0, cfg0);
        rtl_w32(dev, RTL8126_REG_INTR_STATUS, 0xFFFFFFFFU);
        rtl_w32(dev, RTL8126_REG_INTR_MASK, RTL8126_INTR_DEFAULT_MASK);
        dev->irq_enabled = true;
        dev->rx_unavail_masked = false;
    } else {
        rtl_w32(dev, RTL8126_REG_INTR_MASK, 0U);
        rtl_w32(dev, RTL8126_REG_INTR_STATUS, 0xFFFFFFFFU);
        dev->irq_enabled = false;
        dev->rx_unavail_masked = false;
    }
}

uint32_t rtl8126_core_handle_irq(struct rtl8126_core *dev)
{
    if (!dev || dev->stopped) {
        return 0U;
    }
    uint32_t status = rtl_r32(dev, RTL8126_REG_INTR_STATUS);
    if (status == 0U || status == 0xFFFFFFFFU) {
        return 0U;
    }
    /* W1C acknowledge all pending interrupt bits. */
    rtl_w32(dev, RTL8126_REG_INTR_STATUS, status);
    /* Prevent RX_UNAVAIL/RX_FIFO_OVF interrupt storms while the RX ring is full
     * (e.g. early boot before tcpip_thread drains the ring). poll_rx() re-arms
     * RX_UNAVAIL and clears any residual status bits once it runs. */
    if ((status & (RTL8126_INTR_RX_UNAVAIL | RTL8126_INTR_RX_FIFO_OVF)) != 0U &&
        !dev->rx_unavail_masked) {
        rtl_w32(dev, RTL8126_REG_INTR_MASK,
                RTL8126_INTR_DEFAULT_MASK & ~RTL8126_INTR_RX_UNAVAIL);
        dev->rx_unavail_masked = true;
    }
    dev->irq_count++;
    if ((status & RTL8126_INTR_LINK_CHG) != 0U) {
        (void)rtl8126_core_update_link(dev);
    }
    return status;
}

bool rtl8126_core_update_link(struct rtl8126_core *dev)
{
    if (!dev || dev->stopped) {
        return false;
    }
    uint16_t phy = rtl_r16(dev, RTL8126_REG_PHY_STATUS);
    if (phy == 0xFFFFU) {
        dev->link_up = false;
        dev->speed_mbps = 0U;
        dev->full_duplex = false;
        return false;
    }
    dev->link_up = (phy & RTL8126_PHY_LINK_STATUS) != 0U;
    dev->full_duplex = (phy & RTL8126_PHY_FULL_DUPLEX) != 0U;
    dev->speed_mbps = rtl8126_core_decode_speed_mbps(phy);
    return dev->link_up;
}

static void rtl8126_reclaim_tx(struct rtl8126_core *dev)
{
    while (dev->tx_head != dev->tx_tail) {
        struct rtl8126_desc *desc = &dev->tx_ring[dev->tx_head];
        arch_inval_dcache(desc, sizeof(*desc));
        arch_dma_mb();
        if ((desc->opts1 & RTL8126_DESC_OWN) != 0U) {
            break;
        }
        dev->tx_head = (dev->tx_head + 1U) % RTL8126_NUM_TX_DESC;
    }
}

typedef int (*rtl8126_tx_copy_fn)(void *ctx, uint8_t *dst, uint16_t len);

static int rtl8126_core_tx_with_copy(struct rtl8126_core *dev, uint16_t len,
                                     rtl8126_tx_copy_fn copy_fn, void *copy_ctx)
{
    if (!dev || !copy_fn || len == 0U || len > RTL8126_BUF_SIZE) {
        return -EINVAL;
    }
    if (dev->stopped || !dev->tx_ring) {
        return -ENODEV;
    }

    rtl8126_reclaim_tx(dev);

    uint32_t next_tail = (dev->tx_tail + 1U) % RTL8126_NUM_TX_DESC;
    if (next_tail == dev->tx_head) {
        dev->tx_drops++;
        return -EBUSY;
    }

    uint32_t slot = dev->tx_tail;
    struct rtl8126_desc *desc = &dev->tx_ring[slot];
    if ((desc->opts1 & RTL8126_DESC_OWN) != 0U) {
        dev->tx_drops++;
        return -EBUSY;
    }

    uint8_t *buf = (uint8_t *)dev->tx_bufs[slot];
    if (!buf) {
        return -ENOMEM;
    }

    int crc = copy_fn(copy_ctx, buf, len);
    if (crc != 0) {
        return crc;
    }

    uint16_t tx_len = len;
    if (tx_len < RTL8126_MIN_ETH_FRAME) {
        memset(buf + tx_len, 0, RTL8126_MIN_ETH_FRAME - tx_len);
        tx_len = RTL8126_MIN_ETH_FRAME;
    }

    arch_flush_dcache(buf, tx_len);

    uint32_t opts1 = RTL8126_DESC_OWN | RTL8126_DESC_FS | RTL8126_DESC_LS |
                     ((uint32_t)tx_len & RTL8126_DESC_TX_LEN_MASK);
    if (slot == RTL8126_NUM_TX_DESC - 1U) {
        opts1 |= RTL8126_DESC_EOR;
    }
    /* Drop any stale cached copy before writing so a neighbouring
     * descriptor's HW completion is not clobbered on write-back. */
    arch_inval_dcache(desc, sizeof(*desc));
    desc->opts2 = 0U;
    desc->addr = dev->tx_buf_dmas[slot];
    arch_dma_mb();
    desc->opts1 = opts1;
    arch_flush_dcache(desc, sizeof(*desc));

    dev->tx_tail = next_tail;
    dev->tx_packets++;

    /* Ring Normal Priority Queue doorbell. */
    rtl_w8(dev, RTL8126_REG_TX_POLL, RTL8126_TX_POLL_NPQ);
    return 0;
}

static int rtl8126_copy_from_linear(void *ctx, uint8_t *dst, uint16_t len)
{
    memcpy(dst, ctx, len);
    return 0;
}

int rtl8126_core_tx_frame(struct rtl8126_core *dev, const uint8_t *frame, uint16_t len)
{
    if (!frame) {
        return -EINVAL;
    }
    return rtl8126_core_tx_with_copy(dev, len, rtl8126_copy_from_linear, (void *)frame);
}

unsigned rtl8126_core_poll_rx(struct rtl8126_core *dev, unsigned budget,
                              rtl8126_rx_deliver_fn deliver, void *deliver_ctx)
{
    if (!dev || dev->stopped || !dev->rx_ring || budget == 0U) {
        return 0U;
    }

    unsigned processed = 0U;
    while (processed < budget) {
        uint32_t idx = dev->rx_idx;
        struct rtl8126_desc *desc = &dev->rx_ring[idx];
        arch_inval_dcache(desc, sizeof(*desc));
        arch_dma_mb();
        uint32_t opts1 = desc->opts1;
        if ((opts1 & RTL8126_DESC_OWN) != 0U) {
            break;
        }

        if ((opts1 & RTL8126_DESC_RX_RES) != 0U) {
            dev->rx_errors++;
        } else {
            uint32_t raw_len = opts1 & RTL8126_DESC_RX_LEN_MASK;
            if (raw_len > RTL8126_ETH_FCS_LEN && raw_len <= RTL8126_BUF_SIZE) {
                uint16_t frame_len = (uint16_t)(raw_len - RTL8126_ETH_FCS_LEN);
                void *buf = dev->rx_bufs[idx];
                if (buf) {
                    arch_inval_dcache(buf, frame_len);
                    if (deliver) {
                        (void)deliver(deliver_ctx, (const uint8_t *)buf, frame_len);
                    }
                    dev->rx_packets++;
                }
            } else {
                dev->rx_errors++;
            }
        }

        /* Re-arm descriptor for hardware reception. */
        if (dev->rx_bufs[idx]) {
            arch_flush_inval_dcache(dev->rx_bufs[idx], RTL8126_BUF_SIZE);
        }
        uint32_t rearm = RTL8126_DESC_OWN | (RTL8126_BUF_SIZE & RTL8126_DESC_RX_LEN_MASK);
        if (idx == RTL8126_NUM_RX_DESC - 1U) {
            rearm |= RTL8126_DESC_EOR;
        }
        desc->opts2 = 0U;
        desc->addr = dev->rx_buf_dmas[idx];
        arch_dma_mb();
        desc->opts1 = rearm;
        arch_flush_dcache(desc, sizeof(*desc));

        dev->rx_idx = (idx + 1U) % RTL8126_NUM_RX_DESC;
        processed++;
    }

    return processed;
}

int rtl8126_core_stop(struct rtl8126_core *dev)
{
    if (!dev) {
        return -EINVAL;
    }
    if (dev->stopped) {
        return dev->stop_unsafe ? DEVICE_UNSAFE : 0;
    }
    dev->stopped = true;
    dev->irq_enabled = false;
    rtl_w32(dev, RTL8126_REG_INTR_MASK, 0U);
    rtl_w32(dev, RTL8126_REG_INTR_STATUS, 0xFFFFFFFFU);
    rtl_w8(dev, RTL8126_REG_CHIP_CMD, 0U);

    bool quiesced = false;
    for (uint32_t elapsed = 0U; elapsed < RTL8126_STOP_TIMEOUT_US;
         elapsed += RTL8126_STOP_STEP_US) {
        uint8_t cmd = rtl_r8(dev, RTL8126_REG_CHIP_CMD);
        if (cmd == 0xFFU) {
            break;
        }
        if ((cmd & (RTL8126_CMD_TX_ENB | RTL8126_CMD_RX_ENB)) == 0U) {
            quiesced = true;
            break;
        }
        rtl_udelay(dev, RTL8126_STOP_STEP_US);
    }
    if (!quiesced) {
        dev->stop_unsafe = true;
        return DEVICE_UNSAFE;
    }
    return 0;
}

/* ── Kernel PCI Frontend ───────────────────────────────────────────────── */

#ifndef OS01_HOST_TEST

struct rtl8126_pci_inst {
    struct rtl8126_core core;
    struct pci_device *pdev;
    struct net_device *ndev;
    volatile uint8_t *mmio;
    uint64_t mmio_phys;

    uint64_t tx_ring_pa;
    uint64_t rx_ring_pa;
    uint64_t tx_buf_pages[RTL8126_NUM_TX_DESC / 2U];
    uint64_t rx_buf_pages[RTL8126_NUM_RX_DESC / 2U];

    enum nic_irq_mode irq_mode;
    void *irq_handle;
    uint32_t gsi;
    bool msix_owned;
    bool intx_owned;
    bool initialized;
};

static uint8_t rtl_pci_r8(void *ctx, uint32_t off)
{
    struct rtl8126_pci_inst *inst = (struct rtl8126_pci_inst *)ctx;
    return *(const volatile uint8_t *)(inst->mmio + off);
}

static void rtl_pci_w8(void *ctx, uint32_t off, uint8_t val)
{
    struct rtl8126_pci_inst *inst = (struct rtl8126_pci_inst *)ctx;
    *(volatile uint8_t *)(inst->mmio + off) = val;
}

static uint16_t rtl_pci_r16(void *ctx, uint32_t off)
{
    struct rtl8126_pci_inst *inst = (struct rtl8126_pci_inst *)ctx;
    return *(const volatile uint16_t *)(inst->mmio + off);
}

static void rtl_pci_w16(void *ctx, uint32_t off, uint16_t val)
{
    struct rtl8126_pci_inst *inst = (struct rtl8126_pci_inst *)ctx;
    *(volatile uint16_t *)(inst->mmio + off) = val;
}

static uint32_t rtl_pci_r32(void *ctx, uint32_t off)
{
    struct rtl8126_pci_inst *inst = (struct rtl8126_pci_inst *)ctx;
    return *(const volatile uint32_t *)(inst->mmio + off);
}

static void rtl_pci_w32(void *ctx, uint32_t off, uint32_t val)
{
    struct rtl8126_pci_inst *inst = (struct rtl8126_pci_inst *)ctx;
    *(volatile uint32_t *)(inst->mmio + off) = val;
}

static void rtl_pci_udelay(void *ctx, uint32_t us)
{
    (void)ctx;
    udelay(us);
}

static const struct rtl8126_bus_ops s_rtl8126_pci_ops = {
    .read8   = rtl_pci_r8,
    .write8  = rtl_pci_w8,
    .read16  = rtl_pci_r16,
    .write16 = rtl_pci_w16,
    .read32  = rtl_pci_r32,
    .write32 = rtl_pci_w32,
    .udelay  = rtl_pci_udelay,
};

static void rtl8126_free_dma(struct rtl8126_pci_inst *inst)
{
    if (!inst) {
        return;
    }
    for (uint32_t i = 0U; i < RTL8126_NUM_TX_DESC / 2U; i++) {
        if (inst->tx_buf_pages[i] != 0ULL) {
            free_4k_page(inst->tx_buf_pages[i]);
            inst->tx_buf_pages[i] = 0ULL;
        }
    }
    for (uint32_t i = 0U; i < RTL8126_NUM_RX_DESC / 2U; i++) {
        if (inst->rx_buf_pages[i] != 0ULL) {
            free_4k_page(inst->rx_buf_pages[i]);
            inst->rx_buf_pages[i] = 0ULL;
        }
    }
    if (inst->tx_ring_pa != 0ULL) {
        free_4k_page(inst->tx_ring_pa);
        inst->tx_ring_pa = 0ULL;
    }
    if (inst->rx_ring_pa != 0ULL) {
        free_4k_page(inst->rx_ring_pa);
        inst->rx_ring_pa = 0ULL;
    }
    inst->core.tx_ring = NULL;
    inst->core.rx_ring = NULL;
}

static int rtl8126_alloc_dma(struct rtl8126_pci_inst *inst)
{
    uint64_t tx_pa = alloc_4k_page();
    uint64_t rx_pa = alloc_4k_page();
    if (tx_pa == 0ULL || rx_pa == 0ULL) {
        if (tx_pa) free_4k_page(tx_pa);
        if (rx_pa) free_4k_page(rx_pa);
        return -ENOMEM;
    }
    inst->tx_ring_pa = tx_pa;
    inst->rx_ring_pa = rx_pa;
    inst->core.tx_ring = (struct rtl8126_desc *)Phy_To_Virt(tx_pa);
    inst->core.rx_ring = (struct rtl8126_desc *)Phy_To_Virt(rx_pa);

    if (pci_dma_translate(inst->pdev, tx_pa, 4096ULL, &inst->core.tx_ring_dma) != 0) {
        inst->core.tx_ring_dma = tx_pa;
    }
    if (pci_dma_translate(inst->pdev, rx_pa, 4096ULL, &inst->core.rx_ring_dma) != 0) {
        inst->core.rx_ring_dma = rx_pa;
    }

    for (uint32_t p = 0U; p < RTL8126_NUM_TX_DESC / 2U; p++) {
        uint64_t pa = alloc_4k_page();
        if (pa == 0ULL) {
            rtl8126_free_dma(inst);
            return -ENOMEM;
        }
        inst->tx_buf_pages[p] = pa;
        uint64_t dma_base = pa;
        (void)pci_dma_translate(inst->pdev, pa, 4096ULL, &dma_base);
        uint8_t *va_base = (uint8_t *)Phy_To_Virt(pa);
        inst->core.tx_bufs[p * 2U] = va_base;
        inst->core.tx_buf_dmas[p * 2U] = dma_base;
        inst->core.tx_bufs[p * 2U + 1U] = va_base + RTL8126_BUF_SIZE;
        inst->core.tx_buf_dmas[p * 2U + 1U] = dma_base + RTL8126_BUF_SIZE;
    }

    for (uint32_t p = 0U; p < RTL8126_NUM_RX_DESC / 2U; p++) {
        uint64_t pa = alloc_4k_page();
        if (pa == 0ULL) {
            rtl8126_free_dma(inst);
            return -ENOMEM;
        }
        inst->rx_buf_pages[p] = pa;
        uint64_t dma_base = pa;
        (void)pci_dma_translate(inst->pdev, pa, 4096ULL, &dma_base);
        uint8_t *va_base = (uint8_t *)Phy_To_Virt(pa);
        inst->core.rx_bufs[p * 2U] = va_base;
        inst->core.rx_buf_dmas[p * 2U] = dma_base;
        inst->core.rx_bufs[p * 2U + 1U] = va_base + RTL8126_BUF_SIZE;
        inst->core.rx_buf_dmas[p * 2U + 1U] = dma_base + RTL8126_BUF_SIZE;
    }

    return 0;
}

static void rtl8126_irq_handler(unsigned int irq, void *ctx, struct pt_regs *regs)
{
    (void)irq;
    (void)regs;
    struct rtl8126_pci_inst *inst = (struct rtl8126_pci_inst *)ctx;
    if (!inst) {
        return;
    }
    uint32_t status = rtl8126_core_handle_irq(&inst->core);
    if (status == 0U) {
        return;
    }
    if ((status & RTL8126_INTR_LINK_CHG) != 0U && inst->ndev) {
        net_device_set_link(inst->ndev, inst->core.link_up);
    }
    if ((status & (RTL8126_INTR_RX_OK | RTL8126_INTR_RX_UNAVAIL |
                   RTL8126_INTR_RX_FIFO_OVF | RTL8126_INTR_TX_OK |
                   RTL8126_INTR_LINK_CHG)) != 0U) {
        sys_mbox_wake();
    }
}

static int rtl8126_copy_from_pbuf(void *ctx, uint8_t *dst, uint16_t len)
{
    struct pbuf *p = (struct pbuf *)ctx;
    return (pbuf_copy_partial(p, dst, len, 0U) == len) ? 0 : -EIO;
}

static int rtl8126_net_xmit(struct net_device *ndev, struct pbuf *p)
{
    if (!ndev || !ndev->priv || !p || p->tot_len == 0U || p->tot_len > RTL8126_BUF_SIZE) {
        return -EINVAL;
    }
    struct rtl8126_pci_inst *inst = (struct rtl8126_pci_inst *)ndev->priv;
    if (!inst->initialized || inst->core.stopped) {
        return -ENODEV;
    }
    return rtl8126_core_tx_with_copy(&inst->core, p->tot_len, rtl8126_copy_from_pbuf, p);
}

static int rtl8126_rx_deliver_lwip(void *ctx, const uint8_t *frame, uint16_t len)
{
    struct net_device *ndev = (struct net_device *)ctx;
    struct pbuf *p = pbuf_alloc(PBUF_RAW, len, PBUF_POOL);
    if (!p) {
        return -ENOMEM;
    }
    if (pbuf_take(p, frame, len) != ERR_OK) {
        pbuf_free(p);
        return -EIO;
    }
    if (net_receive(ndev, p) != 0) {
        pbuf_free(p);
        return -EIO;
    }
    return 0;
}

static unsigned rtl8126_net_poll_rx(struct net_device *ndev, unsigned budget)
{
    if (!ndev || !ndev->priv) {
        return 0U;
    }
    struct rtl8126_pci_inst *inst = (struct rtl8126_pci_inst *)ndev->priv;
    if (!inst->initialized || inst->core.stopped) {
        return 0U;
    }
    /* Refresh link state during poll so NIC_POLL mode tracks cable plug/unplug. */
    bool prev_link = inst->core.link_up;
    bool cur_link = rtl8126_core_update_link(&inst->core);
    if (cur_link != prev_link) {
        net_device_set_link(ndev, cur_link);
    }
    unsigned processed = rtl8126_core_poll_rx(&inst->core, budget, rtl8126_rx_deliver_lwip, ndev);
    if (inst->core.irq_enabled) {
        uint32_t sts = rtl_r32(&inst->core, RTL8126_REG_INTR_STATUS);
        if (sts != 0U && sts != 0xFFFFFFFFU) {
            rtl_w32(&inst->core, RTL8126_REG_INTR_STATUS, sts);
        }
        if (inst->core.rx_unavail_masked) {
            inst->core.rx_unavail_masked = false;
            rtl_w32(&inst->core, RTL8126_REG_INTR_MASK, RTL8126_INTR_DEFAULT_MASK);
        }
    }
    return processed;
}

static bool rtl8126_net_get_link(struct net_device *ndev)
{
    if (!ndev || !ndev->priv) {
        return false;
    }
    struct rtl8126_pci_inst *inst = (struct rtl8126_pci_inst *)ndev->priv;
    if (!inst->initialized || inst->core.stopped) {
        return false;
    }
    return rtl8126_core_update_link(&inst->core);
}

static int rtl8126_net_stop(struct net_device *ndev)
{
    if (!ndev || !ndev->priv) {
        return 0;
    }
    struct rtl8126_pci_inst *inst = (struct rtl8126_pci_inst *)ndev->priv;
    return rtl8126_core_stop(&inst->core);
}

static uint64_t rtl8126_net_get_irq_count(const struct net_device *ndev)
{
    if (!ndev || !ndev->priv) {
        return 0ULL;
    }
    const struct rtl8126_pci_inst *inst = (const struct rtl8126_pci_inst *)ndev->priv;
    return inst->core.irq_count;
}

static const struct net_device_ops s_rtl8126_net_ops = {
    .xmit          = rtl8126_net_xmit,
    .poll_rx       = rtl8126_net_poll_rx,
    .get_link      = rtl8126_net_get_link,
    .stop          = rtl8126_net_stop,
    .get_irq_count = rtl8126_net_get_irq_count,
};

static int rtl8126_probe(struct pci_device *pdev, const struct pci_device_id *id)
{
    (void)id;
    if (!pdev) {
        return -EINVAL;
    }

    /* Enable Memory Space + Bus Master (UEFI BiosV1.4 leaves Command=0x0000). */
    pci_set_decode(pdev, false, true);
    pci_set_bus_master(pdev, true);

    uint64_t mmio_phys = 0ULL;
    void *mmio_virt = NULL;
    int rc = devm_pci_map_bar_mmio(pdev, 2U, RTL8126_MMIO_SIZE, &mmio_phys, &mmio_virt, NULL);
    if (rc != 0 || !mmio_virt) {
        log_warn("rtl8126: %04x:%02x:%02x.%u BAR2 map failed (rc=%d)\n",
                 (unsigned)pdev->domain, (unsigned)pdev->bus,
                 (unsigned)pdev->slot, (unsigned)pdev->fn, rc);
        pci_set_bus_master(pdev, false);
        pci_set_decode(pdev, false, false);
        return (rc != 0) ? rc : -ENODEV;
    }

    struct rtl8126_pci_inst *inst =
        (struct rtl8126_pci_inst *)devm_kzalloc(&pdev->dev, sizeof(*inst));
    if (!inst) {
        pci_set_bus_master(pdev, false);
        pci_set_decode(pdev, false, false);
        return -ENOMEM;
    }
    (void)devm_quarantine_retain_ptr(&pdev->dev, inst);

    inst->pdev = pdev;
    inst->mmio_phys = mmio_phys;
    inst->mmio = (volatile uint8_t *)mmio_virt;
    inst->core.ops = s_rtl8126_pci_ops;
    inst->core.ops_ctx = inst;

    rc = rtl8126_alloc_dma(inst);
    if (rc != 0) {
        pci_set_bus_master(pdev, false);
        pci_set_decode(pdev, false, false);
        return rc;
    }

    rc = rtl8126_core_init_hw(&inst->core);
    if (rc != 0) {
        log_warn("rtl8126: %04x:%02x:%02x.%u HW init failed (rc=%d)\n",
                 (unsigned)pdev->domain, (unsigned)pdev->bus,
                 (unsigned)pdev->slot, (unsigned)pdev->fn, rc);
        rtl8126_free_dma(inst);
        pci_set_bus_master(pdev, false);
        pci_set_decode(pdev, false, false);
        return rc;
    }

    pdev->driver_data = inst;

    /* Interrupt mode selection: MSI-X -> MSI -> INTx -> POLL fallback. */
    struct devm_pci_irq_info irq_info;
    memset(&irq_info, 0, sizeof(irq_info));
    if (devm_pci_request_irq(pdev, PCI_IRQ_FLAG_MSIX | PCI_IRQ_FLAG_MSI,
                             rtl8126_irq_handler, inst, "rtl8126", &irq_info) == 0) {
        inst->irq_mode = NIC_MSIX;
        inst->irq_handle = irq_info.handle;
        inst->msix_owned = true;
    } else {
        uint32_t intx_gsi = 0U;
        if (pci_route_gsi(pdev, &intx_gsi) == 0 &&
            devm_request_irq(&pdev->dev, intx_gsi, rtl8126_irq_handler,
                             inst, "rtl8126") == 0) {
            (void)pci_set_intx(pdev, true);
            inst->irq_mode = NIC_INTX;
            inst->gsi = intx_gsi;
            inst->intx_owned = true;
        } else {
            inst->irq_mode = NIC_POLL;
            (void)pci_set_intx(pdev, false);
        }
    }

    if (inst->irq_mode != NIC_POLL) {
        rtl8126_core_enable_irq(&inst->core, true);
    } else {
        rtl8126_core_enable_irq(&inst->core, false);
    }

    struct net_device *ndev =
        (struct net_device *)devm_kzalloc(&pdev->dev, sizeof(*ndev));
    if (!ndev) {
        rc = -ENOMEM;
        goto err_unwind;
    }
    snprintf(ndev->name, sizeof(ndev->name), "eth%u", net_device_count());
    memcpy(ndev->mac, inst->core.mac, 6);
    ndev->mtu = RTL8126_MTU_DEFAULT;
    ndev->link_up = inst->core.link_up;
    ndev->parent = &pdev->dev;
    ndev->ops = &s_rtl8126_net_ops;
    ndev->priv = inst;
    ndev->irq_mode = inst->irq_mode;

    inst->initialized = true;
    rc = net_device_register(ndev);
    if (rc != 0) {
        devm_kfree(&pdev->dev, ndev);
        goto err_unwind;
    }
    inst->ndev = ndev;

    log_info("rtl8126: %s (%04x:%02x:%02x.%u) MAC %02x:%02x:%02x:%02x:%02x:%02x link=%s speed=%uMbps irq=%s\n",
             ndev->name,
             (unsigned)pdev->domain, (unsigned)pdev->bus,
             (unsigned)pdev->slot, (unsigned)pdev->fn,
             inst->core.mac[0], inst->core.mac[1], inst->core.mac[2],
             inst->core.mac[3], inst->core.mac[4], inst->core.mac[5],
             inst->core.link_up ? "UP" : "DOWN",
             (unsigned)inst->core.speed_mbps,
             inst->irq_mode == NIC_MSIX ? "MSIX" :
             inst->irq_mode == NIC_INTX ? "INTX" : "POLL");
    return 0;

err_unwind:
    {
        int stop_rc = rtl8126_core_stop(&inst->core);
        bool unsafe = (stop_rc == DEVICE_UNSAFE);
        if (unsafe) {
            device_quarantine(&pdev->dev, inst);
            log_err("rtl8126: device unresponsive during probe unwind; DMA pages retained\n");
        }
        pci_interrupts_disable(pdev);
        if (inst->msix_owned) {
            devm_pci_free_irq(pdev, inst->irq_handle);
            inst->irq_handle = NULL;
            inst->msix_owned = false;
        }
        if (inst->intx_owned) {
            devm_free_irq(&pdev->dev, inst->gsi, inst);
            inst->intx_owned = false;
        }
        pci_set_bus_master(pdev, false);
        pci_set_decode(pdev, false, false);
        if (!unsafe) {
            rtl8126_free_dma(inst);
        }
        pdev->driver_data = NULL;
    }
    return rc;
}

static void rtl8126_remove(struct pci_device *pdev)
{
    if (!pdev) {
        return;
    }
    struct rtl8126_pci_inst *inst = (struct rtl8126_pci_inst *)pdev->driver_data;
    if (!inst) {
        return;
    }

    int stop_rc = rtl8126_core_stop(&inst->core);
    pci_interrupts_disable(pdev);

    if (inst->msix_owned) {
        devm_pci_free_irq(pdev, inst->irq_handle);
        inst->irq_handle = NULL;
        inst->msix_owned = false;
    }
    if (inst->intx_owned) {
        devm_free_irq(&pdev->dev, inst->gsi, inst);
        inst->intx_owned = false;
    }

    if (inst->ndev) {
        net_device_unregister_boot(inst->ndev);
        devm_kfree(&pdev->dev, inst->ndev);
        inst->ndev = NULL;
    }

    pci_set_bus_master(pdev, false);
    if (stop_rc == DEVICE_UNSAFE) {
        device_quarantine(&pdev->dev, inst);
        log_err("rtl8126: device unresponsive during teardown; DMA pages retained\n");
    } else {
        rtl8126_free_dma(inst);
    }

    if (!pdev->dev.quarantined) {
        pdev->driver_data = NULL;
    }
}

static void rtl8126_shutdown(struct pci_device *pdev)
{
    if (!pdev) {
        return;
    }
    struct rtl8126_pci_inst *inst = (struct rtl8126_pci_inst *)pdev->driver_data;
    if (inst) {
        (void)rtl8126_core_stop(&inst->core);
    }
    pci_interrupts_disable(pdev);
    pci_set_bus_master(pdev, false);
}

static const struct pci_device_id s_rtl8126_ids[] = {
    {
        .vendor      = RTL8126_VENDOR_ID,
        .device      = RTL8126_DEVICE_ID,
        .subvendor   = PCI_ID_ANY,
        .subdevice   = PCI_ID_ANY,
        .class_value = 0U,
        .class_mask  = 0U,
    },
};

const struct pci_driver rtl8126_pci_driver = {
    .name     = "rtl8126",
    .id_table = s_rtl8126_ids,
    .id_count = sizeof(s_rtl8126_ids) / sizeof(s_rtl8126_ids[0]),
    .probe    = rtl8126_probe,
    .remove   = rtl8126_remove,
    .shutdown = rtl8126_shutdown,
};

PCI_DRIVER_DECLARE(rtl8126_pci_driver);

#endif /* !OS01_HOST_TEST */
