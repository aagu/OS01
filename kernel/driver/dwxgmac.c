/* kernel/driver/dwxgmac.c — Architecture-neutral Synopsys DesignWare XGMAC v3.01a core driver */
#include <driver/dwxgmac.h>
#include <net/device.h>
#include <device/device.h>
#include <arch/spinlock.h>
#include <log/log.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#ifndef OS01_HOST_TEST
#include <lwip/pbuf.h>
#endif

#define DWXGMAC_POLL_BATCH          16U
#define DWXGMAC_LINK_POLL_MS        500ULL
#define DWXGMAC_SWR_TIMEOUT_US      10000U
#define DWXGMAC_MDIO_TIMEOUT_US     10000U
#define DWXGMAC_STOP_TIMEOUT_US     50000U

struct dwxgmac_dev {
    struct dwxgmac_platform_ops ops;
    void *ops_ctx;
    struct net_device netdev;
    struct dwxgmac_stats stats;

    spinlock_T tx_lock;
    spinlock_T rx_lock;
    spinlock_T mdio_lock;

    struct dwxgmac_desc *rx_ring;
    uint64_t rx_ring_pa;
    uint64_t rx_ring_dma;

    struct dwxgmac_desc *tx_ring;
    uint64_t tx_ring_pa;
    uint64_t tx_ring_dma;

    void *rx_pages_va[DWXGMAC_BUF_PAGES];
    uint64_t rx_pages_pa[DWXGMAC_BUF_PAGES];
    void *tx_pages_va[DWXGMAC_BUF_PAGES];
    uint64_t tx_pages_pa[DWXGMAC_BUF_PAGES];

    uint32_t rx_head;
    uint32_t rx_tail;

    uint32_t tx_head;
    uint32_t tx_tail;
    uint32_t tx_inflight;
    uint8_t tx_line_pending[DWXGMAC_NUM_LINES];

    uint32_t speed_mbps;
    bool full_duplex;
    bool link_up;
    bool netdev_registered;
    bool stopping;
    bool retired;
    uint32_t active_ops;
    uint64_t last_link_poll_ms;
};

/* ── Platform Helper Wrappers ──────────────────────────────────────────── */

static inline uint32_t xgmac_r32(const struct dwxgmac_dev *mac, uint32_t off)
{
    return mac->ops.reg_read32(mac->ops_ctx, off);
}

static inline void xgmac_w32(const struct dwxgmac_dev *mac, uint32_t off, uint32_t val)
{
    mac->ops.reg_write32(mac->ops_ctx, off, val);
}

static inline uint64_t xgmac_xlat(const struct dwxgmac_dev *mac, uint64_t pa)
{
    return mac->ops.dma_addr_xlat ? mac->ops.dma_addr_xlat(mac->ops_ctx, pa) : pa;
}

static inline void xgmac_sync(const struct dwxgmac_dev *mac, void *va, size_t len,
                              enum dwxgmac_dma_sync_dir dir)
{
    if (mac->ops.dma_sync)
        mac->ops.dma_sync(mac->ops_ctx, va, len, dir);
}

static inline void xgmac_udelay(const struct dwxgmac_dev *mac, uint32_t us)
{
    if (mac->ops.udelay)
        mac->ops.udelay(mac->ops_ctx, us);
}

static inline uint64_t xgmac_now_ms(const struct dwxgmac_dev *mac)
{
    return mac->ops.now_ms ? mac->ops.now_ms(mac->ops_ctx) : 0ULL;
}

static inline uint8_t *xgmac_rx_buf_va(const struct dwxgmac_dev *mac, uint32_t idx)
{
    uint32_t page = idx / DWXGMAC_BUFS_PER_PAGE;
    uint32_t slot = idx % DWXGMAC_BUFS_PER_PAGE;
    return (uint8_t *)mac->rx_pages_va[page] + slot * DWXGMAC_BUF_SIZE;
}

static inline uint64_t xgmac_rx_buf_pa(const struct dwxgmac_dev *mac, uint32_t idx)
{
    uint32_t page = idx / DWXGMAC_BUFS_PER_PAGE;
    uint32_t slot = idx % DWXGMAC_BUFS_PER_PAGE;
    return mac->rx_pages_pa[page] + (uint64_t)slot * DWXGMAC_BUF_SIZE;
}

static inline uint8_t *xgmac_tx_buf_va(const struct dwxgmac_dev *mac, uint32_t idx)
{
    uint32_t page = idx / DWXGMAC_BUFS_PER_PAGE;
    uint32_t slot = idx % DWXGMAC_BUFS_PER_PAGE;
    return (uint8_t *)mac->tx_pages_va[page] + slot * DWXGMAC_BUF_SIZE;
}

static inline uint64_t xgmac_tx_buf_pa(const struct dwxgmac_dev *mac, uint32_t idx)
{
    uint32_t page = idx / DWXGMAC_BUFS_PER_PAGE;
    uint32_t slot = idx % DWXGMAC_BUFS_PER_PAGE;
    return mac->tx_pages_pa[page] + (uint64_t)slot * DWXGMAC_BUF_SIZE;
}

