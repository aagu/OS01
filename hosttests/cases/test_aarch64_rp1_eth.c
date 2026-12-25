/* @os01-test
 * id: test_aarch64_rp1_eth
 * layer: host
 * subsystem: drivers
 * timing: strict
 * tier: nightly
 * link: rp1-eth
 * scenarios: [drivers.net.aarch64.rp1_eth]
 */
#include "test_framework.h"
#include <arch/aarch64/boot_mmio.h>
#include <arch/aarch64/rp1_eth.h>
#include <arch/aarch64/rp1_irq.h>
#include <arch/aarch64/rp1_xhci.h>
#include <bus/platform/platform.h>
#include <device/device.h>
#include <device/devres.h>
#include <driver/cadence_gem.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* ── Minimal allocator stubs for devres ────────────────────────────────── */
void *kmalloc(size_t size)
{
    return calloc(1, size ? size : 1);
}

size_t kfree(void *ptr)
{
    free(ptr);
    return 0;
}

/* ── Required symbols for net_runtime.h ────────────────────────────────── */
unsigned fake_poll_budget = 0;
int fake_tcpip_init_calls = 0;
tcpip_init_done_fn fake_tcpip_done_cb = NULL;
void *fake_tcpip_done_arg = NULL;
bool fake_tcpip_auto_callback = true;
int fake_netif_add_calls = 0;
bool fake_netif_add_fail_all = false;
int fake_dhcp_start_calls = 0;
int fake_netif_link_up_calls = 0;
int fake_netif_link_down_calls = 0;
int fake_sys_mbox_wake_calls = 0;
bool fake_pbuf_alloc_fail = false;

/* ── Mock harness state ────────────────────────────────────────────────── */

struct rp1_eth_mock_state {
    bool desc_present;
    struct aarch64_rp1_eth_desc desc;

    int boot_mmio_init_rc;
    int boot_mmio_map_calls;
    int boot_mmio_map_fail_on_call; /* 1-based, 0 = never */
    uint64_t mapped_pa[4];
    uint64_t mapped_size[4];

    int decode_rc;
    struct aarch64_rp1_pcie_resources pcie_res;

    /* Local IRQ save/restore tracking */
    int local_irq_save_calls;
    int local_irq_restore_calls;
    int local_irq_depth;

    /* rp1_irq mock tracking */
    int rp1_irq_prepare_calls;
    int rp1_irq_commit_calls;
    int rp1_irq_abort_calls;
    int rp1_irq_release_calls;
    uint32_t last_irq_source;
    enum rp1_irq_trigger last_irq_trigger;
    bool last_irq_mask_verified;
    int rp1_irq_prepare_rc;
    int rp1_irq_commit_rc;
    int rp1_irq_abort_rc;
    int rp1_irq_release_rc;

    /* DMA mock tracking */
    uint8_t dma_pool[4096 * 4] __attribute__((aligned(4096)));
    uint64_t dma_base_pa;
    int dma_alloc_calls;
    int dma_free_calls;

    /* cadence_gem_probe / remove interception */
    int gem_probe_calls;
    int gem_remove_calls;
    int gem_remove_rc;
    int gem_probe_rc;
    struct cadence_gem_config captured_cfg;
    bool exercise_ops_in_probe;
};

static struct rp1_eth_mock_state g_m;
static struct cadence_gem_dev *const FAKE_GEM_DEV = (struct cadence_gem_dev *)0xDEADBEE0UL;
static struct rp1_irq *const FAKE_IRQ_HANDLE = (struct rp1_irq *)0xCAFEBAB0UL;

