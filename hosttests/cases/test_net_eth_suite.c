/* @os01-test
 * id: test_net_eth_suite
 * layer: host
 * subsystem: net
 * timing: strict
 * tier: pr
 * link: net-eth-suite
 * scenarios: [net.driver.cadence_gem, net.driver.dwxgmac, net.driver.tc956x]
 */
/* ── Aggregated from test_cadence_gem.c ── */
#include "test_framework.h"
#include <driver/cadence_gem.h>
#include <net/device.h>
#include <device/device.h>
#include <errno.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
extern int posix_memalign(void **memptr, size_t alignment, size_t size);
#include <string.h>

/* ── Symbols required by net_runtime.h / cadence_gem_runtime.h ─────────── */
unsigned fake_poll_budget = 0;
int fake_tcpip_init_calls = 0;
tcpip_init_done_fn fake_tcpip_done_cb = NULL;
void *fake_tcpip_done_arg = NULL;
bool fake_tcpip_auto_callback = true;
int fake_netif_add_calls = 0;
bool fake_netif_add_fail_all = false;
int fake_dhcp_start_calls = 0;
struct netif *fake_dhcp_last_netif = NULL;
int fake_ethernet_input_calls = 0;
struct pbuf *fake_last_rx_pbuf = NULL;
struct netif *fake_last_rx_netif = NULL;
int fake_tcpip_input_calls = 0;
int fake_etharp_output_calls = 0;
int fake_pbuf_free_calls = 0;
int fake_mailbox_lock_held = 0;
int fake_netif_link_up_calls = 0;
int fake_netif_link_down_calls = 0;
int fake_sys_mbox_wake_calls = 0;
bool fake_pbuf_alloc_fail = false;

static uint16_t g_last_rx_len;
static uint8_t g_last_rx_bytes[1600];

err_t ethernet_input(struct pbuf *p, struct netif *netif)
{
    fake_ethernet_input_calls++;
    fake_last_rx_pbuf = p;
    fake_last_rx_netif = netif;
    if (p) {
        g_last_rx_len = p->tot_len;
        if (p->payload && p->len <= sizeof(g_last_rx_bytes))
            memcpy(g_last_rx_bytes, p->payload, p->len);
        pbuf_free(p);
    }
    return ERR_OK;
}

err_t tcpip_input(struct pbuf *p, struct netif *inp) { (void)p; (void)inp; return ERR_OK; }
err_t etharp_output(struct netif *netif, struct pbuf *q, const ip4_addr_t *ipaddr)
{
    (void)netif; (void)q; (void)ipaddr; return ERR_OK;
}

/* ── Mock Cadence GEM + BCM54213PE PHY + DMA + IRQ ─────────────────────── */
#define MOCK_GEM_NCR     0x0000U
#define MOCK_GEM_NCFGR   0x0004U
#define MOCK_GEM_NSR     0x0008U
#define MOCK_GEM_USRIO   0x000CU
#define MOCK_GEM_DMACFG  0x0010U
#define MOCK_GEM_TSR     0x0014U
#define MOCK_GEM_RBQP    0x0018U
#define MOCK_GEM_TBQP    0x001CU
#define MOCK_GEM_RSR     0x0020U
#define MOCK_GEM_ISR     0x0024U
#define MOCK_GEM_IER     0x0028U
#define MOCK_GEM_IDR     0x002CU
#define MOCK_GEM_IMR     0x0030U
#define MOCK_GEM_MAN     0x0034U
#define MOCK_GEM_SA1B    0x0088U
#define MOCK_GEM_SA1T    0x008CU
#define MOCK_GEM_MID     0x00FCU
#define MOCK_GEM_DCFG1   0x0280U
#define MOCK_GEM_DCFG6   0x0294U
#define MOCK_GEM_TBQPH   0x04C8U
#define MOCK_GEM_RBQPH   0x04D4U
#define MOCK_GEM_IDR_Q(q) (0x0620U + 4U * ((q) - 1U))

struct mock_gem_desc {
    uint32_t addr;
    uint32_t ctrl;
};

struct mock_gem {
    uint32_t regs[0x700 / 4];
    uint16_t phy_regs[32];
    uint16_t phy_aux_shdw[8];
    uint16_t phy_shdw_1c[32];
    uint8_t  phy_aux_sel;
    uint8_t  phy_1c_sel;
    uint16_t last_aux_write;
    uint16_t last_1c_write;
    bool     phy_present;
    uint8_t  phy_addr;

    /* Behavioral knobs */
    bool     irq_clear_on_read;
    bool     imr_reserved_zero;
    bool     imr_force_unmasked;
    bool     tgo_stuck;
    bool     ncr_keep_te;
    bool     is_bsp;
    bool     fail_irq_prepare;
    bool     fail_irq_commit;
    int      irq_release_rc;
    uint32_t tx_complete_after_us;
    bool     tx_auto_complete;
    bool     record_tx_recover_order;

    /* Counters & traces */
    uint64_t now_ms;
    uint32_t udelay_total_us;
    uint32_t dma_alloc_count;
    uint32_t dma_free_count;
    uint32_t dma_sync_counts[3];
    uint32_t isr_w1c_writes;
    uint32_t idr_q_writes[8];
    uint32_t tstart_writes;
    uint32_t irq_prepare_calls;
    uint32_t irq_commit_calls;
    uint32_t irq_abort_calls;
    uint32_t irq_release_calls;
    bool     last_irq_release_mask_ok;
    uint32_t recover_seq[8]; /* 1=THALT, 2=TGO_ZERO_WAIT, 3=CLEAR_TE, 4=SET_TE */
    uint32_t recover_seq_len;