/* ── Active-Op Drain Guard ─────────────────────────────────────────────── */

static bool xgmac_op_enter(struct dwxgmac_dev *mac)
{
    if (__atomic_load_n(&mac->stopping, __ATOMIC_ACQUIRE))
        return false;
    __atomic_fetch_add(&mac->active_ops, 1U, __ATOMIC_ACQ_REL);
    if (__atomic_load_n(&mac->stopping, __ATOMIC_ACQUIRE)) {
        __atomic_fetch_sub(&mac->active_ops, 1U, __ATOMIC_RELEASE);
        return false;
    }
    return true;
}

static void xgmac_op_leave(struct dwxgmac_dev *mac)
{
    __atomic_fetch_sub(&mac->active_ops, 1U, __ATOMIC_RELEASE);
}

/* ── pbuf Helpers ──────────────────────────────────────────────────────── */

static bool xgmac_copy_from_pbuf(uint8_t *dst, uint32_t cap, struct pbuf *p, uint32_t *len_out)
{
    uint32_t total = 0U;
    for (struct pbuf *q = p; q != NULL; q = q->next) {
        if (q->len == 0U)
            continue;
        if (total + q->len > cap)
            return false;
        memcpy(dst + total, q->payload, q->len);
        total += q->len;
    }
    *len_out = total;
    return true;
}

static bool xgmac_copy_to_pbuf(struct pbuf *p, const uint8_t *src, uint16_t len)
{
    uint16_t off = 0U;
    for (struct pbuf *q = p; q != NULL && off < len; q = q->next) {
        uint16_t chunk = (q->len < (uint16_t)(len - off)) ? q->len : (uint16_t)(len - off);
        if (chunk > 0U) {
            memcpy(q->payload, src + off, chunk);
            off = (uint16_t)(off + chunk);
        }
    }
    return off == len;
}

/* ── MDIO Clause 22 & Clause 45 ────────────────────────────────────────── */

static int xgmac_mdio_wait_idle(struct dwxgmac_dev *mac)
{
    for (uint32_t waited = 0U; waited < DWXGMAC_MDIO_TIMEOUT_US; waited += 10U) {
        if ((xgmac_r32(mac, XGMAC_MDIO_DATA) & XGMAC_MDIO_DATA_BUSY) == 0U)
            return 0;
        xgmac_udelay(mac, 10U);
    }
    return -ETIMEDOUT;
}

static int xgmac_mdio_xfer(struct dwxgmac_dev *mac, bool is_c45, bool is_write,
                           uint8_t phy, uint8_t mmd, uint16_t reg, uint16_t val)
{
    if (!mac || phy >= 32U)
        return -EINVAL;
    if (!is_c45 && reg >= 32U)
        return -EINVAL;
    if (is_c45 && mmd >= 32U)
        return -EINVAL;

    uint64_t flags = spin_lock_irqsave(&mac->mdio_lock);

    int rc = xgmac_mdio_wait_idle(mac);
    if (rc != 0) {
        spin_unlock_irqrestore(&mac->mdio_lock, flags);
        return rc;
    }

    uint32_t c22p = xgmac_r32(mac, XGMAC_MDIO_C22P);
    if (is_c45)
        c22p &= ~(1U << phy);
    else
        c22p |= (1U << phy);
    xgmac_w32(mac, XGMAC_MDIO_C22P, c22p);

    uint32_t addr = ((uint32_t)phy << XGMAC_MDIO_ADDR_PA_SHIFT) | (uint32_t)reg;
    if (is_c45)
        addr |= ((uint32_t)mmd << XGMAC_MDIO_ADDR_DA_SHIFT);
    xgmac_w32(mac, XGMAC_MDIO_ADDR, addr);

    /* XGMAC v3.01a single-command MDIO requires SADDR (bit 18) with CR=0 */
    uint32_t data = XGMAC_MDIO_DATA_SADDR | XGMAC_MDIO_DATA_BUSY |
                    (is_write ? XGMAC_MDIO_DATA_CMD_WRITE : XGMAC_MDIO_DATA_CMD_READ);
    if (is_write)
        data |= (uint32_t)val;
    xgmac_w32(mac, XGMAC_MDIO_DATA, data);

    rc = xgmac_mdio_wait_idle(mac);
    int result = rc;
    if (rc == 0) {
        result = is_write ? 0 : (int)(xgmac_r32(mac, XGMAC_MDIO_DATA) & XGMAC_MDIO_DATA_GD_MASK);
    }

    spin_unlock_irqrestore(&mac->mdio_lock, flags);
    return result;
}

int dwxgmac_mdio_read_c22(struct dwxgmac_dev *mac, uint8_t phy, uint8_t reg)
{
    return xgmac_mdio_xfer(mac, false, false, phy, 0U, (uint16_t)reg, 0U);
}