static void mock_reset(void)
{
    memset(&g_m, 0, sizeof(g_m));
    g_m.dma_base_pa = 0x10000000ULL;
    g_m.desc_present = true;
    g_m.desc.valid = true;
    g_m.desc.rc_reg_base = 0x1000120000ULL;
    g_m.desc.rc_reg_size = 0x9310ULL;
    g_m.desc.rp1_child_base = 0xC040000000ULL;
    g_m.desc.eth_offset = 0x100000ULL;
    g_m.desc.eth_size = 0x4000ULL;
    g_m.desc.irq_valid = true;
    g_m.desc.irq_source = 6U;
    g_m.desc.irq_flags = 4U;
    g_m.desc.has_mac = true;
    g_m.desc.mac[0] = 0x2CU;
    g_m.desc.mac[1] = 0xCFU;
    g_m.desc.mac[2] = 0x67U;
    g_m.desc.mac[3] = 0x11U;
    g_m.desc.mac[4] = 0x22U;
    g_m.desc.mac[5] = 0x33U;
    g_m.desc.phy_mode = AARCH64_RP1_PHY_MODE_RGMII_ID;
    g_m.desc.has_phy_addr = true;
    g_m.desc.phy_addr = 1U;

    g_m.pcie_res.valid = true;
    g_m.pcie_res.bar1_cpu_base = 0x1F00000000ULL;
    g_m.pcie_res.dma_min_pa = 0x00000000ULL;
    g_m.pcie_res.dma_limit_pa = 0xC0000000ULL;

    rp1_eth__test_reset();
    device_core_reset_for_test();
    (void)device_core_init();
    (void)platform_bus_init();
}

/* ── Stubs for external kernel symbols ─────────────────────────────────── */

const struct aarch64_rp1_eth_desc *aarch64_rp1_eth_desc_get(void)
{
    return g_m.desc_present ? &g_m.desc : NULL;
}

int aarch64_boot_mmio_ctx_init(const struct boot_context *ctx,
                               struct aarch64_boot_mmio_ctx *out)
{
    (void)ctx;
    if (out)
        memset(out, 0, sizeof(*out));
    return g_m.boot_mmio_init_rc;
}

int aarch64_boot_mmio_map(const struct aarch64_boot_mmio_ctx *ctx,
                          uint64_t pa, uint64_t size)
{
    (void)ctx;
    int idx = g_m.boot_mmio_map_calls++;
    if (idx < 4) {
        g_m.mapped_pa[idx] = pa;
        g_m.mapped_size[idx] = size;
    }
    if (g_m.boot_mmio_map_fail_on_call != 0 &&
        g_m.boot_mmio_map_calls == g_m.boot_mmio_map_fail_on_call)
        return -ENOMEM;
    return 0;
}

int aarch64_rp1_pcie_decode_bar1_dma(const struct aarch64_rp1_pcie_io *io,
                                     struct aarch64_rp1_pcie_resources *out)
{
    if (!io || !out)
        return -EINVAL;
    if (g_m.decode_rc != 0)
        return g_m.decode_rc;
    *out = g_m.pcie_res;
    return 0;
}

arch_irq_state_t fake_arch_local_irq_save(void)
{
    g_m.local_irq_save_calls++;
    g_m.local_irq_depth++;
    return 0xAA55ULL;
}

void fake_arch_local_irq_restore(arch_irq_state_t state)
{
    (void)state;
    g_m.local_irq_restore_calls++;
    g_m.local_irq_depth--;
}

uint64_t fake_alloc_4k_page_in_range(uint64_t min_pa, uint64_t limit_pa)
{
    if (g_m.dma_alloc_calls >= 4)
        return 0ULL;
    uint64_t pa = g_m.dma_base_pa + (uint64_t)g_m.dma_alloc_calls * 4096ULL;
    if (pa < min_pa || pa + 4096ULL > limit_pa)
        return 0ULL;
    g_m.dma_alloc_calls++;
    return pa;
}

void fake_free_4k_page(uint64_t pa)
{
    (void)pa;
    g_m.dma_free_calls++;
}

void *fake_phy_to_virt(uint64_t pa)
{
    uint64_t off = pa - g_m.dma_base_pa;
    return &g_m.dma_pool[off];
}