    void (*isr_fn)(void *);
    void *isr_arg;
    uint64_t next_dma_pa;

    /* Ring pointers captured on DMA alloc (page 0 = RX ring, page 1 = TX ring) */
    struct mock_gem_desc *rx_ring;
    struct mock_gem_desc *tx_ring;
    uint8_t *rx_pages[32];
    uint8_t *tx_pages[32];
    uint32_t tx_pending_elapsed_us;
    uint32_t tx_hw_idx;
};

static void mock_gem_init(struct mock_gem *m)
{
    memset(m, 0, sizeof(*m));
    m->regs[MOCK_GEM_MID / 4] = 0x00020107U; /* IDNUM = 2 */
    m->regs[MOCK_GEM_NSR / 4] = (1U << 2);   /* MDIO IDLE */
    m->regs[MOCK_GEM_DCFG1 / 4] = (2U << 25); /* DBWDEF = 2 (64-bit), IRQCOR = 0 */
    m->regs[MOCK_GEM_DCFG6 / 4] = 0x00000001U; /* Queue 0 only by default */
    m->regs[MOCK_GEM_IMR / 4] = 0xFFFFFFFFU;

    m->phy_present = true;
    m->phy_addr = 1U;
    m->phy_regs[0x00] = 0x1000U; /* BMCR: ANENABLE */
    m->phy_regs[0x01] = 0x796DU; /* BMSR: LSTATUS up */
    m->phy_regs[0x02] = 0x600DU; /* BCM54213PE ID1 */
    m->phy_regs[0x03] = 0x84A2U; /* BCM54213PE ID2 */
    m->phy_regs[0x04] = 0x01E1U; /* ADVERTISE 10/100 */
    m->phy_regs[0x05] = 0x45E1U; /* LPA 10/100 */
    m->phy_regs[0x09] = 0x0300U; /* CTRL1000 */
    m->phy_regs[0x0A] = 0x0C00U; /* STAT1000 1000FD */
    m->phy_aux_shdw[7] = 0x0000U;
    m->phy_shdw_1c[3] = 0x0000U;

    m->is_bsp = true;
    m->tx_auto_complete = true;
    m->next_dma_pa = 0x10000000ULL;
}

static uint32_t mock_read32(void *ctx, uint32_t off)
{
    struct mock_gem *m = (struct mock_gem *)ctx;
    if (off == MOCK_GEM_ISR) {
        uint32_t v = m->regs[off / 4];
        if (m->irq_clear_on_read)
            m->regs[off / 4] = 0U;
        return v;
    }
    if (off == MOCK_GEM_IMR) {
        if (m->imr_force_unmasked)
            return 0U;
        uint32_t v = m->regs[off / 4];
        if (m->imr_reserved_zero)
            v &= 0x00000CFFU; /* Real hardware may read reserved bits as 0 */
        return v;
    }
    if (off == MOCK_GEM_TSR) {
        uint32_t v = m->regs[off / 4];
        if (m->tgo_stuck)
            v |= (1U << 3);
        return v;
    }
    return m->regs[off / 4];
}

static void mock_handle_mdio(struct mock_gem *m, uint32_t val)
{
    uint32_t rw = (val >> 28) & 0x3U;
    uint8_t phy = (uint8_t)((val >> 23) & 0x1FU);
    uint8_t reg = (uint8_t)((val >> 18) & 0x1FU);
    uint16_t data = (uint16_t)(val & 0xFFFFU);

    if (!m->phy_present || phy != m->phy_addr) {
        if (rw == 2U)
            m->regs[MOCK_GEM_MAN / 4] = (val & 0xFFFF0000U) | 0xFFFFU;
        return;
    }

    if (rw == 1U) { /* Write */
        if (reg == 0x18U) {
            if ((data & 0x8000U) == 0U && (data & 0x0007U) == 0x0007U) {
                m->phy_aux_sel = (uint8_t)((data >> 12) & 0x7U);
            } else {
                uint8_t sel = (uint8_t)(data & 0x7U);
                m->phy_aux_shdw[sel] = data;
                m->last_aux_write = data;
            }
        } else if (reg == 0x1CU) {
            uint8_t sel = (uint8_t)((data >> 10) & 0x1FU);
            if ((data & 0x8000U) == 0U) {
                m->phy_1c_sel = sel;
            } else {
                m->phy_shdw_1c[sel] = (uint16_t)(data & 0x03FFU);
                m->last_1c_write = data;
            }
        } else {
            m->phy_regs[reg] = data;
        }
    } else if (rw == 2U) { /* Read */
        uint16_t rdata = 0U;
        if (reg == 0x18U)
            rdata = m->phy_aux_shdw[m->phy_aux_sel];
        else if (reg == 0x1CU)
            rdata = (uint16_t)((m->phy_1c_sel << 10) | (m->phy_shdw_1c[m->phy_1c_sel] & 0x03FFU));
        else
            rdata = m->phy_regs[reg];
        m->regs[MOCK_GEM_MAN / 4] = (val & 0xFFFF0000U) | rdata;
    }
}

