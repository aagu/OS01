/* kernel/driver/cadence_gem.c — Architecture-neutral Cadence GEM (MACB) Gigabit NIC driver */
#include <driver/cadence_gem.h>
#include <net/device.h>
#include <device/device.h>
#include <arch/spinlock.h>
#include <ipc/mbox.h>
#include <log/log.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#ifndef OS01_HOST_TEST
#include <lwip/pbuf.h>
#endif

/* ── Cadence GEM Register Offsets ──────────────────────────────────────── */
#define GEM_NCR          0x0000U
#define GEM_NCFGR        0x0004U
#define GEM_NSR          0x0008U
#define GEM_USRIO        0x000CU
#define GEM_DMACFG       0x0010U
#define GEM_TSR          0x0014U
#define GEM_RBQP         0x0018U
#define GEM_TBQP         0x001CU
#define GEM_RSR          0x0020U
#define GEM_ISR          0x0024U
#define GEM_IER          0x0028U
#define GEM_IDR          0x002CU
#define GEM_IMR          0x0030U
#define GEM_MAN          0x0034U
#define GEM_HRB          0x0080U
#define GEM_HRT          0x0084U
#define GEM_SA1B         0x0088U
#define GEM_SA1T         0x008CU
#define GEM_SA2B         0x0090U
#define GEM_SA4T         0x00A4U
#define GEM_MID          0x00FCU
#define GEM_DCFG1        0x0280U
#define GEM_DCFG6        0x0294U
#define GEM_TBQPH        0x04C8U
#define GEM_RBQPH        0x04D4U
#define GEM_IDR_Q(q)     (0x0620U + 4U * ((q) - 1U))

/* GEM_NCR bits */
#define GEM_NCR_RE       (1U << 2)
#define GEM_NCR_TE       (1U << 3)
#define GEM_NCR_MPE      (1U << 4)
#define GEM_NCR_CLRSTAT  (1U << 5)
#define GEM_NCR_TSTART   (1U << 9)
#define GEM_NCR_THALT    (1U << 10)

/* GEM_NCFGR bits */
#define GEM_NCFGR_SPD        (1U << 0)
#define GEM_NCFGR_FD         (1U << 1)
#define GEM_NCFGR_GBE        (1U << 10)
#define GEM_NCFGR_RLCE       (1U << 16)
#define GEM_NCFGR_DRFCS      (1U << 17)
#define GEM_NCFGR_CLK_DIV128 (6U << 18)
#define GEM_NCFGR_DBW_SHIFT  21U

/* GEM_NSR bits */
#define GEM_NSR_IDLE     (1U << 2)

/* GEM_USRIO bits */
#define GEM_USRIO_RGMII  (1U << 0)
#define GEM_USRIO_CLKEN  (1U << 1)

/* GEM_DMACFG bits */
#define GEM_DMACFG_FBLDO_INCR16 0x10U
#define GEM_DMACFG_RXBMS_FULL   (3U << 8)
#define GEM_DMACFG_TXPBMS       (1U << 10)
#define GEM_DMACFG_DRBS_2048    (0x20U << 16)
#define GEM_DMACFG_DDRP         (1U << 24)

/* GEM_TSR bits */
#define GEM_TSR_UBR      (1U << 0)
#define GEM_TSR_COL      (1U << 1)
#define GEM_TSR_RLE      (1U << 2)
#define GEM_TSR_TGO      (1U << 3)
#define GEM_TSR_BEX      (1U << 4)
#define GEM_TSR_COMP     (1U << 5)
#define GEM_TSR_UND      (1U << 6)
#define GEM_TSR_HRESP    (1U << 8)
#define GEM_TSR_FATAL    (GEM_TSR_UND | GEM_TSR_RLE | GEM_TSR_BEX | GEM_TSR_HRESP)

/* GEM_RSR bits */
#define GEM_RSR_BNA      (1U << 0)
#define GEM_RSR_REC      (1U << 1)
#define GEM_RSR_OVR      (1U << 2)
#define GEM_RSR_HNO      (1U << 3)

/* GEM_ISR/IER/IDR/IMR bits */
#define GEM_INT_RCOMP    (1U << 1)
#define GEM_INT_RXUBR    (1U << 2)
#define GEM_INT_TXUBR    (1U << 3)
#define GEM_INT_TUND     (1U << 4)
#define GEM_INT_RLE      (1U << 5)
#define GEM_INT_TXERR    (1U << 6)
#define GEM_INT_TCOMP    (1U << 7)
#define GEM_INT_ROVR     (1U << 10)
#define GEM_INT_HRESP    (1U << 11)
/* Strictly omit GEM_INT_TCOMP: TX reclaim runs on xmit/poll_rx */
#define GEM_INT_ENABLED_MASK (GEM_INT_RCOMP | GEM_INT_RXUBR | GEM_INT_ROVR)

/* GEM_MAN Clause 22 fields */
#define GEM_MAN_SOF_C22  (1U << 30)
#define GEM_MAN_RW_WRITE (1U << 28)
#define GEM_MAN_RW_READ  (2U << 28)
#define GEM_MAN_CODE     (2U << 16)

/* Standard IEEE 802.3 Clause 22 PHY registers */
#define MII_BMCR         0x00U
#define MII_BMSR         0x01U
#define MII_PHYSID1      0x02U
#define MII_PHYSID2      0x03U
#define MII_ADVERTISE    0x04U
#define MII_LPA          0x05U
#define MII_CTRL1000     0x09U
#define MII_STAT1000     0x0AU

#define BMCR_ANRESTART   0x0200U
#define BMCR_ISOLATE     0x0400U
#define BMCR_PDOWN       0x0800U
#define BMCR_ANENABLE    0x1000U

#define BMSR_LSTATUS     0x0004U

#define ADVERTISE_10HALF    0x0020U
#define ADVERTISE_10FULL    0x0040U
#define ADVERTISE_100HALF   0x0080U
#define ADVERTISE_100FULL   0x0100U

#define CTRL1000_1000HALF   0x0100U
#define CTRL1000_1000FULL   0x0200U
#define STAT1000_1000HALF   0x0400U
#define STAT1000_1000FULL   0x0800U

/* Broadcom BCM54213PE PHY identification & shadow registers */
#define BCM54213PE_ID1        0x600DU
#define BCM54213PE_ID2_MASK   0xFFF0U
#define BCM54213PE_ID2_VAL    0x84A0U
#define BCM_REG_AUXCTL        0x18U
#define BCM_AUXCTL_SHDW_MISC  0x0007U
#define BCM_AUXCTL_MISC_RXDLY 0x0100U
#define BCM_REG_SHADOW        0x1CU
#define BCM_SHDW_CLK_CTL      0x03U
#define BCM_CLK_CTL_TXDLY     0x0200U

/* Ring & buffer geometry (64-byte cacheline aligned, 8 descriptors/line) */
#define GEM_RING_SIZE       64U
#define GEM_RING_MASK       (GEM_RING_SIZE - 1U)
#define GEM_DESCS_PER_LINE  8U
#define GEM_LINE_BYTES      64U
#define GEM_BUF_STRIDE      2048U
#define GEM_DMA_PAGE_SIZE   4096U
#define GEM_BUF_PAGES       (GEM_RING_SIZE / 2U) /* 32 pages = 64 x 2048 B */
#define GEM_POLL_BATCH      16U
#define GEM_FRAME_MIN_RX    14U
#define GEM_FRAME_MIN_TX    60U
#define GEM_FRAME_MAX       1518U

/* Descriptor bits (32-bit standard Cadence GEM format) */
#define GEM_RXADDR_USED     (1U << 0)
#define GEM_RXADDR_WRAP     (1U << 1)
#define GEM_RXCTRL_LEN_MASK 0x1FFFU
#define GEM_RXCTRL_SOF      (1U << 14)
#define GEM_RXCTRL_EOF      (1U << 15)