int dwxgmac_mdio_write_c22(struct dwxgmac_dev *mac, uint8_t phy, uint8_t reg, uint16_t val)
{
    return xgmac_mdio_xfer(mac, false, true, phy, 0U, (uint16_t)reg, val);
}

int dwxgmac_mdio_read_c45(struct dwxgmac_dev *mac, uint8_t phy, uint8_t mmd, uint16_t reg)
{
    return xgmac_mdio_xfer(mac, true, false, phy, mmd, reg, 0U);
}

int dwxgmac_mdio_write_c45(struct dwxgmac_dev *mac, uint8_t phy, uint8_t mmd, uint16_t reg, uint16_t val)
{
    return xgmac_mdio_xfer(mac, true, true, phy, mmd, reg, val);
}

/* ── RX 4-Descriptor Sentinel-Rotation Refill ──────────────────────────── */

static void xgmac_rx_refill_line_locked(struct dwxgmac_dev *mac, uint32_t line_base)
{
    for (uint32_t i = 0U; i < DWXGMAC_DESCS_PER_LINE; i++) {
        uint32_t idx = (line_base + i) & DWXGMAC_RING_MASK;
        void *buf_va = xgmac_rx_buf_va(mac, idx);
        uint64_t buf_dma = xgmac_xlat(mac, xgmac_rx_buf_pa(mac, idx));
        xgmac_sync(mac, buf_va, DWXGMAC_BUF_SIZE, DWXGMAC_DMA_FROM_DEVICE_PREPARE);
        mac->rx_ring[idx].des0 = (uint32_t)(buf_dma & 0xFFFFFFFFULL);
        mac->rx_ring[idx].des1 = (uint32_t)(buf_dma >> 32);
        mac->rx_ring[idx].des2 = 0U;
        mac->rx_ring[idx].des3 = XGMAC_RDES3_OWN | XGMAC_RDES3_IOC;
    }
    xgmac_sync(mac, &mac->rx_ring[line_base], DWXGMAC_LINE_BYTES, DWXGMAC_DMA_TO_DEVICE);
}

/* ── TX Reclaim (Cache-Line Isolated) ──────────────────────────────────── */

static void xgmac_tx_reclaim_locked(struct dwxgmac_dev *mac)
{
    uint32_t synced_line = UINT32_MAX;
    while (mac->tx_inflight > 0U) {
        uint32_t idx = mac->tx_tail;
        uint32_t line = idx / DWXGMAC_DESCS_PER_LINE;
        if (line != synced_line) {
            xgmac_sync(mac, &mac->tx_ring[line * DWXGMAC_DESCS_PER_LINE],
                       DWXGMAC_LINE_BYTES, DWXGMAC_DMA_FROM_DEVICE_DONE);
            synced_line = line;
        }
        if ((mac->tx_ring[idx].des3 & XGMAC_TDES3_OWN) != 0U)
            break;
        mac->tx_tail = (idx + 1U) & DWXGMAC_RING_MASK;
        mac->tx_inflight--;
        if (mac->tx_line_pending[line] > 0U)
            mac->tx_line_pending[line]--;
    }
}

/* ── net_device_ops Callbacks ──────────────────────────────────────────── */

static int xgmac_net_xmit(struct net_device *dev, struct pbuf *p)
{
    if (!dev || !dev->priv || !p)
        return -EINVAL;

    struct dwxgmac_dev *mac = (struct dwxgmac_dev *)dev->priv;
    if (!xgmac_op_enter(mac))
        return -ENODEV;

    uint64_t flags = spin_lock_irqsave(&mac->tx_lock);

    xgmac_tx_reclaim_locked(mac);

    uint32_t idx = mac->tx_head;
    uint32_t line = idx / DWXGMAC_DESCS_PER_LINE;

    /* Strict non-coherent DMA cache-line isolation: never write a descriptor
     * into a 64-byte line that still has DMA-owned descriptors in flight. */
    if (mac->tx_inflight >= DWXGMAC_RING_SIZE - 1U ||
        mac->tx_line_pending[line] != 0U) {
        mac->stats.tx_drops++;
        spin_unlock_irqrestore(&mac->tx_lock, flags);
        xgmac_op_leave(mac);
        return -EBUSY;
    }

    uint8_t *buf_va = xgmac_tx_buf_va(mac, idx);
    uint32_t len = 0U;
    if (!xgmac_copy_from_pbuf(buf_va, DWXGMAC_FRAME_MAX, p, &len) || len == 0U) {
        mac->stats.tx_drops++;
        spin_unlock_irqrestore(&mac->tx_lock, flags);
        xgmac_op_leave(mac);
        return -EINVAL;
    }

    if (len < 60U) {
        memset(buf_va + len, 0, 60U - len);
        len = 60U;
    }

    xgmac_sync(mac, buf_va, len, DWXGMAC_DMA_TO_DEVICE);

    uint64_t buf_dma = xgmac_xlat(mac, xgmac_tx_buf_pa(mac, idx));
    mac->tx_ring[idx].des0 = (uint32_t)(buf_dma & 0xFFFFFFFFULL);
    mac->tx_ring[idx].des1 = (uint32_t)(buf_dma >> 32);
    mac->tx_ring[idx].des2 = (len & XGMAC_TDES2_HL_B1L_MASK) | XGMAC_TDES2_IOC;
    mac->tx_ring[idx].des3 = (len & XGMAC_TDES3_FL_MASK) |
                             XGMAC_TDES3_FD | XGMAC_TDES3_LD | XGMAC_TDES3_OWN;

    xgmac_sync(mac, &mac->tx_ring[line * DWXGMAC_DESCS_PER_LINE],
               DWXGMAC_LINE_BYTES, DWXGMAC_DMA_TO_DEVICE);

    mac->tx_head = (idx + 1U) & DWXGMAC_RING_MASK;
    mac->tx_inflight++;
    mac->tx_line_pending[line]++;
    mac->stats.tx_packets++;

    uint64_t tail_dma = mac->tx_ring_dma + (uint64_t)mac->tx_head * sizeof(struct dwxgmac_desc);
    xgmac_w32(mac, XGMAC_DMA_CH_TxDESC_TAIL_LPTR(0), (uint32_t)(tail_dma & 0xFFFFFFFFULL));

    spin_unlock_irqrestore(&mac->tx_lock, flags);
    xgmac_op_leave(mac);
    return 0;
}