static void mock_write32(void *ctx, uint32_t off, uint32_t val)
{
    struct mock_gem *m = (struct mock_gem *)ctx;
    if (off == MOCK_GEM_IDR) {
        m->regs[MOCK_GEM_IMR / 4] |= val;
        return;
    }
    if (off == MOCK_GEM_IER) {
        m->regs[MOCK_GEM_IMR / 4] &= ~val;
        m->regs[MOCK_GEM_IER / 4] = val;
        return;
    }
    if (off >= MOCK_GEM_IDR_Q(1U) && off <= MOCK_GEM_IDR_Q(7U)) {
        uint32_t q = 1U + (off - MOCK_GEM_IDR_Q(1U)) / 4U;
        m->idr_q_writes[q] = val;
        return;
    }
    if (off == MOCK_GEM_ISR) {
        m->isr_w1c_writes++;
        m->regs[off / 4] &= ~val;
        return;
    }
    if (off == MOCK_GEM_TSR || off == MOCK_GEM_RSR) {
        m->regs[off / 4] &= ~val;
        return;
    }
    if (off == MOCK_GEM_MAN) {
        m->regs[off / 4] = val;
        mock_handle_mdio(m, val);
        return;
    }
    if (off == MOCK_GEM_NCR) {
        uint32_t prev = m->regs[off / 4];
        if (m->record_tx_recover_order && m->recover_seq_len < 8U) {
            if ((val & (1U << 10)) != 0U)
                m->recover_seq[m->recover_seq_len++] = 1U; /* THALT */
            else if ((prev & (1U << 3)) != 0U && (val & (1U << 3)) == 0U)
                m->recover_seq[m->recover_seq_len++] = 3U; /* CLEAR_TE */
            else if ((prev & (1U << 3)) == 0U && (val & (1U << 3)) != 0U)
                m->recover_seq[m->recover_seq_len++] = 4U; /* SET_TE */
        }
        if ((val & (1U << 10)) != 0U && !m->tgo_stuck) {
            m->regs[MOCK_GEM_TSR / 4] &= ~(1U << 3);
        }
        if ((val & (1U << 9)) != 0U) {
            m->tstart_writes++;
            if (m->tx_auto_complete && m->tx_ring) {
                for (uint32_t i = 0U; i < 64U; i++) {
                    if ((m->tx_ring[i].ctrl & (1U << 31)) == 0U &&
                        (m->tx_ring[i].ctrl & (1U << 15)) != 0U) {
                        m->tx_ring[i].ctrl |= (1U << 31);
                    }
                }
            }
        }
        uint32_t stored = val & ~((1U << 9) | (1U << 5));
        if (m->ncr_keep_te)
            stored |= (1U << 3);
        m->regs[off / 4] = stored;
        return;
    }
    m->regs[off / 4] = val;
}

static int mock_dma_alloc(void *ctx, size_t size, size_t align, struct cadence_gem_dma_buf *out)
{
    struct mock_gem *m = (struct mock_gem *)ctx;
    void *ptr = NULL;
    if (posix_memalign(&ptr, align < 64U ? 64U : align, size) != 0 || !ptr)
        return -ENOMEM;
    memset(ptr, 0, size);
    out->va = ptr;
    out->pa = m->next_dma_pa;
    out->size = size;
    out->handle = ptr;
    m->next_dma_pa += size;

    if (m->dma_alloc_count == 0U)
        m->rx_ring = (struct mock_gem_desc *)ptr;
    else if (m->dma_alloc_count == 1U)
        m->tx_ring = (struct mock_gem_desc *)ptr;
    else if (m->dma_alloc_count >= 2U && m->dma_alloc_count < 34U)
        m->rx_pages[m->dma_alloc_count - 2U] = (uint8_t *)ptr;
    else if (m->dma_alloc_count >= 34U && m->dma_alloc_count < 66U)
        m->tx_pages[m->dma_alloc_count - 34U] = (uint8_t *)ptr;

    m->dma_alloc_count++;
    return 0;
}

static void mock_dma_free(void *ctx, const struct cadence_gem_dma_buf *buf)
{
    struct mock_gem *m = (struct mock_gem *)ctx;
    if (buf && buf->handle) {
        free(buf->handle);
        m->dma_free_count++;
    }
}

static void mock_dma_sync(void *ctx, void *va, size_t len, enum cadence_gem_dma_dir dir)
{
    struct mock_gem *m = (struct mock_gem *)ctx;
    (void)va; (void)len;
    if ((unsigned)dir < 3U)
        m->dma_sync_counts[dir]++;
}

static void mock_udelay(void *ctx, uint32_t us)
{
    struct mock_gem *m = (struct mock_gem *)ctx;
    m->udelay_total_us += us;
    if (!m->tx_auto_complete && m->tx_complete_after_us > 0U && m->tx_ring) {
        m->tx_pending_elapsed_us += us;
        if (m->tx_pending_elapsed_us >= m->tx_complete_after_us) {
            for (uint32_t i = 0U; i < 64U; i++) {
                if ((m->tx_ring[i].ctrl & (1U << 31)) == 0U &&
                    (m->tx_ring[i].ctrl & (1U << 15)) != 0U)
                    m->tx_ring[i].ctrl |= (1U << 31);
            }
            m->tx_pending_elapsed_us = 0U;
        }
    }
}