#define GEM_TXCTRL_LEN_MASK 0x3FFFU
#define GEM_TXCTRL_LAST     (1U << 15)
#define GEM_TXCTRL_WRAP     (1U << 30)
#define GEM_TXCTRL_USED     (1U << 31)

struct gem_desc {
    uint32_t addr;
    uint32_t ctrl;
};
_Static_assert(sizeof(struct gem_desc) == 8, "32-bit GEM descriptor must be 8 bytes");

struct cadence_gem_dev {
    char name[32];
    const struct cadence_gem_platform_ops *ops;
    void *ops_ctx;
    uint32_t dcache_line_size;
    uint8_t phy_mode;
    uint8_t phy_addr;
    uint8_t mac[6];

    bool irq_clear_on_read;
    uint32_t ncfgr_dbw;
    uint32_t queue_mask;

    /* Operation gate (strictly outermost lock, never held across MMIO) */
    spinlock_T op_lock;
    bool ready;
    bool stopping;
    bool retired;
    bool reset_confirmed;
    uint32_t active_ops;

    /* Per-path locks (never nested with each other) */
    spinlock_T rx_lock;
    spinlock_T tx_lock;
    spinlock_T mdio_lock;

    /* DMA allocations (66 pages total: 1 RX ring + 1 TX ring + 32 RX buf + 32 TX buf) */
    struct cadence_gem_dma_buf rx_ring_buf;
    struct cadence_gem_dma_buf tx_ring_buf;
    struct cadence_gem_dma_buf rx_buf_pages[GEM_BUF_PAGES];
    struct cadence_gem_dma_buf tx_buf_pages[GEM_BUF_PAGES];
    struct gem_desc *rx_ring;
    struct gem_desc *tx_ring;

    /* RX cacheline batch-sentinel state */
    uint32_t rx_head;
    uint32_t rx_sentinel_line;

    /* TX same-cacheline exclusive submission state */
    uint32_t tx_head;
    uint32_t tx_tail;
    uint32_t tx_inflight;
    bool tx_fault;
    uint32_t tx_err_logs;

    /* Link & IRQ state */
    bool link_up;
    uint32_t speed_mbps;
    bool full_duplex;
    uint64_t last_link_poll_ms;
    void *irq;
    uint64_t irq_count;

    /* Stats */
    uint64_t rx_drops;
    uint64_t tx_recoveries;

    struct net_device *ndev;
    bool ndev_registered;
};

/* ── Platform MMIO / DMA helpers ───────────────────────────────────────── */

static inline uint32_t gem_read32(const struct cadence_gem_dev *inst, uint32_t off)
{
    return inst->ops->read32(inst->ops_ctx, off);
}

static inline void gem_write32(const struct cadence_gem_dev *inst, uint32_t off, uint32_t val)
{
    inst->ops->write32(inst->ops_ctx, off, val);
}

static inline void gem_dma_sync(const struct cadence_gem_dev *inst, void *va, size_t len,
                                enum cadence_gem_dma_dir dir)
{
    inst->ops->dma_sync(inst->ops_ctx, va, len, dir);
}

static inline uint8_t *gem_rx_buf_va(const struct cadence_gem_dev *inst, uint32_t idx)
{
    return (uint8_t *)inst->rx_buf_pages[idx >> 1].va + (size_t)(idx & 1U) * GEM_BUF_STRIDE;
}

static inline uint32_t gem_rx_buf_pa(const struct cadence_gem_dev *inst, uint32_t idx)
{
    return (uint32_t)(inst->rx_buf_pages[idx >> 1].pa + (uint64_t)(idx & 1U) * GEM_BUF_STRIDE);
}

static inline uint8_t *gem_tx_buf_va(const struct cadence_gem_dev *inst, uint32_t idx)
{
    return (uint8_t *)inst->tx_buf_pages[idx >> 1].va + (size_t)(idx & 1U) * GEM_BUF_STRIDE;
}

static inline uint32_t gem_tx_buf_pa(const struct cadence_gem_dev *inst, uint32_t idx)
{
    return (uint32_t)(inst->tx_buf_pages[idx >> 1].pa + (uint64_t)(idx & 1U) * GEM_BUF_STRIDE);
}

static bool gem_mac_valid(const uint8_t mac[6])
{
    bool all_zero = true;
    bool all_ff = true;
    for (int i = 0; i < 6; i++) {
        if (mac[i] != 0x00U)
            all_zero = false;
        if (mac[i] != 0xFFU)
            all_ff = false;
    }
    if (all_zero || all_ff)
        return false;
    return (mac[0] & 0x01U) == 0U; /* unicast */
}

static void gem_copy_from_pbuf(uint8_t *dst, const struct pbuf *p, uint16_t len)
{
    uint16_t copied = 0U;
    for (const struct pbuf *q = p; q && copied < len; q = q->next) {
        uint16_t chunk = q->len;
        if (chunk > (uint16_t)(len - copied))
            chunk = (uint16_t)(len - copied);
        if (chunk > 0U && q->payload) {
            memcpy(dst + copied, q->payload, chunk);
            copied = (uint16_t)(copied + chunk);
        }
    }
    if (copied < len)
        memset(dst + copied, 0, (size_t)(len - copied));
}

static bool gem_copy_to_pbuf(struct pbuf *p, const uint8_t *src, uint16_t len)
{
    uint16_t copied = 0U;
    for (struct pbuf *q = p; q && copied < len; q = q->next) {
        uint16_t chunk = q->len;
        if (chunk > (uint16_t)(len - copied))
            chunk = (uint16_t)(len - copied);
        if (chunk > 0U) {
            if (!q->payload)
                return false;
            memcpy(q->payload, src + copied, chunk);
            copied = (uint16_t)(copied + chunk);
        }
    }
    return copied == len;
}

/* ── Operation gate ────────────────────────────────────────────────────── */

static bool op_enter(struct cadence_gem_dev *inst)
{
    uint64_t flags = spin_lock_irqsave(&inst->op_lock);
    bool ok = inst->ready && !inst->stopping && !inst->retired;
    if (ok)
        inst->active_ops++;
    spin_unlock_irqrestore(&inst->op_lock, flags);
    return ok;
}

static void op_leave(struct cadence_gem_dev *inst)
{
    uint64_t flags = spin_lock_irqsave(&inst->op_lock);
    if (inst->active_ops > 0U)
        inst->active_ops--;
    spin_unlock_irqrestore(&inst->op_lock, flags);
}

/* ── Hardware helpers (quiesce, MDIO, PHY) ─────────────────────────────── */

static void gem_mask_all_irqs(const struct cadence_gem_dev *inst)
{
    gem_write32(inst, GEM_IDR, 0xFFFFFFFFU);
    if ((inst->queue_mask & 0xFEU) != 0U) {
        for (uint32_t q = 1U; q <= 7U; q++) {
            if ((inst->queue_mask & (1U << q)) != 0U)
                gem_write32(inst, GEM_IDR_Q(q), 0xFFFFFFFFU);
        }
    }
}

static bool gem_wait_tgo_clear(const struct cadence_gem_dev *inst, uint32_t timeout_us)
{
    for (uint32_t elapsed = 0U; elapsed <= timeout_us; elapsed += 10U) {
        if ((gem_read32(inst, GEM_TSR) & GEM_TSR_TGO) == 0U)
            return true;
        if (elapsed < timeout_us)
            inst->ops->udelay(inst->ops_ctx, 10U);
    }
    return (gem_read32(inst, GEM_TSR) & GEM_TSR_TGO) == 0U;
}

static bool gem_mdio_wait_idle_locked(const struct cadence_gem_dev *inst)
{
    for (uint32_t elapsed = 0U; elapsed <= 5000U; elapsed += 10U) {
        if ((gem_read32(inst, GEM_NSR) & GEM_NSR_IDLE) != 0U)
            return true;
        if (elapsed < 5000U)
            inst->ops->udelay(inst->ops_ctx, 10U);
    }
    return (gem_read32(inst, GEM_NSR) & GEM_NSR_IDLE) != 0U;
}