static unsigned xgmac_net_poll_rx(struct net_device *dev, unsigned budget)
{
    if (!dev || !dev->priv || budget == 0U)
        return 0U;

    struct dwxgmac_dev *mac = (struct dwxgmac_dev *)dev->priv;
    if (!xgmac_op_enter(mac))
        return 0U;

    unsigned delivered = 0U;
    while (delivered < budget) {
        struct pbuf *batch[DWXGMAC_POLL_BATCH];
        unsigned batch_cnt = 0U;
        unsigned batch_limit = budget - delivered;
        if (batch_limit > DWXGMAC_POLL_BATCH)
            batch_limit = DWXGMAC_POLL_BATCH;

        bool exhausted = false;
        uint64_t rflags = spin_lock_irqsave(&mac->rx_lock);

        uint32_t synced_line = UINT32_MAX;
        while (batch_cnt < batch_limit) {
            uint32_t idx = mac->rx_head;
            uint32_t line = idx / DWXGMAC_DESCS_PER_LINE;
            if (line != synced_line) {
                xgmac_sync(mac, &mac->rx_ring[line * DWXGMAC_DESCS_PER_LINE],
                           DWXGMAC_LINE_BYTES, DWXGMAC_DMA_FROM_DEVICE_DONE);
                synced_line = line;
            }

            uint32_t des3 = mac->rx_ring[idx].des3;
            if ((des3 & XGMAC_RDES3_OWN) != 0U) {
                exhausted = true;
                break;
            }

            uint32_t len = des3 & XGMAC_RDES3_PL_MASK;
            bool valid = ((des3 & (XGMAC_RDES3_FD | XGMAC_RDES3_LD)) ==
                          (XGMAC_RDES3_FD | XGMAC_RDES3_LD)) &&
                         ((des3 & XGMAC_RDES3_ES) == 0U) &&
                         (len >= DWXGMAC_FRAME_MIN) && (len <= DWXGMAC_FRAME_MAX);

            if (valid) {
                uint8_t *buf_va = xgmac_rx_buf_va(mac, idx);
                xgmac_sync(mac, buf_va, len, DWXGMAC_DMA_FROM_DEVICE_DONE);
                struct pbuf *p = pbuf_alloc(PBUF_RAW, (uint16_t)len, PBUF_POOL);
                if (p) {
                    if (xgmac_copy_to_pbuf(p, buf_va, (uint16_t)len)) {
                        batch[batch_cnt++] = p;
                        mac->stats.rx_packets++;
                    } else {
                        pbuf_free(p);
                        mac->stats.rx_drops++;
                    }
                } else {
                    mac->stats.rx_drops++;
                }
            } else {
                mac->stats.rx_drops++;
            }

            /* Advance rx_head without modifying current line L */
            mac->rx_head = (idx + 1U) & DWXGMAC_RING_MASK;
            if ((mac->rx_head & (DWXGMAC_DESCS_PER_LINE - 1U)) == 0U) {
                /* Line L is now completely consumed (OWN==0 on all 4 descs) and
                 * becomes the new sentinel. Refill the previous sentinel line at
                 * rx_tail..rx_tail+3 and advance rx_tail by 4. */
                xgmac_rx_refill_line_locked(mac, mac->rx_tail);
                mac->rx_tail = (mac->rx_tail + DWXGMAC_DESCS_PER_LINE) & DWXGMAC_RING_MASK;
                mac->stats.rx_refills++;
                uint64_t tail_dma = mac->rx_ring_dma +
                                    (uint64_t)mac->rx_tail * sizeof(struct dwxgmac_desc);
                xgmac_w32(mac, XGMAC_DMA_CH_RxDESC_TAIL_LPTR(0),
                          (uint32_t)(tail_dma & 0xFFFFFFFFULL));
            }
        }

        spin_unlock_irqrestore(&mac->rx_lock, rflags);

        for (unsigned i = 0U; i < batch_cnt; i++) {
            if (net_receive(dev, batch[i]) != 0)
                pbuf_free(batch[i]);
            delivered++;
        }

        if (exhausted || batch_cnt == 0U)
            break;
    }

    /* Opportunistic TX reclaim */
    uint64_t tflags = spin_lock_irqsave(&mac->tx_lock);
    if (mac->tx_inflight > 0U)
        xgmac_tx_reclaim_locked(mac);
    spin_unlock_irqrestore(&mac->tx_lock, tflags);

    /* Throttled 500 ms link poll */
    if (mac->ops.link_poll) {
        uint64_t now = xgmac_now_ms(mac);
        if (mac->last_link_poll_ms == 0ULL ||
            (now >= mac->last_link_poll_ms &&
             now - mac->last_link_poll_ms >= DWXGMAC_LINK_POLL_MS)) {
            mac->last_link_poll_ms = now;
            mac->ops.link_poll(mac->ops_ctx, mac);
        }
    }

    xgmac_op_leave(mac);
    return delivered;
}