static uint64_t mock_monotonic_ms(void *ctx)
{
    struct mock_gem *m = (struct mock_gem *)ctx;
    return m->now_ms;
}

static bool mock_is_bsp(void *ctx)
{
    struct mock_gem *m = (struct mock_gem *)ctx;
    return m->is_bsp;
}

static int mock_irq_prepare(void *ctx, void (*isr)(void *), void *isr_arg, void **irq_out)
{
    struct mock_gem *m = (struct mock_gem *)ctx;
    m->irq_prepare_calls++;
    if (m->fail_irq_prepare)
        return -ETIMEDOUT;
    m->isr_fn = isr;
    m->isr_arg = isr_arg;
    *irq_out = (void *)0xCAFE0001UL;
    return 0;
}

static int mock_irq_commit(void *ctx, void *irq)
{
    struct mock_gem *m = (struct mock_gem *)ctx;
    (void)irq;
    m->irq_commit_calls++;
    return m->fail_irq_commit ? -EIO : 0;
}

static int mock_irq_abort(void *ctx, void *irq, bool device_mask_verified)
{
    struct mock_gem *m = (struct mock_gem *)ctx;
    (void)irq;
    m->irq_abort_calls++;
    m->last_irq_release_mask_ok = device_mask_verified;
    return 0;
}

static int mock_irq_release(void *ctx, void *irq, bool device_mask_verified)
{
    struct mock_gem *m = (struct mock_gem *)ctx;
    (void)irq;
    m->irq_release_calls++;
    m->last_irq_release_mask_ok = device_mask_verified;
    return m->irq_release_rc;
}

static const struct cadence_gem_platform_ops s_mock_ops = {
    .read32       = mock_read32,
    .write32      = mock_write32,
    .dma_alloc    = mock_dma_alloc,
    .dma_free     = mock_dma_free,
    .dma_sync     = mock_dma_sync,
    .udelay       = mock_udelay,
    .monotonic_ms = mock_monotonic_ms,
    .is_bsp       = mock_is_bsp,
    .irq_prepare  = mock_irq_prepare,
    .irq_commit   = mock_irq_commit,
    .irq_abort    = mock_irq_abort,
    .irq_release  = mock_irq_release,
};

static struct cadence_gem_config make_default_cfg(struct mock_gem *m)
{
    struct cadence_gem_config cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.name = "rp1-eth";
    cfg.dcache_line_size = 64U;
    cfg.has_mac = true;
    cfg.mac[0] = 0x2CU; cfg.mac[1] = 0xCFU; cfg.mac[2] = 0x67U;
    cfg.mac[3] = 0x11U; cfg.mac[4] = 0x22U; cfg.mac[5] = 0x33U;
    cfg.phy_mode = CADENCE_GEM_PHY_MODE_RGMII_ID;
    cfg.has_phy_addr = true;
    cfg.phy_addr = 1U;
    cfg.ops = &s_mock_ops;
    cfg.ops_ctx = m;
    return cfg;
}

/* ── Test 1: Probe validation, DBW mapping, USRIO, multi-queue, IRQCOR ─── */
TEST_FUNC(test_probe_hw_config_and_isr)
{
    struct mock_gem m;
    struct cadence_gem_dev *dev = NULL;

    /* 1a. dcache_line_size == 128 rejected (-ENOTSUP) */
    net_device_init();
    fake_net_runtime_reset();
    mock_gem_init(&m);
    struct cadence_gem_config cfg = make_default_cfg(&m);
    cfg.dcache_line_size = 128U;
    assert_eq(-ENOTSUP, cadence_gem_probe(&cfg, &dev));
    assert_eq(0U, m.dma_alloc_count);

    /* 1b. Invalid GEM_MID rejected (-ENODEV) */
    mock_gem_init(&m);
    m.regs[MOCK_GEM_MID / 4] = 0x00010000U; /* IDNUM = 1 < 2 */
    cfg = make_default_cfg(&m);
    assert_eq(-ENODEV, cadence_gem_probe(&cfg, &dev));

    /* 1c. DBWDEF mapping: 1->0, 2->1, 4->2; USRIO==0x3; multi-queue IDR_Q */
    uint32_t dbw_cases[3][2] = { {1U, 0U}, {2U, 1U}, {4U, 2U} };
    for (int i = 0; i < 3; i++) {
        net_device_init();
        fake_net_runtime_reset();
        mock_gem_init(&m);
        m.regs[MOCK_GEM_DCFG1 / 4] = (dbw_cases[i][0] << 25);
        m.regs[MOCK_GEM_DCFG6 / 4] = 0x0000000FU; /* Queues 0..3 present */
        cfg = make_default_cfg(&m);
        assert_eq(0, cadence_gem_probe(&cfg, &dev));
        assert_eq(0x3U, m.regs[MOCK_GEM_USRIO / 4]);
        assert_eq(dbw_cases[i][1], (m.regs[MOCK_GEM_NCFGR / 4] >> 21) & 0x3U);
        assert_eq(0xFFFFFFFFU, m.idr_q_writes[1]);
        assert_eq(0xFFFFFFFFU, m.idr_q_writes[2]);
        assert_eq(0xFFFFFFFFU, m.idr_q_writes[3]);
        assert_eq(0U, m.idr_q_writes[4]);
        /* GEM_INT_TCOMP (bit 7) must NOT be enabled */
        assert_eq((1U << 1) | (1U << 2) | (1U << 10), m.regs[MOCK_GEM_IER / 4]);
        assert_eq(66U, m.dma_alloc_count);
        assert_eq(0, cadence_gem_remove(dev));
        assert_eq(66U, m.dma_free_count);
    }

    /* 1d. IRQCOR = 0 (W1C) vs IRQCOR = 1 (read-clear) */
    net_device_init();
    fake_net_runtime_reset();
    fake_sys_mbox_wake_calls = 0;
    mock_gem_init(&m);
    m.irq_clear_on_read = false;
    m.regs[MOCK_GEM_DCFG1 / 4] = (2U << 25); /* IRQCOR = 0 */
    cfg = make_default_cfg(&m);
    assert_eq(0, cadence_gem_probe(&cfg, &dev));
    m.isr_w1c_writes = 0;
    m.regs[MOCK_GEM_ISR / 4] = (1U << 1); /* RCOMP */
    m.isr_fn(m.isr_arg);
    assert_eq(1U, m.isr_w1c_writes);
    assert_eq(1, fake_sys_mbox_wake_calls);
    assert_eq(1ULL, cadence_gem_net_device(dev)->ops->get_irq_count(cadence_gem_net_device(dev)));
    assert_eq(0, cadence_gem_remove(dev));

    net_device_init();
    fake_net_runtime_reset();
    fake_sys_mbox_wake_calls = 0;
    mock_gem_init(&m);
    m.irq_clear_on_read = true;
    m.regs[MOCK_GEM_DCFG1 / 4] = (2U << 25) | (1U << 23); /* IRQCOR = 1 */
    cfg = make_default_cfg(&m);
    assert_eq(0, cadence_gem_probe(&cfg, &dev));
    m.isr_w1c_writes = 0;
    m.regs[MOCK_GEM_ISR / 4] = (1U << 1); /* RCOMP */
    m.isr_fn(m.isr_arg);
    assert_eq(0U, m.isr_w1c_writes);
    assert_eq(1, fake_sys_mbox_wake_calls);
    assert_eq(0, cadence_gem_remove(dev));
}