static int gem_mdio_read_locked(const struct cadence_gem_dev *inst, uint8_t phy,
                                uint8_t reg, uint16_t *val_out)
{
    if (!gem_mdio_wait_idle_locked(inst))
        return -ETIMEDOUT;
    uint32_t cmd = GEM_MAN_SOF_C22 | GEM_MAN_RW_READ |
                   ((uint32_t)(phy & 0x1FU) << 23) |
                   ((uint32_t)(reg & 0x1FU) << 18) |
                   GEM_MAN_CODE;
    gem_write32(inst, GEM_MAN, cmd);
    if (!gem_mdio_wait_idle_locked(inst))
        return -ETIMEDOUT;
    *val_out = (uint16_t)(gem_read32(inst, GEM_MAN) & 0xFFFFU);
    return 0;
}

static int gem_mdio_write_locked(const struct cadence_gem_dev *inst, uint8_t phy,
                                 uint8_t reg, uint16_t val)
{
    if (!gem_mdio_wait_idle_locked(inst))
        return -ETIMEDOUT;
    uint32_t cmd = GEM_MAN_SOF_C22 | GEM_MAN_RW_WRITE |
                   ((uint32_t)(phy & 0x1FU) << 23) |
                   ((uint32_t)(reg & 0x1FU) << 18) |
                   GEM_MAN_CODE | (uint32_t)val;
    gem_write32(inst, GEM_MAN, cmd);
    if (!gem_mdio_wait_idle_locked(inst))
        return -ETIMEDOUT;
    return 0;
}

static int gem_configure_bcm54213pe_locked(struct cadence_gem_dev *inst)
{
    bool rx_delay = (inst->phy_mode == CADENCE_GEM_PHY_MODE_RGMII_ID ||
                     inst->phy_mode == CADENCE_GEM_PHY_MODE_RGMII_RXID);
    bool tx_delay = (inst->phy_mode == CADENCE_GEM_PHY_MODE_RGMII_ID ||
                     inst->phy_mode == CADENCE_GEM_PHY_MODE_RGMII_TXID);

    /* 1. RX clock delay: AUXCTL (0x18) shadow 0x07 (MISC) */
    uint16_t aux_val = 0U;
    int rc = gem_mdio_write_locked(inst, inst->phy_addr, BCM_REG_AUXCTL,
                                   (uint16_t)((BCM_AUXCTL_SHDW_MISC << 12) | BCM_AUXCTL_SHDW_MISC));
    if (rc != 0)
        return rc;
    rc = gem_mdio_read_locked(inst, inst->phy_addr, BCM_REG_AUXCTL, &aux_val);
    if (rc != 0)
        return rc;
    if (rx_delay)
        aux_val |= BCM_AUXCTL_MISC_RXDLY;
    else
        aux_val &= (uint16_t)~BCM_AUXCTL_MISC_RXDLY;
    uint16_t aux_wr = (uint16_t)((aux_val & (uint16_t)~0x0007U) | 0x8000U | BCM_AUXCTL_SHDW_MISC);
    rc = gem_mdio_write_locked(inst, inst->phy_addr, BCM_REG_AUXCTL, aux_wr);
    if (rc != 0)
        return rc;

    /* 2. TX clock delay: Shadow 0x1C selector 0x03 (CLK_CTL) */
    uint16_t shdw_val = 0U;
    rc = gem_mdio_write_locked(inst, inst->phy_addr, BCM_REG_SHADOW,
                               (uint16_t)(BCM_SHDW_CLK_CTL << 10));
    if (rc != 0)
        return rc;
    rc = gem_mdio_read_locked(inst, inst->phy_addr, BCM_REG_SHADOW, &shdw_val);
    if (rc != 0)
        return rc;
    uint16_t data = (uint16_t)(shdw_val & 0x03FFU);
    if (tx_delay)
        data |= BCM_CLK_CTL_TXDLY;
    else
        data &= (uint16_t)~BCM_CLK_CTL_TXDLY;
    uint16_t shdw_wr = (uint16_t)(0x8000U | (BCM_SHDW_CLK_CTL << 10) | data);
    return gem_mdio_write_locked(inst, inst->phy_addr, BCM_REG_SHADOW, shdw_wr);
}

static void gem_apply_link_ncfgr(const struct cadence_gem_dev *inst,
                                 uint32_t speed_mbps, bool full_duplex)
{
    uint32_t ncfgr = gem_read32(inst, GEM_NCFGR);
    ncfgr &= ~(GEM_NCFGR_GBE | GEM_NCFGR_SPD | GEM_NCFGR_FD);
    if (speed_mbps == 1000U)
        ncfgr |= GEM_NCFGR_GBE;
    else if (speed_mbps == 100U)
        ncfgr |= GEM_NCFGR_SPD;
    if (full_duplex)
        ncfgr |= GEM_NCFGR_FD;
    gem_write32(inst, GEM_NCFGR, ncfgr);
}

static bool gem_poll_phy_link_locked(struct cadence_gem_dev *inst,
                                     bool *up_out, uint32_t *speed_out, bool *duplex_out)
{
    uint16_t bmsr = 0U;
    /* Double-read BMSR to clear latched link-down status */
    if (gem_mdio_read_locked(inst, inst->phy_addr, MII_BMSR, &bmsr) != 0 ||
        gem_mdio_read_locked(inst, inst->phy_addr, MII_BMSR, &bmsr) != 0)
        return false;

    bool up = (bmsr & BMSR_LSTATUS) != 0U;
    uint32_t speed = 1000U;
    bool duplex = true;

    if (up) {
        uint16_t ctrl1000 = 0U, stat1000 = 0U;
        uint16_t adv = 0U, lpa = 0U;
        (void)gem_mdio_read_locked(inst, inst->phy_addr, MII_CTRL1000, &ctrl1000);
        (void)gem_mdio_read_locked(inst, inst->phy_addr, MII_STAT1000, &stat1000);
        (void)gem_mdio_read_locked(inst, inst->phy_addr, MII_ADVERTISE, &adv);
        (void)gem_mdio_read_locked(inst, inst->phy_addr, MII_LPA, &lpa);

        uint16_t common1000 = (uint16_t)((ctrl1000 << 2) & stat1000);
        uint16_t common = (uint16_t)(adv & lpa);

        if ((common1000 & STAT1000_1000FULL) != 0U) {
            speed = 1000U;
            duplex = true;
        } else if ((common1000 & STAT1000_1000HALF) != 0U) {
            speed = 1000U;
            duplex = false;
        } else if ((common & ADVERTISE_100FULL) != 0U) {
            speed = 100U;
            duplex = true;
        } else if ((common & ADVERTISE_100HALF) != 0U) {
            speed = 100U;
            duplex = false;
        } else if ((common & ADVERTISE_10FULL) != 0U) {
            speed = 10U;
            duplex = true;
        } else if ((common & ADVERTISE_10HALF) != 0U) {
            speed = 10U;
            duplex = false;
        }
    }

    *up_out = up;
    *speed_out = speed;
    *duplex_out = duplex;
    return true;
}