static bool xgmac_net_get_link(struct net_device *dev)
{
    if (!dev || !dev->priv)
        return false;
    struct dwxgmac_dev *mac = (struct dwxgmac_dev *)dev->priv;
    return __atomic_load_n(&mac->link_up, __ATOMIC_ACQUIRE);
}

static int xgmac_net_stop(struct net_device *dev)
{
    if (!dev || !dev->priv)
        return -EINVAL;
    return dwxgmac_stop((struct dwxgmac_dev *)dev->priv);
}

static const struct net_device_ops s_dwxgmac_netdev_ops = {
    .xmit = xgmac_net_xmit,
    .poll_rx = xgmac_net_poll_rx,
    .get_link = xgmac_net_get_link,
    .stop = xgmac_net_stop,
    .get_irq_count = NULL,
};

/* ── DMA Resource Allocation / Cleanup ─────────────────────────────────── */

static void xgmac_free_dma_resources(struct dwxgmac_dev *mac)
{
    for (uint32_t i = 0U; i < DWXGMAC_BUF_PAGES; i++) {
        if (mac->rx_pages_va[i]) {
            mac->ops.dma_free_page(mac->ops_ctx, mac->rx_pages_va[i], mac->rx_pages_pa[i]);
            mac->rx_pages_va[i] = NULL;
            mac->rx_pages_pa[i] = 0ULL;
        }
        if (mac->tx_pages_va[i]) {
            mac->ops.dma_free_page(mac->ops_ctx, mac->tx_pages_va[i], mac->tx_pages_pa[i]);
            mac->tx_pages_va[i] = NULL;
            mac->tx_pages_pa[i] = 0ULL;
        }
    }
    if (mac->rx_ring) {
        mac->ops.dma_free_page(mac->ops_ctx, mac->rx_ring, mac->rx_ring_pa);
        mac->rx_ring = NULL;
        mac->rx_ring_pa = 0ULL;
    }
    if (mac->tx_ring) {
        mac->ops.dma_free_page(mac->ops_ctx, mac->tx_ring, mac->tx_ring_pa);
        mac->tx_ring = NULL;
        mac->tx_ring_pa = 0ULL;
    }
}

static int xgmac_alloc_dma_resources(struct dwxgmac_dev *mac)
{
    void *va = NULL;
    uint64_t pa = 0ULL;

    if (mac->ops.dma_alloc_page(mac->ops_ctx, &va, &pa) != 0 || !va)
        return -ENOMEM;
    memset(va, 0, 4096U);
    mac->rx_ring = (struct dwxgmac_desc *)va;
    mac->rx_ring_pa = pa;
    mac->rx_ring_dma = xgmac_xlat(mac, pa);

    if (mac->ops.dma_alloc_page(mac->ops_ctx, &va, &pa) != 0 || !va)
        goto fail;
    memset(va, 0, 4096U);
    mac->tx_ring = (struct dwxgmac_desc *)va;
    mac->tx_ring_pa = pa;
    mac->tx_ring_dma = xgmac_xlat(mac, pa);

    for (uint32_t i = 0U; i < DWXGMAC_BUF_PAGES; i++) {
        if (mac->ops.dma_alloc_page(mac->ops_ctx, &va, &pa) != 0 || !va)
            goto fail;
        memset(va, 0, 4096U);
        mac->rx_pages_va[i] = va;
        mac->rx_pages_pa[i] = pa;

        if (mac->ops.dma_alloc_page(mac->ops_ctx, &va, &pa) != 0 || !va)
            goto fail;
        memset(va, 0, 4096U);
        mac->tx_pages_va[i] = va;
        mac->tx_pages_pa[i] = pa;
    }
    return 0;

fail:
    xgmac_free_dma_resources(mac);
    return -ENOMEM;
}