/* ── Test 2: BCM54213PE RGMII delays & link speed/net_device_set_link ──── */
TEST_FUNC(test_bcm54213pe_and_link_transitions)
{
    struct mock_gem m;
    struct cadence_gem_dev *dev = NULL;

    struct {
        uint8_t mode;
        bool expect_rx;
        bool expect_tx;
    } modes[4] = {
        { CADENCE_GEM_PHY_MODE_RGMII_ID,   true,  true  },
        { CADENCE_GEM_PHY_MODE_RGMII_RXID, true,  false },
        { CADENCE_GEM_PHY_MODE_RGMII_TXID, false, true  },
        { CADENCE_GEM_PHY_MODE_RGMII,      false, false },
    };

    for (int i = 0; i < 4; i++) {
        net_device_init();
        fake_net_runtime_reset();
        mock_gem_init(&m);
        struct cadence_gem_config cfg = make_default_cfg(&m);
        cfg.phy_mode = modes[i].mode;
        assert_eq(0, cadence_gem_probe(&cfg, &dev));
        /* Verify AUXCTL 0x18 writeback preserves bit 15 and low-3 selector 0x07 */
        assert_eq(0x8007U, m.last_aux_write & 0x8007U);
        assert_eq(modes[i].expect_rx, (m.last_aux_write & 0x0100U) != 0U);
        /* Verify Shadow 0x1C writeback preserves bit 15 and selector 0x03<<10 */
        assert_eq(0x8000U | (0x03U << 10), m.last_1c_write & 0xFC00U);
        assert_eq(modes[i].expect_tx, (m.last_1c_write & 0x0200U) != 0U);
        assert_eq(0, cadence_gem_remove(dev));
    }

    /* Link speed transitions: 1000M -> down -> 100M -> 10M */
    net_device_init();
    fake_net_runtime_reset();
    mock_gem_init(&m);
    struct cadence_gem_config cfg = make_default_cfg(&m);
    assert_eq(0, cadence_gem_probe(&cfg, &dev));
    struct net_device *ndev = cadence_gem_net_device(dev);
    struct netif mock_nif;
    memset(&mock_nif, 0, sizeof(mock_nif));
    mock_nif.flags = NETIF_FLAG_LINK_UP;
    __atomic_store_n(&ndev->adapter, &mock_nif, __ATOMIC_RELEASE);

    /* Drop link */
    m.phy_regs[0x01] = 0x7949U; /* LSTATUS = 0 */
    m.now_ms += 1000ULL;
    (void)ndev->ops->poll_rx(ndev, 16U);
    assert_false(ndev->ops->get_link(ndev));
    assert_false(ndev->link_up);
    assert_eq(1, fake_netif_link_down_calls);

    /* Bring up at 100M FD */
    m.phy_regs[0x01] = 0x796DU;
    m.phy_regs[0x0A] = 0x0000U; /* No 1000M */
    m.phy_regs[0x05] = 0x0100U; /* 100FD */
    m.now_ms += 1000ULL;
    (void)ndev->ops->poll_rx(ndev, 16U);
    assert_true(ndev->ops->get_link(ndev));
    assert_eq(1, fake_netif_link_up_calls);
    assert_eq(0U, m.regs[MOCK_GEM_NCFGR / 4] & (1U << 10)); /* GBE=0 */
    assert_true((m.regs[MOCK_GEM_NCFGR / 4] & (1U << 0)) != 0U); /* SPD=1 */
    assert_true((m.regs[MOCK_GEM_NCFGR / 4] & (1U << 1)) != 0U); /* FD=1 */

    /* Switch to 10M HD */
    m.phy_regs[0x05] = 0x0020U; /* 10HD */
    m.now_ms += 1000ULL;
    (void)ndev->ops->poll_rx(ndev, 16U);
    assert_eq(0U, m.regs[MOCK_GEM_NCFGR / 4] & ((1U << 10) | (1U << 0) | (1U << 1)));

    assert_eq(0, cadence_gem_remove(dev));
}