static int gem_phy_init(struct cadence_gem_dev *inst, bool has_phy_addr, uint8_t cfg_phy_addr)
{
    uint64_t flags = spin_lock_irqsave(&inst->mdio_lock);

    /* Enable MDIO management port */
    uint32_t ncr = gem_read32(inst, GEM_NCR);
    gem_write32(inst, GEM_NCR, ncr | GEM_NCR_MPE);

    bool found = false;
    uint8_t found_addr = 0U;
    uint16_t id1 = 0xFFFFU, id2 = 0xFFFFU;

    if (has_phy_addr && cfg_phy_addr <= 31U) {
        if (gem_mdio_read_locked(inst, cfg_phy_addr, MII_PHYSID1, &id1) == 0 &&
            gem_mdio_read_locked(inst, cfg_phy_addr, MII_PHYSID2, &id2) == 0 &&
            id1 != 0xFFFFU && id1 != 0x0000U) {
            found = true;
            found_addr = cfg_phy_addr;
        }
    }

    if (!found) {
        for (uint8_t addr = 0U; addr <= 31U; addr++) {
            uint16_t r1 = 0xFFFFU, r2 = 0xFFFFU;
            if (gem_mdio_read_locked(inst, addr, MII_PHYSID1, &r1) == 0 &&
                gem_mdio_read_locked(inst, addr, MII_PHYSID2, &r2) == 0 &&
                r1 != 0xFFFFU && r1 != 0x0000U) {
                found = true;
                found_addr = addr;
                id1 = r1;
                id2 = r2;
                break;
            }
        }
    }

    if (!found) {
        spin_unlock_irqrestore(&inst->mdio_lock, flags);
        log_err("[%s] no PHY detected on MDIO bus\n", inst->name);
        return -ENODEV;
    }

    inst->phy_addr = found_addr;
    log_info("[%s] PHY addr=%u id=0x%04x%04x\n",
             inst->name, (unsigned)found_addr, (unsigned)id1, (unsigned)id2);

    if (id1 == BCM54213PE_ID1 && (id2 & BCM54213PE_ID2_MASK) == BCM54213PE_ID2_VAL) {
        int rc = gem_configure_bcm54213pe_locked(inst);
        if (rc != 0) {
            spin_unlock_irqrestore(&inst->mdio_lock, flags);
            log_err("[%s] BCM54213PE RGMII delay config failed rc=%d\n", inst->name, rc);
            return rc;
        }
    }

    /* Clear power-down / isolate and ensure auto-negotiation is enabled */
    uint16_t bmcr = 0U;
    if (gem_mdio_read_locked(inst, inst->phy_addr, MII_BMCR, &bmcr) == 0) {
        uint16_t new_bmcr = (uint16_t)((bmcr & ~(BMCR_PDOWN | BMCR_ISOLATE)) | BMCR_ANENABLE);
        if ((bmcr & (BMCR_PDOWN | BMCR_ISOLATE | BMCR_ANENABLE)) != BMCR_ANENABLE)
            new_bmcr |= BMCR_ANRESTART;
        if (new_bmcr != bmcr)
            (void)gem_mdio_write_locked(inst, inst->phy_addr, MII_BMCR, new_bmcr);
    }

    /* Bounded 200 ms wait for initial link up */
    bool up = false;
    uint32_t speed = 1000U;
    bool duplex = true;
    for (uint32_t ms = 0U; ms < 200U; ms += 10U) {
        if (gem_poll_phy_link_locked(inst, &up, &speed, &duplex) && up)
            break;
        inst->ops->udelay(inst->ops_ctx, 10000U);
    }

    inst->link_up = up;
    inst->speed_mbps = speed;
    inst->full_duplex = duplex;
    if (up)
        gem_apply_link_ncfgr(inst, speed, duplex);
    inst->last_link_poll_ms = inst->ops->monotonic_ms(inst->ops_ctx);

    spin_unlock_irqrestore(&inst->mdio_lock, flags);
    log_info("[%s] initial link %s speed=%u duplex=%s\n",
             inst->name, up ? "up" : "down", (unsigned)speed,
             duplex ? "full" : "half");
    return 0;
}

/* ── DMA allocation & ring setup ───────────────────────────────────────── */

static void gem_free_dma_pages(struct cadence_gem_dev *inst)
{
    for (uint32_t i = 0U; i < GEM_BUF_PAGES; i++) {
        if (inst->tx_buf_pages[i].va) {
            inst->ops->dma_free(inst->ops_ctx, &inst->tx_buf_pages[i]);
            memset(&inst->tx_buf_pages[i], 0, sizeof(inst->tx_buf_pages[i]));
        }
    }
    for (uint32_t i = 0U; i < GEM_BUF_PAGES; i++) {
        if (inst->rx_buf_pages[i].va) {
            inst->ops->dma_free(inst->ops_ctx, &inst->rx_buf_pages[i]);
            memset(&inst->rx_buf_pages[i], 0, sizeof(inst->rx_buf_pages[i]));
        }
    }
    if (inst->tx_ring_buf.va) {
        inst->ops->dma_free(inst->ops_ctx, &inst->tx_ring_buf);
        memset(&inst->tx_ring_buf, 0, sizeof(inst->tx_ring_buf));
        inst->tx_ring = NULL;
    }
    if (inst->rx_ring_buf.va) {
        inst->ops->dma_free(inst->ops_ctx, &inst->rx_ring_buf);
        memset(&inst->rx_ring_buf, 0, sizeof(inst->rx_ring_buf));
        inst->rx_ring = NULL;
    }
}

static int gem_alloc_dma_page(struct cadence_gem_dev *inst, struct cadence_gem_dma_buf *out)
{
    memset(out, 0, sizeof(*out));
    int rc = inst->ops->dma_alloc(inst->ops_ctx, GEM_DMA_PAGE_SIZE, GEM_LINE_BYTES, out);
    if (rc != 0)
        return rc;
    if (!out->va || out->pa == 0ULL || (out->pa & (GEM_LINE_BYTES - 1ULL)) != 0ULL ||
        out->size < GEM_DMA_PAGE_SIZE ||
        out->pa + GEM_DMA_PAGE_SIZE > 0x100000000ULL) {
        inst->ops->dma_free(inst->ops_ctx, out);
        memset(out, 0, sizeof(*out));
        return -EIO;
    }
    return 0;
}

static int gem_alloc_and_init_rings(struct cadence_gem_dev *inst)
{
    int rc = gem_alloc_dma_page(inst, &inst->rx_ring_buf);
    if (rc != 0)
        goto fail;
    rc = gem_alloc_dma_page(inst, &inst->tx_ring_buf);
    if (rc != 0)
        goto fail;
    for (uint32_t i = 0U; i < GEM_BUF_PAGES; i++) {
        rc = gem_alloc_dma_page(inst, &inst->rx_buf_pages[i]);
        if (rc != 0)
            goto fail;
    }
    for (uint32_t i = 0U; i < GEM_BUF_PAGES; i++) {
        rc = gem_alloc_dma_page(inst, &inst->tx_buf_pages[i]);
        if (rc != 0)
            goto fail;
    }

    inst->rx_ring = (struct gem_desc *)inst->rx_ring_buf.va;
    inst->tx_ring = (struct gem_desc *)inst->tx_ring_buf.va;

    /* RX ring: slots 0..55 hardware-owned (USED=0), slots 56..63 CPU sentinel line (USED=1) */
    for (uint32_t i = 0U; i < GEM_RING_SIZE; i++) {
        uint32_t addr = gem_rx_buf_pa(inst, i);
        if (i >= GEM_RING_SIZE - GEM_DESCS_PER_LINE)
            addr |= GEM_RXADDR_USED;
        if (i == GEM_RING_SIZE - 1U)
            addr |= GEM_RXADDR_WRAP;
        inst->rx_ring[i].addr = addr;
        inst->rx_ring[i].ctrl = 0U;
    }
    for (uint32_t i = 0U; i < GEM_RING_SIZE - GEM_DESCS_PER_LINE; i++) {
        gem_dma_sync(inst, gem_rx_buf_va(inst, i), GEM_BUF_STRIDE,
                     CADENCE_GEM_DMA_FROM_DEVICE_PREP);
    }
    gem_dma_sync(inst, inst->rx_ring, GEM_RING_SIZE * sizeof(struct gem_desc),
                 CADENCE_GEM_DMA_TO_DEVICE);
    inst->rx_head = 0U;
    inst->rx_sentinel_line = (GEM_RING_SIZE / GEM_DESCS_PER_LINE) - 1U; /* line 7 */

    /* TX ring: all 64 slots CPU-owned (USED=1), slot 63 WRAP=1 */
    for (uint32_t i = 0U; i < GEM_RING_SIZE; i++) {
        inst->tx_ring[i].addr = 0U;
        inst->tx_ring[i].ctrl = GEM_TXCTRL_USED | ((i == GEM_RING_SIZE - 1U) ? GEM_TXCTRL_WRAP : 0U);
    }
    gem_dma_sync(inst, inst->tx_ring, GEM_RING_SIZE * sizeof(struct gem_desc),
                 CADENCE_GEM_DMA_TO_DEVICE);
    inst->tx_head = 0U;
    inst->tx_tail = 0U;
    inst->tx_inflight = 0U;
    inst->tx_fault = false;

    gem_write32(inst, GEM_RBQP, (uint32_t)inst->rx_ring_buf.pa);
    gem_write32(inst, GEM_TBQP, (uint32_t)inst->tx_ring_buf.pa);
    return 0;

fail:
    gem_free_dma_pages(inst);
    return rc;
}