/* ── Speed & Link Control ──────────────────────────────────────────────── */

void dwxgmac_set_speed(struct dwxgmac_dev *mac, uint32_t speed_mbps, bool full_duplex)
{
    if (!mac)
        return;

    uint32_t ss = XGMAC_TX_CONFIG_SS_1000;
    if (speed_mbps == 2500U)
        ss = XGMAC_TX_CONFIG_SS_2500;
    else if (speed_mbps == 100U)
        ss = XGMAC_TX_CONFIG_SS_100;
    else if (speed_mbps == 10U)
        ss = XGMAC_TX_CONFIG_SS_10;

    uint32_t tx_cfg = xgmac_r32(mac, XGMAC_TX_CONFIG);
    tx_cfg = (tx_cfg & ~XGMAC_TX_CONFIG_SS_MASK) | ss | XGMAC_TX_CONFIG_JD;
    xgmac_w32(mac, XGMAC_TX_CONFIG, tx_cfg);

    mac->speed_mbps = speed_mbps;
    mac->full_duplex = full_duplex;
}

void dwxgmac_set_link(struct dwxgmac_dev *mac, bool up)
{
    if (!mac)
        return;
    bool prev = __atomic_exchange_n(&mac->link_up, up, __ATOMIC_ACQ_REL);
    if (prev != up && mac->netdev_registered)
        net_device_set_link(&mac->netdev, up);
}

/* ── Initialization & Safe Stop ────────────────────────────────────────── */

static int xgmac_dma_soft_reset(struct dwxgmac_dev *mac)
{
    xgmac_w32(mac, XGMAC_DMA_MODE, XGMAC_DMA_MODE_SWR);
    xgmac_udelay(mac, 100U);
    for (uint32_t waited = 100U; waited < DWXGMAC_SWR_TIMEOUT_US; waited += 100U) {
        if ((xgmac_r32(mac, XGMAC_DMA_MODE) & XGMAC_DMA_MODE_SWR) == 0U)
            return 0;
        xgmac_udelay(mac, 100U);
    }
    return -ETIMEDOUT;
}