/* ── Test 3: RX cacheline batch-sentinel protocol & wrap ───────────────── */
TEST_FUNC(test_rx_cacheline_sentinel_and_errors)
{
    struct mock_gem m;
    struct cadence_gem_dev *dev = NULL;
    net_device_init();
    fake_net_runtime_reset();
    mock_gem_init(&m);

    struct cadence_gem_config cfg = make_default_cfg(&m);
    assert_eq(0, cadence_gem_probe(&cfg, &dev));
    struct net_device *ndev = cadence_gem_net_device(dev);
    struct netif mock_nif;
    memset(&mock_nif, 0, sizeof(mock_nif));
    __atomic_store_n(&ndev->adapter, &mock_nif, __ATOMIC_RELEASE);

    /* Initial state: slots 0..55 USED=0, slots 56..63 USED=1 (sentinel line 7), slot 63 WRAP=1 */
    for (uint32_t i = 0U; i < 56U; i++)
        assert_eq(0U, m.rx_ring[i].addr & 1U);
    for (uint32_t i = 56U; i < 64U; i++)
        assert_eq(1U, m.rx_ring[i].addr & 1U);
    assert_true((m.rx_ring[63].addr & 2U) != 0U);

    /* Inject 70 frames across 8-slot line boundaries and 64-slot wrap */
    uint32_t hw_slot = 0U;
    uint32_t total_delivered = 0U;
    for (uint32_t frame = 0U; frame < 70U; frame++) {
        /* Slot must be hardware-owned (USED=0) before hardware writes */
        assert_eq(0U, m.rx_ring[hw_slot].addr & 1U);
        uint8_t *buf = m.rx_pages[hw_slot >> 1] + (size_t)(hw_slot & 1U) * 2048U;
        uint16_t flen = (uint16_t)(64U + (frame % 100U));
        memset(buf, (int)(0xA0U + (frame & 0x1FU)), flen);
        m.rx_ring[hw_slot].ctrl = (1U << 14) | (1U << 15) | flen;
        m.rx_ring[hw_slot].addr |= 1U; /* HW sets USED=1 */
        hw_slot = (hw_slot + 1U) & 63U;

        /* Poll every 4 frames so we verify partial line consumption never clears USED */
        if ((frame % 4U) == 3U || frame == 69U) {
            unsigned n = ndev->ops->poll_rx(ndev, 64U);
            total_delivered += n;
            /* If we are mid-line (hw_slot % 8 == 4), those 4 slots must STILL have USED=1
             * because CPU must never write to the current cacheline L during consumption! */
            if ((hw_slot & 7U) == 4U) {
                uint32_t line_base = hw_slot & ~7U;
                for (uint32_t k = 0U; k < 4U; k++)
                    assert_eq(1U, m.rx_ring[line_base + k].addr & 1U);
            }
        }
    }
    assert_eq(70U, total_delivered);
    assert_eq(70, fake_ethernet_input_calls);
    /* Slot 63 must retain WRAP bit after rearm */
    assert_true((m.rx_ring[63].addr & 2U) != 0U);

    /* Invalid frames: short (<14), oversized (>1518), non-SOF|EOF dropped; BNA|OVR cleared */
    m.regs[MOCK_GEM_RSR / 4] = (1U << 0) | (1U << 2); /* BNA | OVR */
    uint32_t s0 = hw_slot;
    m.rx_ring[s0].ctrl = (1U << 14) | (1U << 15) | 10U; /* too short */
    m.rx_ring[s0].addr |= 1U;
    uint32_t s1 = (hw_slot + 1U) & 63U;
    m.rx_ring[s1].ctrl = (1U << 14) | (1U << 15) | 1600U; /* too long */
    m.rx_ring[s1].addr |= 1U;
    uint32_t s2 = (hw_slot + 2U) & 63U;
    m.rx_ring[s2].ctrl = (1U << 14) | 64U; /* missing EOF */
    m.rx_ring[s2].addr |= 1U;
    unsigned dropped_res = ndev->ops->poll_rx(ndev, 16U);
    assert_eq(0U, dropped_res);
    assert_eq(0U, m.regs[MOCK_GEM_RSR / 4] & ((1U << 0) | (1U << 2)));

    assert_eq(0, cadence_gem_remove(dev));
}