/* ── TX reclaim & recovery (caller holds tx_lock) ──────────────────────── */

static void tx_reclaim_locked(struct cadence_gem_dev *inst)
{
    while (inst->tx_inflight > 0U) {
        uint32_t line_base = inst->tx_tail & ~(GEM_DESCS_PER_LINE - 1U);
        gem_dma_sync(inst, &inst->tx_ring[line_base], GEM_LINE_BYTES,
                     CADENCE_GEM_DMA_FROM_DEVICE_DONE);
        uint32_t ctrl = inst->tx_ring[inst->tx_tail].ctrl;
        if ((ctrl & GEM_TXCTRL_USED) == 0U)
            break;
        inst->tx_tail = (inst->tx_tail + 1U) & GEM_RING_MASK;
        inst->tx_inflight--;
    }
}

static int tx_recover_fatal_locked(struct cadence_gem_dev *inst, uint32_t tsr)
{
    /* Step 1: Halt TX first and wait bounded 2 ms for TGO == 0 */
    uint32_t ncr = gem_read32(inst, GEM_NCR);
    gem_write32(inst, GEM_NCR, ncr | GEM_NCR_THALT);
    if (!gem_wait_tgo_clear(inst, 2000U)) {
        inst->tx_fault = true;
        log_err("[%s] TX fatal recovery timeout (tsr=0x%x); TX queue faulted\n",
                inst->name, (unsigned)tsr);
        return -EIO;
    }

    /* Step 2: Clear TE only after TGO == 0 */
    ncr = gem_read32(inst, GEM_NCR);
    gem_write32(inst, GEM_NCR, ncr & ~(GEM_NCR_TE | GEM_NCR_THALT));

    /* Step 3: Reinitialize all 64 TX descriptors to USED=1 and sync */
    for (uint32_t i = 0U; i < GEM_RING_SIZE; i++) {
        inst->tx_ring[i].addr = 0U;
        inst->tx_ring[i].ctrl = GEM_TXCTRL_USED | ((i == GEM_RING_SIZE - 1U) ? GEM_TXCTRL_WRAP : 0U);
    }
    gem_dma_sync(inst, inst->tx_ring, GEM_RING_SIZE * sizeof(struct gem_desc),
                 CADENCE_GEM_DMA_TO_DEVICE);
    inst->tx_head = 0U;
    inst->tx_tail = 0U;
    inst->tx_inflight = 0U;

    /* Step 4: Restore TBQP/TBQPH and W1C TSR */
    gem_write32(inst, GEM_TBQPH, 0U);
    gem_write32(inst, GEM_TBQP, (uint32_t)inst->tx_ring_buf.pa);
    gem_write32(inst, GEM_TSR, 0xFFFFFFFFU);

    /* Step 5: Re-enable TE */
    ncr = gem_read32(inst, GEM_NCR);
    gem_write32(inst, GEM_NCR, ncr | GEM_NCR_TE);

    inst->tx_recoveries++;
    if (inst->tx_err_logs < 8U) {
        inst->tx_err_logs++;
        log_warn("[%s] TX fatal error recovered (tsr=0x%x, count=%lu)\n",
                 inst->name, (unsigned)tsr, (unsigned long)inst->tx_recoveries);
    }
    return 0;
}

/* ── net_device_ops implementation ─────────────────────────────────────── */

static int cadence_gem_xmit(struct net_device *dev, struct pbuf *p)
{
    if (!dev || !dev->priv || !p || p->tot_len == 0U)
        return -EINVAL;
    if (p->tot_len > GEM_FRAME_MAX)
        return -EMSGSIZE;

    struct cadence_gem_dev *inst = (struct cadence_gem_dev *)dev->priv;
    if (!op_enter(inst))
        return -ENETDOWN;

    uint64_t flags = spin_lock_irqsave(&inst->tx_lock);

    /* Fast-fail if a previous fatal TX recovery timed out */
    if (inst->tx_fault) {
        spin_unlock_irqrestore(&inst->tx_lock, flags);
        op_leave(inst);
        return -EIO;
    }

    /* Detect and recover from fatal TX errors */
    uint32_t tsr = gem_read32(inst, GEM_TSR);
    if ((tsr & GEM_TSR_FATAL) != 0U) {
        int rrc = tx_recover_fatal_locked(inst, tsr);
        if (rrc != 0) {
            spin_unlock_irqrestore(&inst->tx_lock, flags);
            op_leave(inst);
            return rrc;
        }
    }

    tx_reclaim_locked(inst);

    /* Same-cacheline exclusive submission invariant:
     * Never write desc[tx_head] while any in-flight descriptor shares its 64-byte line. */
    uint32_t head_line = inst->tx_head & ~(GEM_DESCS_PER_LINE - 1U);
    bool line_busy = (inst->tx_inflight > 0U) &&
                     (((inst->tx_head & (GEM_DESCS_PER_LINE - 1U)) != 0U) ||
                      ((inst->tx_tail & ~(GEM_DESCS_PER_LINE - 1U)) == head_line));

    if (line_busy) {
        for (uint32_t elapsed = 0U; elapsed < 100U; elapsed += 10U) {
            inst->ops->udelay(inst->ops_ctx, 10U);
            tx_reclaim_locked(inst);
            line_busy = (inst->tx_inflight > 0U) &&
                        (((inst->tx_head & (GEM_DESCS_PER_LINE - 1U)) != 0U) ||
                         ((inst->tx_tail & ~(GEM_DESCS_PER_LINE - 1U)) == head_line));
            if (!line_busy)
                break;
        }
        if (line_busy) {
            spin_unlock_irqrestore(&inst->tx_lock, flags);
            op_leave(inst);
            return -EBUSY;
        }
    }

    uint32_t slot = inst->tx_head;
    uint16_t frame_len = p->tot_len;
    uint16_t tx_len = (frame_len < GEM_FRAME_MIN_TX) ? GEM_FRAME_MIN_TX : frame_len;
    uint8_t *buf_va = gem_tx_buf_va(inst, slot);

    gem_copy_from_pbuf(buf_va, p, frame_len);
    if (frame_len < GEM_FRAME_MIN_TX)
        memset(buf_va + frame_len, 0, (size_t)(GEM_FRAME_MIN_TX - frame_len));

    gem_dma_sync(inst, buf_va, (size_t)tx_len, CADENCE_GEM_DMA_TO_DEVICE);

    inst->tx_ring[slot].addr = gem_tx_buf_pa(inst, slot);
    inst->tx_ring[slot].ctrl = ((uint32_t)tx_len & GEM_TXCTRL_LEN_MASK) |
                               GEM_TXCTRL_LAST |
                               ((slot == GEM_RING_SIZE - 1U) ? GEM_TXCTRL_WRAP : 0U);
    gem_dma_sync(inst, &inst->tx_ring[head_line], GEM_LINE_BYTES,
                 CADENCE_GEM_DMA_TO_DEVICE);

    inst->tx_head = (slot + 1U) & GEM_RING_MASK;
    inst->tx_inflight++;

    uint32_t ncr = gem_read32(inst, GEM_NCR);
    gem_write32(inst, GEM_NCR, ncr | GEM_NCR_TSTART);

    spin_unlock_irqrestore(&inst->tx_lock, flags);
    op_leave(inst);
    return 0;
}