int rp1_irq_prepare(uint32_t source, enum rp1_irq_trigger trigger,
                    rp1_irq_handler_fn handler, void *arg,
                    struct rp1_irq **out)
{
    (void)handler;
    (void)arg;
    g_m.rp1_irq_prepare_calls++;
    g_m.last_irq_source = source;
    g_m.last_irq_trigger = trigger;
    if (g_m.rp1_irq_prepare_rc != 0)
        return g_m.rp1_irq_prepare_rc;
    if (out)
        *out = FAKE_IRQ_HANDLE;
    return 0;
}

int rp1_irq_commit(struct rp1_irq *irq)
{
    (void)irq;
    g_m.rp1_irq_commit_calls++;
    return g_m.rp1_irq_commit_rc;
}

int rp1_irq_abort(struct rp1_irq *irq, bool device_mask_verified)
{
    (void)irq;
    g_m.rp1_irq_abort_calls++;
    g_m.last_irq_mask_verified = device_mask_verified;
    return g_m.rp1_irq_abort_rc;
}

int rp1_irq_release(struct rp1_irq *irq, bool device_mask_verified)
{
    (void)irq;
    g_m.rp1_irq_release_calls++;
    g_m.last_irq_mask_verified = device_mask_verified;
    return g_m.rp1_irq_release_rc;
}

static void dummy_isr(void *arg)
{
    (void)arg;
}

int cadence_gem_probe(const struct cadence_gem_config *cfg,
                      struct cadence_gem_dev **out)
{
    g_m.gem_probe_calls++;
    g_m.captured_cfg = *cfg;

    if (g_m.exercise_ops_in_probe && cfg && cfg->ops) {
        /* Verify DMA allocation, zeroing, bounds, and free */
        struct cadence_gem_dma_buf buf;
        memset(&buf, 0, sizeof(buf));
        memset(g_m.dma_pool, 0xCC, 4096U);
        int drc = cfg->ops->dma_alloc(cfg->ops_ctx, 4096U, 64U, &buf);
        if (drc != 0)
            return drc;
        if (((uint8_t *)buf.va)[0] != 0U || (buf.pa & 63ULL) != 0ULL ||
            buf.pa >= 0x100000000ULL)
            return -EFAULT;
        cfg->ops->dma_sync(cfg->ops_ctx, buf.va, 64U, CADENCE_GEM_DMA_TO_DEVICE);
        cfg->ops->dma_free(cfg->ops_ctx, &buf);

        /* Verify rp1_irq_prepare failure immediately restores local IRQs */
        void *irq_h = NULL;
        g_m.rp1_irq_prepare_rc = -EBUSY;
        int irc = cfg->ops->irq_prepare(cfg->ops_ctx, dummy_isr, NULL, &irq_h);
        if (irc != -EBUSY || g_m.local_irq_depth != 0)
            return -EFAULT;
        g_m.rp1_irq_prepare_rc = 0;

        /* Verify rp1_irq_prepare + commit restores local IRQs */
        irc = cfg->ops->irq_prepare(cfg->ops_ctx, dummy_isr, NULL, &irq_h);
        if (irc != 0 || g_m.local_irq_depth != 1)
            return -EFAULT;
        irc = cfg->ops->irq_commit(cfg->ops_ctx, irq_h);
        if (irc != 0 || g_m.local_irq_depth != 0)
            return -EFAULT;

        /* Verify rp1_irq_prepare + abort restores local IRQs */
        irc = cfg->ops->irq_prepare(cfg->ops_ctx, dummy_isr, NULL, &irq_h);
        if (irc != 0 || g_m.local_irq_depth != 1)
            return -EFAULT;
        irc = cfg->ops->irq_abort(cfg->ops_ctx, irq_h, true);
        if (irc != 0 || g_m.local_irq_depth != 0)
            return -EFAULT;

        /* Verify rp1_irq_release forwards mask_verified */
        irc = cfg->ops->irq_release(cfg->ops_ctx, irq_h, true);
        if (irc != 0)
            return -EFAULT;
    }

    if (g_m.gem_probe_rc != 0)
        return g_m.gem_probe_rc;
    if (out)
        *out = FAKE_GEM_DEV;
    return 0;
}