/* ── Test 4: TX same-cacheline exclusivity, padding, cross-line 2-inflight */
TEST_FUNC(test_tx_cacheline_protocol_and_recovery)
{
    struct mock_gem m;
    struct cadence_gem_dev *dev = NULL;
    net_device_init();
    fake_net_runtime_reset();
    mock_gem_init(&m);

    struct cadence_gem_config cfg = make_default_cfg(&m);
    assert_eq(0, cadence_gem_probe(&cfg, &dev));
    struct net_device *ndev = cadence_gem_net_device(dev);

    /* Oversize rejected */
    struct pbuf *p_big = fake_pbuf_alloc(1519U);
    assert_eq(-EMSGSIZE, ndev->ops->xmit(ndev, p_big));
    pbuf_free(p_big);

    /* Short frame padded to 60 bytes */
    struct pbuf *p_short = fake_pbuf_alloc(42U);
    memset(p_short->payload, 0x5AU, 42U);
    m.tx_auto_complete = false;
    assert_eq(0, ndev->ops->xmit(ndev, p_short));
    assert_eq(60U, m.tx_ring[0].ctrl & 0x3FFFU);
    assert_eq(0x5AU, m.tx_pages[0][41]);
    assert_eq(0x00U, m.tx_pages[0][42]);
    assert_eq(0x00U, m.tx_pages[0][59]);

    /* Same cacheline (slot 0 in-flight, trying slot 1) times out after 100 us -> -EBUSY */
    m.tx_complete_after_us = 0U; /* never completes */
    m.udelay_total_us = 0U;
    assert_eq(-EBUSY, ndev->ops->xmit(ndev, p_short));
    assert_eq(100U, m.udelay_total_us);
    /* Slot 1 must remain untouched (USED=1) */
    assert_true((m.tx_ring[1].ctrl & (1U << 31)) != 0U);

    /* Same cacheline completes within 30 us -> succeeds */
    m.tx_complete_after_us = 30U;
    m.tx_pending_elapsed_us = 0U;
    assert_eq(0, ndev->ops->xmit(ndev, p_short));

    /* Complete slot 1, then advance to slot 7, leave slot 7 in-flight, submit slot 8 (different cacheline!) */
    m.tx_ring[1].ctrl |= (1U << 31);
    m.tx_auto_complete = true;
    for (int i = 0; i < 5; i++)
        assert_eq(0, ndev->ops->xmit(ndev, p_short)); /* slots 2..6 */
    m.tx_auto_complete = false;
    m.tx_complete_after_us = 0U;
    assert_eq(0, ndev->ops->xmit(ndev, p_short)); /* slot 7 (end of line 0) */
    /* Slot 8 is on line 1: allowed while slot 7 on line 0 is still in-flight! */
    assert_eq(0, ndev->ops->xmit(ndev, p_short));
    assert_eq(0U, m.tx_ring[7].ctrl & (1U << 31));
    assert_eq(0U, m.tx_ring[8].ctrl & (1U << 31));

    /* TX fatal error recovery: THALT -> TGO==0 -> clear TE -> reinit -> set TE */
    m.tx_auto_complete = true;
    m.record_tx_recover_order = true;
    m.recover_seq_len = 0U;
    m.regs[MOCK_GEM_TSR / 4] = (1U << 6) | (1U << 3); /* UND | TGO */
    assert_eq(0, ndev->ops->xmit(ndev, p_short));
    assert_true(m.recover_seq_len >= 3U);
    assert_eq(1U, m.recover_seq[0]); /* THALT first */
    assert_eq(3U, m.recover_seq[1]); /* CLEAR_TE second */
    assert_eq(4U, m.recover_seq[2]); /* SET_TE after ring reset */

    /* TX fatal error timeout -> tx_fault=true, subsequent xmit returns -EIO immediately */
    m.tgo_stuck = true;
    m.regs[MOCK_GEM_TSR / 4] = (1U << 8); /* HRESP */
    assert_eq(-EIO, ndev->ops->xmit(ndev, p_short));
    m.udelay_total_us = 0U;
    assert_eq(-EIO, ndev->ops->xmit(ndev, p_short));
    assert_eq(0U, m.udelay_total_us); /* fast-fail without polling again */

    pbuf_free(p_short);
    m.tgo_stuck = false;
    assert_eq(0, cadence_gem_remove(dev));
}