static void rx_rearm_sentinel_locked(struct cadence_gem_dev *inst, uint32_t sentinel_line)
{
    uint32_t base = sentinel_line * GEM_DESCS_PER_LINE;
    for (uint32_t i = 0U; i < GEM_DESCS_PER_LINE; i++) {
        uint32_t slot = base + i;
        gem_dma_sync(inst, gem_rx_buf_va(inst, slot), GEM_BUF_STRIDE,
                     CADENCE_GEM_DMA_FROM_DEVICE_PREP);
        uint32_t addr = gem_rx_buf_pa(inst, slot);
        if (slot == GEM_RING_SIZE - 1U)
            addr |= GEM_RXADDR_WRAP;
        inst->rx_ring[slot].addr = addr;
        inst->rx_ring[slot].ctrl = 0U;
    }
    gem_dma_sync(inst, &inst->rx_ring[base], GEM_LINE_BYTES,
                 CADENCE_GEM_DMA_TO_DEVICE);
}

static void gem_maybe_refresh_link(struct cadence_gem_dev *inst, struct net_device *dev)
{
    uint64_t now_ms = inst->ops->monotonic_ms(inst->ops_ctx);
    if (now_ms - inst->last_link_poll_ms < 1000ULL)
        return;

    bool changed = false;
    bool new_up = false;
    uint32_t new_speed = 1000U;
    bool new_duplex = true;

    uint64_t flags = spin_lock_irqsave(&inst->mdio_lock);
    if (now_ms - inst->last_link_poll_ms >= 1000ULL) {
        inst->last_link_poll_ms = now_ms;
        if (gem_poll_phy_link_locked(inst, &new_up, &new_speed, &new_duplex)) {
            if (new_up != inst->link_up ||
                (new_up && (new_speed != inst->speed_mbps || new_duplex != inst->full_duplex))) {
                inst->link_up = new_up;
                inst->speed_mbps = new_speed;
                inst->full_duplex = new_duplex;
                if (new_up)
                    gem_apply_link_ncfgr(inst, new_speed, new_duplex);
                changed = true;
            }
        }
    }
    spin_unlock_irqrestore(&inst->mdio_lock, flags);

    if (changed) {
        log_info("[%s] link %s speed=%u duplex=%s\n",
                 inst->name, new_up ? "up" : "down",
                 (unsigned)new_speed, new_duplex ? "full" : "half");
        net_device_set_link(dev, new_up);
    }
}

static unsigned cadence_gem_poll_rx(struct net_device *dev, unsigned budget)
{
    if (!dev || !dev->priv || budget == 0U)
        return 0U;

    struct cadence_gem_dev *inst = (struct cadence_gem_dev *)dev->priv;
    if (!op_enter(inst))
        return 0U;

    unsigned delivered = 0U;
    while (delivered < budget) {
        struct pbuf *batch[GEM_POLL_BATCH];
        unsigned batch_cnt = 0U;
        unsigned batch_limit = budget - delivered;
        if (batch_limit > GEM_POLL_BATCH)
            batch_limit = GEM_POLL_BATCH;

        bool exhausted = false;
        uint64_t rflags = spin_lock_irqsave(&inst->rx_lock);

        uint32_t synced_line = UINT32_MAX;
        while (batch_cnt < batch_limit) {
            uint32_t line = inst->rx_head / GEM_DESCS_PER_LINE;
            if (line != synced_line) {
                gem_dma_sync(inst, &inst->rx_ring[line * GEM_DESCS_PER_LINE],
                             GEM_LINE_BYTES, CADENCE_GEM_DMA_FROM_DEVICE_DONE);
                synced_line = line;
            }

            uint32_t addr = inst->rx_ring[inst->rx_head].addr;
            if ((addr & GEM_RXADDR_USED) == 0U) {
                exhausted = true;
                break;
            }

            uint32_t ctrl = inst->rx_ring[inst->rx_head].ctrl;
            uint32_t len = ctrl & GEM_RXCTRL_LEN_MASK;
            bool valid_frame = ((ctrl & (GEM_RXCTRL_SOF | GEM_RXCTRL_EOF)) ==
                                (GEM_RXCTRL_SOF | GEM_RXCTRL_EOF)) &&
                               (len >= GEM_FRAME_MIN_RX) && (len <= GEM_FRAME_MAX);

            if (valid_frame) {
                uint8_t *buf_va = gem_rx_buf_va(inst, inst->rx_head);
                gem_dma_sync(inst, buf_va, (size_t)len, CADENCE_GEM_DMA_FROM_DEVICE_DONE);
                struct pbuf *p = pbuf_alloc(PBUF_RAW, (uint16_t)len, PBUF_POOL);
                if (p) {
                    if (gem_copy_to_pbuf(p, buf_va, (uint16_t)len)) {
                        batch[batch_cnt++] = p;
                    } else {
                        pbuf_free(p);
                        inst->rx_drops++;
                    }
                } else {
                    inst->rx_drops++;
                }
            } else {
                inst->rx_drops++;
            }

            /* Advance rx_head WITHOUT writing to current line L */
            inst->rx_head = (inst->rx_head + 1U) & GEM_RING_MASK;
            if ((inst->rx_head & (GEM_DESCS_PER_LINE - 1U)) == 0U) {
                /* Entire line L consumed: rearm previous sentinel line S, then L becomes sentinel */
                rx_rearm_sentinel_locked(inst, inst->rx_sentinel_line);
                inst->rx_sentinel_line = line;
            }
        }

        uint32_t rsr = gem_read32(inst, GEM_RSR);
        if ((rsr & (GEM_RSR_BNA | GEM_RSR_OVR)) != 0U)
            gem_write32(inst, GEM_RSR, rsr & (GEM_RSR_BNA | GEM_RSR_OVR));

        spin_unlock_irqrestore(&inst->rx_lock, rflags);

        for (unsigned i = 0U; i < batch_cnt; i++) {
            if (net_receive(dev, batch[i]) != 0)
                pbuf_free(batch[i]);
            delivered++;
        }

        if (exhausted || batch_cnt == 0U)
            break;
    }

    /* Opportunistic lightweight TX reclaim */
    if (__atomic_load_n(&inst->tx_inflight, __ATOMIC_RELAXED) > 0U) {
        uint64_t tflags = spin_lock_irqsave(&inst->tx_lock);
        if (!inst->tx_fault)
            tx_reclaim_locked(inst);
        spin_unlock_irqrestore(&inst->tx_lock, tflags);
    }

    /* Throttled 1 Hz PHY link poll */
    gem_maybe_refresh_link(inst, dev);

    op_leave(inst);
    return delivered;
}

static bool cadence_gem_get_link(struct net_device *dev)
{
    if (!dev || !dev->priv)
        return false;
    struct cadence_gem_dev *inst = (struct cadence_gem_dev *)dev->priv;
    return __atomic_load_n(&inst->link_up, __ATOMIC_ACQUIRE);
}

static uint64_t cadence_gem_get_irq_count(const struct net_device *dev)
{
    if (!dev || !dev->priv)
        return 0ULL;
    const struct cadence_gem_dev *inst = (const struct cadence_gem_dev *)dev->priv;
    return __atomic_load_n(&inst->irq_count, __ATOMIC_ACQUIRE);
}

/* ── ISR ───────────────────────────────────────────────────────────────── */