int dwxgmac_init(struct dwxgmac_dev **out, const struct dwxgmac_config *cfg)
{
    if (!out || !cfg || !cfg->ops ||
        !cfg->ops->reg_read32 || !cfg->ops->reg_write32 ||
        !cfg->ops->dma_alloc_page || !cfg->ops->dma_free_page)
        return -EINVAL;

    if (cfg->dcache_line_size == 0U ||
        cfg->dcache_line_size > DWXGMAC_LINE_BYTES ||
        (DWXGMAC_LINE_BYTES % cfg->dcache_line_size) != 0U)
        return -EINVAL;

    *out = NULL;

    struct dwxgmac_dev *mac = (struct dwxgmac_dev *)calloc(1U, sizeof(*mac));
    if (!mac)
        return -ENOMEM;

    mac->ops = *cfg->ops;
    mac->ops_ctx = cfg->ops_ctx;
    spin_init(&mac->tx_lock);
    spin_init(&mac->rx_lock);
    spin_init(&mac->mdio_lock);

    int rc = xgmac_dma_soft_reset(mac);
    if (rc != 0) {
        free(mac);
        return rc;
    }

    rc = xgmac_alloc_dma_resources(mac);
    if (rc != 0) {
        free(mac);
        return rc;
    }

    /* Populate RX ring: slots 0..59 DMA-owned, 60..63 sentinel (OWN=0) */
    for (uint32_t line = 0U; line < DWXGMAC_NUM_LINES - 1U; line++)
        xgmac_rx_refill_line_locked(mac, line * DWXGMAC_DESCS_PER_LINE);

    uint32_t sentinel_base = (DWXGMAC_NUM_LINES - 1U) * DWXGMAC_DESCS_PER_LINE;
    memset(&mac->rx_ring[sentinel_base], 0, DWXGMAC_LINE_BYTES);
    xgmac_sync(mac, &mac->rx_ring[sentinel_base], DWXGMAC_LINE_BYTES, DWXGMAC_DMA_TO_DEVICE);
    mac->rx_head = 0U;
    mac->rx_tail = sentinel_base;

    xgmac_sync(mac, mac->tx_ring, DWXGMAC_RING_SIZE * sizeof(struct dwxgmac_desc),
               DWXGMAC_DMA_TO_DEVICE);
    mac->tx_head = 0U;
    mac->tx_tail = 0U;
    mac->tx_inflight = 0U;

    /* Mask all MAC and DMA interrupts (NIC_POLL mode) */
    xgmac_w32(mac, XGMAC_INT_EN, 0U);
    xgmac_w32(mac, XGMAC_DMA_CH_INT_EN(0), 0U);

    /* Configure DMA System Bus Mode (64-bit EAME + AXI bursts) */
    xgmac_w32(mac, XGMAC_DMA_SYSBUS_MODE,
              XGMAC_DMA_SYSBUS_UNDEF | XGMAC_DMA_SYSBUS_BLEN4 |
              XGMAC_DMA_SYSBUS_BLEN8 | XGMAC_DMA_SYSBUS_BLEN16 |
              XGMAC_DMA_SYSBUS_EAME | XGMAC_DMA_SYSBUS_AAL |
              XGMAC_DMA_SYSBUS_RD_OSR_LMT | XGMAC_DMA_SYSBUS_WR_OSR_LMT);

    /* Configure MTL Queue 0 (8 KiB TSF / RSF, RXQ0 -> DMA Ch0) */
    xgmac_w32(mac, XGMAC_MTL_OPMODE, 0U);
    xgmac_w32(mac, XGMAC_MTL_RXQ_DMA_MAP0, 0U);
    xgmac_w32(mac, XGMAC_MTL_TXQ_OPMODE(0),
              XGMAC_MTL_TXQ_TSF | XGMAC_MTL_TXQ_TXQEN_EN | XGMAC_MTL_TXQ_TQS_8K);
    xgmac_w32(mac, XGMAC_MTL_RXQ_OPMODE(0),
              XGMAC_MTL_RXQ_RSF | XGMAC_MTL_RXQ_RQS_8K);

    /* Enable MAC RX Queue 0 (DCB/Generic) — mandatory on XGMAC v3.01a */
    xgmac_w32(mac, XGMAC_RXQ_CTRL0, XGMAC_RXQ_CTRL0_RXQ0EN_DCB);

    /* Program MAC Address 0 (AE bit 31 = 1) */
    uint32_t mac_hi = (uint32_t)cfg->mac[4] | ((uint32_t)cfg->mac[5] << 8) | (1U << 31);
    uint32_t mac_lo = (uint32_t)cfg->mac[0] | ((uint32_t)cfg->mac[1] << 8) |
                      ((uint32_t)cfg->mac[2] << 16) | ((uint32_t)cfg->mac[3] << 24);
    xgmac_w32(mac, XGMAC_ADDR0_HIGH, mac_hi);
    xgmac_w32(mac, XGMAC_ADDR0_LOW, mac_lo);

    /* Program DMA Channel 0 descriptor rings & lengths */
    xgmac_w32(mac, XGMAC_DMA_CH_CONTROL(0), XGMAC_DMA_CH_CTRL_PBLX8);
    xgmac_w32(mac, XGMAC_DMA_CH_TxDESC_HADDR(0), (uint32_t)(mac->tx_ring_dma >> 32));
    xgmac_w32(mac, XGMAC_DMA_CH_TxDESC_LADDR(0), (uint32_t)(mac->tx_ring_dma & 0xFFFFFFFFULL));
    xgmac_w32(mac, XGMAC_DMA_CH_TxDESC_RING_LEN(0), DWXGMAC_RING_SIZE - 1U);
    xgmac_w32(mac, XGMAC_DMA_CH_TxDESC_TAIL_LPTR(0), (uint32_t)(mac->tx_ring_dma & 0xFFFFFFFFULL));

    xgmac_w32(mac, XGMAC_DMA_CH_RxDESC_HADDR(0), (uint32_t)(mac->rx_ring_dma >> 32));
    xgmac_w32(mac, XGMAC_DMA_CH_RxDESC_LADDR(0), (uint32_t)(mac->rx_ring_dma & 0xFFFFFFFFULL));
    /* Erratum: XGMAC v3.01a OWRQ=3 in bits [25:24] of RxDESC_RING_LEN */
    xgmac_w32(mac, XGMAC_DMA_CH_RxDESC_RING_LEN(0),
              (DWXGMAC_RING_SIZE - 1U) | XGMAC_DMA_CH_RX_OWRQ_3);
    uint64_t rx_tail_dma = mac->rx_ring_dma + (uint64_t)mac->rx_tail * sizeof(struct dwxgmac_desc);
    xgmac_w32(mac, XGMAC_DMA_CH_RxDESC_TAIL_LPTR(0), (uint32_t)(rx_tail_dma & 0xFFFFFFFFULL));

    /* Start DMA TX and RX channels (RBSZ = 2048 << 1) */
    xgmac_w32(mac, XGMAC_DMA_CH_TX_CONTROL(0), XGMAC_DMA_CH_TX_PBL_8 | XGMAC_DMA_CH_TX_ST);
    xgmac_w32(mac, XGMAC_DMA_CH_RX_CONTROL(0),
              XGMAC_DMA_CH_RX_PBL_8 | (DWXGMAC_BUF_SIZE << XGMAC_DMA_CH_RX_RBSZ_SHIFT) |
              XGMAC_DMA_CH_RX_SR);
    xgmac_w32(mac, XGMAC_DMA_CH_RxDESC_TAIL_LPTR(0), (uint32_t)(rx_tail_dma & 0xFFFFFFFFULL));

    /* Configure MAC Packet Filter, default 1000M speed, and enable TX/RX */
    xgmac_w32(mac, XGMAC_PACKET_FILTER, XGMAC_PKT_FILTER_PM);
    dwxgmac_set_speed(mac, 1000U, true);
    xgmac_w32(mac, XGMAC_TX_CONFIG, xgmac_r32(mac, XGMAC_TX_CONFIG) | XGMAC_TX_CONFIG_TE);
    xgmac_w32(mac, XGMAC_RX_CONFIG,
              XGMAC_RX_CONFIG_RE | XGMAC_RX_CONFIG_ACS |
              XGMAC_RX_CONFIG_CST | XGMAC_RX_CONFIG_WD);

    /* Register OS01 net_device */
    memset(&mac->netdev, 0, sizeof(mac->netdev));
    if (cfg->name && cfg->name[0] != '\0') {
        size_t n = strlen(cfg->name);
        if (n >= NET_DEVICE_NAME_MAX)
            n = NET_DEVICE_NAME_MAX - 1U;
        memcpy(mac->netdev.name, cfg->name, n);
        mac->netdev.name[n] = '\0';
    } else {
        memcpy(mac->netdev.name, "eth0", 5U);
    }
    memcpy(mac->netdev.mac, cfg->mac, 6U);
    mac->netdev.mtu = 1500U;
    mac->netdev.link_up = false;
    mac->netdev.parent = cfg->parent;
    mac->netdev.ops = &s_dwxgmac_netdev_ops;
    mac->netdev.priv = mac;
    mac->netdev.irq_mode = NIC_POLL;

    rc = net_device_register(&mac->netdev);
    if (rc != 0) {
        (void)dwxgmac_stop(mac);
        if (!mac->retired)
            free(mac);
        return rc;
    }
    mac->netdev_registered = true;

    *out = mac;
    return 0;
}