/* ── Test 5: IRQ fallback & safe shutdown / quarantine contract ────────── */
TEST_FUNC(test_irq_fallback_and_safe_stop)
{
    struct mock_gem m;
    struct cadence_gem_dev *dev = NULL;

    /* 5a. irq_prepare fails -> NIC_POLL */
    net_device_init();
    fake_net_runtime_reset();
    mock_gem_init(&m);
    m.fail_irq_prepare = true;
    struct cadence_gem_config cfg = make_default_cfg(&m);
    assert_eq(0, cadence_gem_probe(&cfg, &dev));
    assert_eq(NIC_POLL, cadence_gem_net_device(dev)->irq_mode);
    assert_eq(0, cadence_gem_remove(dev));
    assert_eq(0U, m.irq_release_calls);

    /* 5b. irq_commit fails -> irq_abort called, inst->irq cleared, stop does NOT double-release */
    net_device_init();
    fake_net_runtime_reset();
    mock_gem_init(&m);
    m.fail_irq_commit = true;
    cfg = make_default_cfg(&m);
    assert_eq(0, cadence_gem_probe(&cfg, &dev));
    assert_eq(NIC_POLL, cadence_gem_net_device(dev)->irq_mode);
    assert_eq(1U, m.irq_abort_calls);
    assert_eq(0, cadence_gem_remove(dev));
    assert_eq(0U, m.irq_release_calls);

    /* 5c. stop(): non-BSP -> -EPERM; active_ops != 0 -> -EAGAIN; IMR reserved=0 -> 0 & frees 66 pages; idempotent 0 */
    net_device_init();
    fake_net_runtime_reset();
    mock_gem_init(&m);
    m.imr_reserved_zero = true;
    cfg = make_default_cfg(&m);
    assert_eq(0, cadence_gem_probe(&cfg, &dev));
    struct net_device *ndev = cadence_gem_net_device(dev);

    m.is_bsp = false;
    assert_eq(-EPERM, ndev->ops->stop(ndev));
    m.is_bsp = true;

    cadence_gem_test_set_active_ops(dev, 1U);
    assert_eq(-EAGAIN, ndev->ops->stop(ndev));
    cadence_gem_test_set_active_ops(dev, 0U);

    assert_eq(0, ndev->ops->stop(ndev));
    assert_true(m.last_irq_release_mask_ok);
    assert_eq(66U, m.dma_free_count);
    /* Idempotent second stop returns 0 */
    assert_eq(0, ndev->ops->stop(ndev));
    assert_eq(0, cadence_gem_remove(dev));

    /* 5d. stop(): irq_release fails -> retains all 66 DMA pages, returns DEVICE_UNSAFE, re-entry DEVICE_UNSAFE */
    net_device_init();
    fake_net_runtime_reset();
    mock_gem_init(&m);
    m.irq_release_rc = -EIO;
    cfg = make_default_cfg(&m);
    assert_eq(0, cadence_gem_probe(&cfg, &dev));
    ndev = cadence_gem_net_device(dev);
    assert_eq(DEVICE_UNSAFE, ndev->ops->stop(ndev));
    assert_eq(0U, m.dma_free_count); /* All 66 DMA pages retained */
    assert_eq(DEVICE_UNSAFE, ndev->ops->stop(ndev));
    assert_eq(DEVICE_UNSAFE, cadence_gem_remove(dev));

    /* 5e. stop(): NCR keeps TE=1 -> DEVICE_UNSAFE & retains all 66 DMA pages */
    net_device_init();
    fake_net_runtime_reset();
    mock_gem_init(&m);
    m.ncr_keep_te = true;
    cfg = make_default_cfg(&m);
    assert_eq(0, cadence_gem_probe(&cfg, &dev));
    ndev = cadence_gem_net_device(dev);
    assert_eq(DEVICE_UNSAFE, ndev->ops->stop(ndev));
    assert_eq(0U, m.dma_free_count);
}

/* ── Aggregated from test_dwxgmac.c ── */
#include <driver/dwxgmac.h>
#include <net/device.h>
#include <device/device.h>
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>


/* Required by net_runtime.h / kernel/net/device.c host test mocks */
/* fake_pbuf_free_calls shared from test_cadence_gem section */
/* dwxgmac */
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

/* ── Aggregated from test_tc956x.c ── */
#include <driver/tc956x_net.h>
#include <driver/dwxgmac.h>
#include <net/device.h>
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Required by net_runtime.h / kernel/net/device.c host test mocks */
/* fake_pbuf_free_calls shared from test_cadence_gem section */
/* dwxgmac */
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

HOST_CASE(net_eth_suite, test_probe_hw_config_and_isr, NULL, test_probe_hw_config_and_isr, NULL)
HOST_CASE(net_eth_suite, test_bcm54213pe_and_link_transitions, NULL, test_bcm54213pe_and_link_transitions, NULL)
HOST_CASE(net_eth_suite, test_rx_cacheline_sentinel_and_errors, NULL, test_rx_cacheline_sentinel_and_errors, NULL)
HOST_CASE(net_eth_suite, test_tx_cacheline_protocol_and_recovery, NULL, test_tx_cacheline_protocol_and_recovery, NULL)
HOST_CASE(net_eth_suite, test_irq_fallback_and_safe_stop, NULL, test_irq_fallback_and_safe_stop, NULL)
HOST_CASE(net_eth_suite, test_init_registers_and_tamap, NULL, test_init_registers_and_tamap, NULL)
HOST_CASE(net_eth_suite, test_rx_sentinel_rotation_wraparound, NULL, test_rx_sentinel_rotation_wraparound, NULL)
HOST_CASE(net_eth_suite, test_tx_cache_line_isolation_and_reclaim, NULL, test_tx_cache_line_isolation_and_reclaim, NULL)
HOST_CASE(net_eth_suite, test_mdio_c22_c45_and_saddr, NULL, test_mdio_c22_c45_and_saddr, NULL)
HOST_CASE(net_eth_suite, test_stop_unsafe_and_swr_timeout, NULL, test_stop_unsafe_and_swr_timeout, NULL)
HOST_CASE(net_eth_suite, test_pf1_before_pf0_rejected, NULL, test_pf1_before_pf0_rejected, NULL)
HOST_CASE(net_eth_suite, test_pf0_pf1_tamap_quirk_gpio_and_speed_switch, NULL, test_pf0_pf1_tamap_quirk_gpio_and_speed_switch, NULL)

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