static void cadence_gem_irq(void *arg)
{
    struct cadence_gem_dev *inst = (struct cadence_gem_dev *)arg;
    if (!inst)
        return;

    uint32_t isr = gem_read32(inst, GEM_ISR);
    if (!inst->irq_clear_on_read && isr != 0U)
        gem_write32(inst, GEM_ISR, isr);

    if ((isr & GEM_INT_ENABLED_MASK) != 0U) {
        __atomic_fetch_add(&inst->irq_count, 1ULL, __ATOMIC_RELAXED);
        sys_mbox_wake();
    }
}

/* ── Safe shutdown & rollback ──────────────────────────────────────────── */

static int cadence_gem_quiesce_and_stop(struct cadence_gem_dev *inst, bool irq_committed)
{
    /* 1. Mask all GEM interrupts and verify GEM_IMR against GEM_INT_ENABLED_MASK */
    gem_mask_all_irqs(inst);
    uint32_t imr = gem_read32(inst, GEM_IMR);
    bool device_mask_verified = ((imr & GEM_INT_ENABLED_MASK) == GEM_INT_ENABLED_MASK);

    /* 2. Release or abort IRQ if held */
    bool irq_quiescent = true;
    if (inst->irq != NULL) {
        int irq_rc = -EIO;
        if (irq_committed && inst->ops->irq_release)
            irq_rc = inst->ops->irq_release(inst->ops_ctx, inst->irq, device_mask_verified);
        else if (!irq_committed && inst->ops->irq_abort)
            irq_rc = inst->ops->irq_abort(inst->ops_ctx, inst->irq, device_mask_verified);
        inst->irq = NULL;
        if (irq_rc != 0)
            irq_quiescent = false;
    }

    /* 3. Halt TX and disable RE/TE, wait TGO == 0 (10 ms), confirm NCR & (RE | TE) == 0 */
    gem_write32(inst, GEM_NCR, GEM_NCR_THALT);
    bool tgo_clear = gem_wait_tgo_clear(inst, 10000U);
    uint32_t ncr_rb = gem_read32(inst, GEM_NCR);
    bool dma_stopped = tgo_clear && ((ncr_rb & (GEM_NCR_RE | GEM_NCR_TE)) == 0U);

    /* 4. Free all 66 DMA pages ONLY if every quiescence condition is confirmed */
    if (device_mask_verified && irq_quiescent && dma_stopped) {
        gem_free_dma_pages(inst);
        uint64_t flags = spin_lock_irqsave(&inst->op_lock);
        inst->reset_confirmed = true;
        spin_unlock_irqrestore(&inst->op_lock, flags);
        return 0;
    }

    uint64_t flags = spin_lock_irqsave(&inst->op_lock);
    inst->retired = true;
    spin_unlock_irqrestore(&inst->op_lock, flags);
    log_err("[%s] stop failed quiescence (mask=%u irq=%u dma=%u); DMA pages retained\n",
            inst->name, (unsigned)device_mask_verified,
            (unsigned)irq_quiescent, (unsigned)dma_stopped);
    return DEVICE_UNSAFE;
}

static int cadence_gem_stop(struct net_device *dev)
{
    if (!dev || !dev->priv)
        return -EINVAL;
    struct cadence_gem_dev *inst = (struct cadence_gem_dev *)dev->priv;

    if (inst->ops->is_bsp && !inst->ops->is_bsp(inst->ops_ctx))
        return -EPERM;

    uint64_t flags = spin_lock_irqsave(&inst->op_lock);
    if (inst->retired) {
        spin_unlock_irqrestore(&inst->op_lock, flags);
        return DEVICE_UNSAFE;
    }
    if (inst->reset_confirmed) {
        spin_unlock_irqrestore(&inst->op_lock, flags);
        return 0;
    }
    inst->ready = false;
    inst->stopping = true;
    if (inst->active_ops != 0U) {
        spin_unlock_irqrestore(&inst->op_lock, flags);
        return -EAGAIN;
    }
    spin_unlock_irqrestore(&inst->op_lock, flags);

    return cadence_gem_quiesce_and_stop(inst, true);
}

static const struct net_device_ops s_cadence_gem_net_ops = {
    .xmit          = cadence_gem_xmit,
    .poll_rx       = cadence_gem_poll_rx,
    .get_link      = cadence_gem_get_link,
    .stop          = cadence_gem_stop,
    .get_irq_count = cadence_gem_get_irq_count,
};

/* ── Probe & Remove ────────────────────────────────────────────────────── */