int dwxgmac_stop(struct dwxgmac_dev *mac)
{
    if (!mac)
        return -EINVAL;
    if (mac->retired)
        return DEVICE_UNSAFE;

    __atomic_store_n(&mac->stopping, true, __ATOMIC_RELEASE);

    /* Wait for any active xmit / poll_rx to finish */
    for (uint32_t waited = 0U; waited < DWXGMAC_STOP_TIMEOUT_US; waited += 100U) {
        if (__atomic_load_n(&mac->active_ops, __ATOMIC_ACQUIRE) == 0U)
            break;
        xgmac_udelay(mac, 100U);
    }

    /* Mask interrupts and disable MAC + DMA TX/RX */
    xgmac_w32(mac, XGMAC_INT_EN, 0U);
    xgmac_w32(mac, XGMAC_DMA_CH_INT_EN(0), 0U);
    xgmac_w32(mac, XGMAC_TX_CONFIG, xgmac_r32(mac, XGMAC_TX_CONFIG) & ~XGMAC_TX_CONFIG_TE);
    xgmac_w32(mac, XGMAC_RX_CONFIG, xgmac_r32(mac, XGMAC_RX_CONFIG) & ~XGMAC_RX_CONFIG_RE);
    xgmac_w32(mac, XGMAC_DMA_CH_TX_CONTROL(0),
              xgmac_r32(mac, XGMAC_DMA_CH_TX_CONTROL(0)) & ~XGMAC_DMA_CH_TX_ST);
    xgmac_w32(mac, XGMAC_DMA_CH_RX_CONTROL(0),
              xgmac_r32(mac, XGMAC_DMA_CH_RX_CONTROL(0)) & ~XGMAC_DMA_CH_RX_SR);

    /* Poll DMA debug status until both TX and RX channels reach STOPPED (0) */
    bool quiesced = false;
    for (uint32_t waited = 0U; waited < DWXGMAC_STOP_TIMEOUT_US; waited += 100U) {
        uint32_t dbg = xgmac_r32(mac, XGMAC_DMA_DEBUG_STATUS0);
        uint32_t txc = xgmac_r32(mac, XGMAC_DMA_CH_TX_CONTROL(0));
        uint32_t rxc = xgmac_r32(mac, XGMAC_DMA_CH_RX_CONTROL(0));
        if ((dbg & (XGMAC_DMA_DBG_TPS0_MASK | XGMAC_DMA_DBG_RPS0_MASK)) == 0U &&
            (txc & XGMAC_DMA_CH_TX_ST) == 0U &&
            (rxc & XGMAC_DMA_CH_RX_SR) == 0U) {
            quiesced = true;
            break;
        }
        xgmac_udelay(mac, 100U);
    }

    if (!quiesced) {
        /* Retain DMA pages to prevent DMA-into-freed-RAM corruption */
        mac->retired = true;
        return DEVICE_UNSAFE;
    }

    xgmac_free_dma_resources(mac);
    return 0;
}

struct net_device *dwxgmac_netdev(struct dwxgmac_dev *mac)
{
    return mac ? &mac->netdev : NULL;
}

const struct dwxgmac_stats *dwxgmac_get_stats(const struct dwxgmac_dev *mac)
{
    return mac ? &mac->stats : NULL;
}