int cadence_gem_remove(struct cadence_gem_dev *dev)
{
    (void)dev;
    g_m.gem_remove_calls++;
    return g_m.gem_remove_rc;
}

struct net_device *cadence_gem_net_device(struct cadence_gem_dev *dev)
{
    (void)dev;
    return NULL;
}

/* ── Tests ─────────────────────────────────────────────────────────────── */

TEST_FUNC(test_non_rpi5_and_prepare_failures)
{
    struct boot_context bctx;
    memset(&bctx, 0, sizeof(bctx));

    /* Non-RPi5 (no DTB descriptor): silent skip, no UDM registration */
    mock_reset();
    g_m.desc_present = false;
    assert_eq(0, aarch64_rp1_eth_prepare(&bctx));
    assert_false(rp1_eth__test_is_prepared());
    assert_eq(0, rp1_eth__test_init());
    assert_eq(0, g_m.gem_probe_calls);

    /* boot_mmio_ctx_init failure: non-fatal, not prepared */
    mock_reset();
    g_m.boot_mmio_init_rc = -EINVAL;
    assert_eq(0, aarch64_rp1_eth_prepare(&bctx));
    assert_false(rp1_eth__test_is_prepared());
    assert_eq(0, rp1_eth__test_init());
    assert_eq(0, g_m.gem_probe_calls);

    /* decode_bar1_dma failure: non-fatal, not prepared */
    mock_reset();
    g_m.decode_rc = -ENODEV;
    assert_eq(0, aarch64_rp1_eth_prepare(&bctx));
    assert_false(rp1_eth__test_is_prepared());
    assert_eq(0, rp1_eth__test_init());
    assert_eq(0, g_m.gem_probe_calls);

    /* GEM MMIO boot_mmio_map failure (2nd map call): non-fatal, not prepared */
    mock_reset();
    g_m.boot_mmio_map_fail_on_call = 2;
    assert_eq(0, aarch64_rp1_eth_prepare(&bctx));
    assert_false(rp1_eth__test_is_prepared());
    assert_eq(0, rp1_eth__test_init());
    assert_eq(0, g_m.gem_probe_calls);
}