int cadence_gem_probe(const struct cadence_gem_config *cfg, struct cadence_gem_dev **out)
{
    if (!cfg || !out || !cfg->ops)
        return -EINVAL;
    *out = NULL;

    const struct cadence_gem_platform_ops *ops = cfg->ops;
    if (!ops->read32 || !ops->write32 || !ops->dma_alloc || !ops->dma_free ||
        !ops->dma_sync || !ops->udelay || !ops->monotonic_ms)
        return -EINVAL;

    /* Step 1: D-cache line size guard & hardware ID */
    if (cfg->dcache_line_size == 0U || cfg->dcache_line_size > GEM_LINE_BYTES ||
        (GEM_LINE_BYTES % cfg->dcache_line_size) != 0U) {
        log_err("[%s] unsupported dcache_line_size=%u (require <= 64 and divisor of 64)\n",
                cfg->name ? cfg->name : "cadence-gem", (unsigned)cfg->dcache_line_size);
        return -ENOTSUP;
    }

    uint32_t mid = ops->read32(cfg->ops_ctx, GEM_MID);
    uint32_t idnum = (mid >> 16) & 0xFFFU;
    if (mid == 0xFFFFFFFFU || idnum < 2U) {
        log_err("[%s] invalid GEM_MID=0x%08x\n",
                cfg->name ? cfg->name : "cadence-gem", (unsigned)mid);
        return -ENODEV;
    }

    uint32_t dcfg1 = ops->read32(cfg->ops_ctx, GEM_DCFG1);
    uint32_t dcfg6 = ops->read32(cfg->ops_ctx, GEM_DCFG6);
    uint32_t dbwdef = (dcfg1 >> 25) & 0x7U;
    uint32_t ncfgr_dbw = (dbwdef == 4U) ? 2U : ((dbwdef == 2U) ? 1U : 0U);

    struct cadence_gem_dev *inst = (struct cadence_gem_dev *)calloc(1, sizeof(*inst));
    if (!inst)
        return -ENOMEM;

    const char *label = (cfg->name && cfg->name[0]) ? cfg->name : "cadence-gem";
    strncpy(inst->name, label, sizeof(inst->name) - 1U);
    inst->name[sizeof(inst->name) - 1U] = '\0';

    inst->ops = ops;
    inst->ops_ctx = cfg->ops_ctx;
    inst->dcache_line_size = cfg->dcache_line_size;
    inst->phy_mode = (cfg->phy_mode == CADENCE_GEM_PHY_MODE_UNKNOWN)
                         ? CADENCE_GEM_PHY_MODE_RGMII_ID
                         : cfg->phy_mode;
    inst->irq_clear_on_read = ((dcfg1 >> 23) & 1U) != 0U;
    inst->ncfgr_dbw = ncfgr_dbw;
    inst->queue_mask = dcfg6 & 0xFFU;

    spin_init(&inst->op_lock);
    spin_init(&inst->rx_lock);
    spin_init(&inst->tx_lock);
    spin_init(&inst->mdio_lock);

    /* Step 2: Quiesce any firmware/UEFI residual DMA & IRQ state */
    gem_mask_all_irqs(inst);
    gem_write32(inst, GEM_NCR, GEM_NCR_THALT);
    if (!gem_wait_tgo_clear(inst, 10000U)) {
        log_err("[%s] initial TGO clear timeout\n", inst->name);
        free(inst);
        return -ETIMEDOUT;
    }
    uint32_t isr_init = gem_read32(inst, GEM_ISR);
    if (!inst->irq_clear_on_read && isr_init != 0U)
        gem_write32(inst, GEM_ISR, isr_init);
    gem_write32(inst, GEM_TSR, 0xFFFFFFFFU);
    gem_write32(inst, GEM_RSR, 0xFFFFFFFFU);
    gem_write32(inst, GEM_NCR, GEM_NCR_CLRSTAT);

    /* Step 3: Determine MAC address (DTB preferred, fallback to SA1B/SA1T) */
    uint8_t mac[6];
    if (cfg->has_mac && gem_mac_valid(cfg->mac)) {
        memcpy(mac, cfg->mac, 6);
    } else {
        uint32_t sa1b = gem_read32(inst, GEM_SA1B);
        uint32_t sa1t = gem_read32(inst, GEM_SA1T);
        mac[0] = (uint8_t)(sa1b & 0xFFU);
        mac[1] = (uint8_t)((sa1b >> 8) & 0xFFU);
        mac[2] = (uint8_t)((sa1b >> 16) & 0xFFU);
        mac[3] = (uint8_t)((sa1b >> 24) & 0xFFU);
        mac[4] = (uint8_t)(sa1t & 0xFFU);
        mac[5] = (uint8_t)((sa1t >> 8) & 0xFFU);
        if (!gem_mac_valid(mac)) {
            log_err("[%s] no valid unicast MAC in config or SA1\n", inst->name);
            free(inst);
            return -EINVAL;
        }
    }
    memcpy(inst->mac, mac, 6);

    /* Step 4: Configure core MAC & DMA registers */
    gem_write32(inst, GEM_USRIO, GEM_USRIO_RGMII | GEM_USRIO_CLKEN);
    uint32_t ncfgr = GEM_NCFGR_CLK_DIV128 |
                     (inst->ncfgr_dbw << GEM_NCFGR_DBW_SHIFT) |
                     GEM_NCFGR_DRFCS | GEM_NCFGR_RLCE | GEM_NCFGR_FD | GEM_NCFGR_GBE;
    gem_write32(inst, GEM_NCFGR, ncfgr);

    gem_write32(inst, GEM_HRB, 0U);
    gem_write32(inst, GEM_HRT, 0U);
    for (uint32_t off = GEM_SA2B; off <= GEM_SA4T; off += 4U)
        gem_write32(inst, off, 0U);

    uint32_t sa1b_val = (uint32_t)mac[0] | ((uint32_t)mac[1] << 8) |
                        ((uint32_t)mac[2] << 16) | ((uint32_t)mac[3] << 24);
    uint32_t sa1t_val = (uint32_t)mac[4] | ((uint32_t)mac[5] << 8);
    gem_write32(inst, GEM_SA1B, sa1b_val);
    gem_write32(inst, GEM_SA1T, sa1t_val);

    uint32_t dmacfg = GEM_DMACFG_FBLDO_INCR16 | GEM_DMACFG_RXBMS_FULL |
                      GEM_DMACFG_TXPBMS | GEM_DMACFG_DRBS_2048 | GEM_DMACFG_DDRP;
    gem_write32(inst, GEM_DMACFG, dmacfg);
    gem_write32(inst, GEM_TBQPH, 0U);
    gem_write32(inst, GEM_RBQPH, 0U);

    /* Step 5: MDIO & PHY init */
    int rc = gem_phy_init(inst, cfg->has_phy_addr, cfg->phy_addr);
    if (rc != 0) {
        free(inst);
        return rc;
    }

    /* Step 6: Allocate & initialize 66 DMA pages */
    rc = gem_alloc_and_init_rings(inst);
    if (rc != 0) {
        log_err("[%s] DMA ring/buffer allocation failed rc=%d\n", inst->name, rc);
        free(inst);
        return rc;
    }

    /* Step 7: IRQ prepare/commit with NIC_POLL fallback */
    enum nic_irq_mode irq_mode = NIC_POLL;
    if (ops->irq_prepare && ops->irq_commit && ops->irq_abort && ops->irq_release) {
        void *irq_handle = NULL;
        int irc = ops->irq_prepare(inst->ops_ctx, cadence_gem_irq, inst, &irq_handle);
        if (irc == 0 && irq_handle != NULL) {
            inst->irq = irq_handle;
            uint32_t ncr = gem_read32(inst, GEM_NCR);
            gem_write32(inst, GEM_NCR, ncr | GEM_NCR_RE | GEM_NCR_TE);
            gem_write32(inst, GEM_IER, GEM_INT_ENABLED_MASK);

            int crc = ops->irq_commit(inst->ops_ctx, inst->irq);
            if (crc == 0) {
                irq_mode = NIC_MSIX;
            } else {
                gem_mask_all_irqs(inst);
                uint32_t imr = gem_read32(inst, GEM_IMR);
                bool mask_ok = ((imr & GEM_INT_ENABLED_MASK) == GEM_INT_ENABLED_MASK);
                (void)ops->irq_abort(inst->ops_ctx, inst->irq, mask_ok);
                /* Always clear inst->irq so stop() never double-releases */
                inst->irq = NULL;
                irq_mode = NIC_POLL;
                log_warn("[%s] irq_commit failed rc=%d; falling back to NIC_POLL\n",
                         inst->name, crc);
            }
        } else {
            uint32_t ncr = gem_read32(inst, GEM_NCR);
            gem_write32(inst, GEM_NCR, ncr | GEM_NCR_RE | GEM_NCR_TE);
            irq_mode = NIC_POLL;
            log_warn("[%s] irq_prepare failed rc=%d; falling back to NIC_POLL\n",
                     inst->name, irc);
        }
    } else {
        uint32_t ncr = gem_read32(inst, GEM_NCR);
        gem_write32(inst, GEM_NCR, ncr | GEM_NCR_RE | GEM_NCR_TE);
        irq_mode = NIC_POLL;
        log_warn("[%s] no IRQ callbacks; running in NIC_POLL mode\n", inst->name);
    }

    /* Step 8: Allocate and register net_device */
    struct net_device *ndev = (struct net_device *)calloc(1, sizeof(*ndev));
    if (!ndev) {
        int qrc = cadence_gem_quiesce_and_stop(inst, irq_mode == NIC_MSIX);
        if (qrc == 0)
            free(inst);
        return -ENOMEM;
    }

    memcpy(ndev->mac, inst->mac, 6);
    ndev->mtu = 1500U;
    ndev->link_up = inst->link_up;
    ndev->ops = &s_cadence_gem_net_ops;
    ndev->priv = inst;
    ndev->irq_mode = irq_mode;

    inst->ndev = ndev;
    inst->ready = true;

    rc = net_device_register(ndev);
    if (rc != 0) {
        inst->ready = false;
        inst->stopping = true;
        int qrc = cadence_gem_quiesce_and_stop(inst, irq_mode == NIC_MSIX);
        free(ndev);
        inst->ndev = NULL;
        if (qrc == 0)
            free(inst);
        return rc;
    }

    inst->ndev_registered = true;
    *out = inst;
    return 0;
}

int cadence_gem_remove(struct cadence_gem_dev *dev)
{
    if (!dev)
        return -EINVAL;
    int rc = 0;
    if (dev->ndev) {
        rc = cadence_gem_stop(dev->ndev);
        if (rc != 0)
            return rc;
        if (dev->ndev_registered) {
            (void)net_device_unregister_boot(dev->ndev);
            dev->ndev_registered = false;
        }
        free(dev->ndev);
        dev->ndev = NULL;
    } else {
        rc = cadence_gem_quiesce_and_stop(dev, dev->irq != NULL);
        if (rc != 0)
            return rc;
    }
    free(dev);
    return 0;
}

struct net_device *cadence_gem_net_device(struct cadence_gem_dev *dev)
{
    return dev ? dev->ndev : NULL;
}

#ifdef OS01_HOST_TEST
void cadence_gem_test_set_active_ops(struct cadence_gem_dev *dev, uint32_t active_ops)
{
    if (!dev)
        return;
    uint64_t flags = spin_lock_irqsave(&dev->op_lock);
    dev->active_ops = active_ops;
    spin_unlock_irqrestore(&dev->op_lock, flags);
}
#endif