TEST_FUNC(test_prepare_udm_bind_and_irq_dma_adapters)
{
    struct boot_context bctx;
    memset(&bctx, 0, sizeof(bctx));

    mock_reset();
    g_m.exercise_ops_in_probe = true;

    assert_eq(0, aarch64_rp1_eth_prepare(&bctx));
    assert_true(rp1_eth__test_is_prepared());
    assert_eq(2, g_m.boot_mmio_map_calls);
    assert_eq(0x1000120000ULL, g_m.mapped_pa[0]);
    assert_eq(0x9310ULL, g_m.mapped_size[0]);
    assert_eq(0x1F00100000ULL, g_m.mapped_pa[1]);
    assert_eq(0x4000ULL, g_m.mapped_size[1]);

    assert_eq(0, rp1_eth__test_init());
    assert_eq(1, g_m.gem_probe_calls);

    /* Verify DTB parameters forwarded verbatim to cadence_gem_probe */
    assert_true(strcmp(g_m.captured_cfg.name, "eth0") == 0);
    assert_eq(64U, (unsigned)g_m.captured_cfg.dcache_line_size);
    assert_true(g_m.captured_cfg.has_mac);
    assert_eq(0x2CU, g_m.captured_cfg.mac[0]);
    assert_eq(0x33U, g_m.captured_cfg.mac[5]);
    assert_eq((uint8_t)AARCH64_RP1_PHY_MODE_RGMII_ID, g_m.captured_cfg.phy_mode);
    assert_true(g_m.captured_cfg.has_phy_addr);
    assert_eq(1U, g_m.captured_cfg.phy_addr);
    assert_true(g_m.captured_cfg.ops != NULL);
    assert_true(g_m.captured_cfg.ops->irq_prepare != NULL);

    /* Verify DMA and paired local IRQ save/restore + rp1_irq adapters */
    assert_eq(1, g_m.dma_alloc_calls);
    assert_eq(1, g_m.dma_free_calls);
    assert_eq(3, g_m.local_irq_save_calls);
    assert_eq(3, g_m.local_irq_restore_calls);
    assert_eq(0, g_m.local_irq_depth);
    assert_eq(3, g_m.rp1_irq_prepare_calls);
    assert_eq(6U, g_m.last_irq_source);
    assert_eq((int)RP1_IRQ_LEVEL_HIGH, (int)g_m.last_irq_trigger);
    assert_eq(1, g_m.rp1_irq_commit_calls);
    assert_eq(1, g_m.rp1_irq_abort_calls);
    assert_eq(1, g_m.rp1_irq_release_calls);
    assert_true(g_m.last_irq_mask_verified);

    /* Verify platform_driver remove forwards to cadence_gem_remove and
     * subsequent UDM device_unbind is idempotent and drains devres. */
    struct device *d = device_find_by_name("rp1-eth-0");
    assert_true(d != NULL);
    assert_eq(1U, devres_count(d));
    assert_eq(0, rp1_eth__test_remove());
    assert_eq(1, g_m.gem_remove_calls);
    device_unbind_driver(d);
    assert_eq(1, g_m.gem_remove_calls);
    assert_eq(0U, devres_count(d));
    device_put(d);

    /* Verify poll-only fallback when DTB irq_valid == false */
    mock_reset();
    g_m.desc.irq_valid = false;
    assert_eq(0, aarch64_rp1_eth_prepare(&bctx));
    assert_eq(0, rp1_eth__test_init());
    assert_eq(1, g_m.gem_probe_calls);
    assert_true(g_m.captured_cfg.ops != NULL);
    assert_true(g_m.captured_cfg.ops->irq_prepare == NULL);
    d = device_find_by_name("rp1-eth-0");
    assert_true(d != NULL);
    device_unbind_driver(d);
    assert_eq(0U, devres_count(d));
    device_put(d);
}

TEST_FUNC(test_rp1_eth_devres_unbind_and_quarantine)
{
    struct boot_context bctx;
    memset(&bctx, 0, sizeof(bctx));

    /* 1. Normal UDM unbind invokes cadence_gem_remove once and clears devres */
    mock_reset();
    assert_eq(0, aarch64_rp1_eth_prepare(&bctx));
    assert_eq(0, rp1_eth__test_init());
    struct device *d = device_find_by_name("rp1-eth-0");
    assert_true(d != NULL);
    assert_eq(1U, devres_count(d));
    device_unbind_driver(d);
    assert_eq(1, g_m.gem_remove_calls);
    assert_false(d->quarantined);
    assert_eq(0U, devres_count(d));
    assert_eq(0U, devres_quarantined_count(d));
    device_put(d);

    /* 2. Failed cadence_gem_remove quarantines device and retains devres action */
    mock_reset();
    assert_eq(0, aarch64_rp1_eth_prepare(&bctx));
    assert_eq(0, rp1_eth__test_init());
    d = device_find_by_name("rp1-eth-0");
    assert_true(d != NULL);
    assert_eq(1U, devres_count(d));
    g_m.gem_remove_rc = -EIO;
    device_unbind_driver(d);
    assert_eq(1, g_m.gem_remove_calls);
    assert_true(d->quarantined);
    assert_eq(0U, devres_count(d));
    assert_eq(1U, devres_quarantined_count(d));
    devres_reclaim_quarantined_for_test(d);
    device_put(d);
}

HOST_CASE(aarch64_rp1_eth, test_non_rpi5_and_prepare_failures, NULL, test_non_rpi5_and_prepare_failures, NULL);
HOST_CASE(aarch64_rp1_eth, test_prepare_udm_bind_and_irq_dma_adapters, NULL, test_prepare_udm_bind_and_irq_dma_adapters, NULL);
HOST_CASE(aarch64_rp1_eth, test_rp1_eth_devres_unbind_and_quarantine, NULL, test_rp1_eth_devres_unbind_and_quarantine, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
