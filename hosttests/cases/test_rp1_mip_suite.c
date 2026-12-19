/* @os01-test
 * id: test_rp1_mip_suite
 * layer: host
 * subsystem: intr
 * timing: strict
 * tier: nightly
 * link: rp1-mip-suite
 * scenarios: [intr.aarch64.bcm2712_mip, intr.aarch64.bcm2712_mip_msi, intr.aarch64.rp1_msix]
 */
/*
 * test_rp1_mip_suite.c — aggregated BCM2712 MIP, MIP PCI MSI/MSI-X domain,
 * and RP1 MSI-X interrupt service host test suite (3 -> 1).
 */

#include "test_framework.h"
#include <arch/aarch64/rp1_pcie.h>
#include <arch/aarch64/bcm2712_mip.h>
#include <arch/aarch64/gic.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <arch/pci_msi.h>
#include <arch/aarch64/pci_msi.h>
#include <arch/aarch64/gicv3_its.h>
#include <arch/aarch64/pcie.h>
#include <bus/pci/msi.h>
#include <bus/pci/pci.h>
#include <stdlib.h>
#include <arch/aarch64/rp1_irq.h>
#include <device/boot.h>
#include <setjmp.h>

#define HOSTTEST_SUITE_ID "hosttests"

int g_log_level = 0;
void _log_info_impl(const char *fmt, ...) { (void)fmt; }
void _log_warn_impl(const char *fmt, ...) { (void)fmt; }
void _log_err_impl(const char *fmt, ...) { (void)fmt; }

enum rp1_suite_mode {
    RP1_MODE_MIP = 0,
    RP1_MODE_MSI = 1,
    RP1_MODE_IRQ = 2,
};
static enum rp1_suite_mode g_rp1_mode = RP1_MODE_MIP;

/* ==================== BCM2712 MIP ==================== */

/* ── Mock hardware & stubs ────────────────────────────────────────────── */
static uint32_t mip_g_rc_regs[0x10000 / 4];
static uint32_t mip_g_mip_regs[0x1000 / 4];
static uint32_t mip_g_gicd[0x400];
static uint32_t mip_g_gicc[0x20];
static struct gic_dev mip_g_gic_dev;
static struct aarch64_rp1_irq_platform mip_g_plat;

static uint8_t mip_g_bsp_target = 0x01u;
static bool g_drop_rc_bar4_write;
static bool g_drop_rc_bar4_restore;
static bool mip_g_drop_mip_cfg_write;
static bool g_drop_mip_hmask_set;
static bool g_drop_gic_icfgr_write;
static bool g_drop_gic_enable_write;
static bool g_drop_gic_restore_write;
static uint32_t g_rc_write_log[32];
static unsigned mip_g_rc_write_count;

static struct gic_dev *mip_gic_dev_current(void) { return &mip_g_gic_dev; }
static uint8_t mip_gic_target_bit_get(uint32_t cpu) { return cpu == 0 ? mip_g_bsp_target : 0u; }

static int mip_aarch64_rp1_mmio_read32(const struct aarch64_rp1_irq_platform *p,
                            enum aarch64_rp1_mmio_space space,
                            uint32_t off, uint32_t *value)
{
    if (!p || !p->valid || !value || (off & 3u) != 0u)
        return -EINVAL;
    if (space == RP1_MMIO_RC) {
        if (off >= sizeof(mip_g_rc_regs))
            return -ERANGE;
        *value = mip_g_rc_regs[off / 4u];
        return 0;
    }
    if (space == RP1_MMIO_MIP) {
        if (off >= sizeof(mip_g_mip_regs))
            return -ERANGE;
        *value = mip_g_mip_regs[off / 4u];
        return 0;
    }
    return -EINVAL;
}

static int mip_aarch64_rp1_mmio_write32(const struct aarch64_rp1_irq_platform *p,
                             enum aarch64_rp1_mmio_space space,
                             uint32_t off, uint32_t value)
{
    if (!p || !p->valid || (off & 3u) != 0u)
        return -EINVAL;
    if (space == RP1_MMIO_RC) {
        if (off >= sizeof(mip_g_rc_regs))
            return -ERANGE;
        if (mip_g_rc_write_count < 32u)
            g_rc_write_log[mip_g_rc_write_count++] = off;
        if (g_drop_rc_bar4_write && off == 0x40d4u && (value & 0x1fu) != 0u)
            return 0;
        if (g_drop_rc_bar4_restore && off == 0x410cu && value == 0u)
            return 0;
        mip_g_rc_regs[off / 4u] = value;
        return 0;
    }
    if (space == RP1_MMIO_MIP) {
        if (off >= sizeof(mip_g_mip_regs))
            return -ERANGE;
        if (mip_g_drop_mip_cfg_write && (off == 0x20u || off == 0x30u))
            return 0;
        if (g_drop_mip_hmask_set && off == 0x40u && value != 0u)
            return 0;
        mip_g_mip_regs[off / 4u] = value;
        return 0;
    }
    return -EINVAL;
}

static void mip_gic_host_mmio_write(volatile uint32_t *address, uint32_t value)
{
    if (g_drop_gic_icfgr_write && address >= &mip_g_gicd[0xC00u / 4u] &&
        address < &mip_g_gicd[0xD00u / 4u])
        return;
    if (g_drop_gic_enable_write && address >= &mip_g_gicd[0x100u / 4u] &&
        address < &mip_g_gicd[0x180u / 4u])
        return;
    if (g_drop_gic_restore_write && address >= &mip_g_gicd[0x400u / 4u] &&
        address < &mip_g_gicd[0x480u / 4u])
        return;
    if (address >= &mip_g_gicd[0x100u / 4u] && address < &mip_g_gicd[0x180u / 4u]) {
        *address |= value;
        return;
    }
    if (address >= &mip_g_gicd[0x180u / 4u] && address < &mip_g_gicd[0x200u / 4u]) {
        uint32_t idx = (uint32_t)(address - &mip_g_gicd[0x180u / 4u]);
        mip_g_gicd[(0x100u / 4u) + idx] &= ~value;
        return;
    }
    if (address >= &mip_g_gicd[0x200u / 4u] && address < &mip_g_gicd[0x280u / 4u]) {
        *address |= value;
        return;
    }
    if (address >= &mip_g_gicd[0x280u / 4u] && address < &mip_g_gicd[0x300u / 4u]) {
        uint32_t idx = (uint32_t)(address - &mip_g_gicd[0x280u / 4u]);
        mip_g_gicd[(0x200u / 4u) + idx] &= ~value;
        return;
    }
    *address = value;
}

static uint32_t mip_gic_host_mmio_read(volatile uint32_t *address)
{
    return *address;
}

static void dummy_handler(uint32_t intid, uint64_t param, struct pt_regs *regs)
{
    (void)intid; (void)param; (void)regs;
}

static void mip_reset_env(uint32_t nr_lines, bool security_extn)
{
    memset(mip_g_rc_regs, 0, sizeof(mip_g_rc_regs));
    memset(mip_g_mip_regs, 0, sizeof(mip_g_mip_regs));
    memset(mip_g_gicd, 0, sizeof(mip_g_gicd));
    memset(mip_g_gicc, 0, sizeof(mip_g_gicc));
    memset(&mip_g_plat, 0, sizeof(mip_g_plat));
    mip_g_bsp_target = 0x01u;
    g_drop_rc_bar4_write = false;
    g_drop_rc_bar4_restore = false;
    mip_g_drop_mip_cfg_write = false;
    g_drop_mip_hmask_set = false;
    g_drop_gic_icfgr_write = false;
    g_drop_gic_enable_write = false;
    g_drop_gic_restore_write = false;
    mip_g_rc_write_count = 0;

    mip_g_gicd[0x008u / 4u] = 0x0200043bu; /* IIDR */
    mip_g_gicd[0x004u / 4u] = ((nr_lines - 1u) & 0x1fu) |
                           (security_extn ? (1u << 10) : 0u);
    assert_eq(0, gic_dev_init(&mip_g_gic_dev, mip_g_gicd, mip_g_gicc));
    for (uint32_t i = 0; i < 1020u; i++)
        (void)gic_unregister_handler(i);

    mip_g_plat.valid = true;
    mip_g_plat.desc.valid = true;
    mip_g_plat.desc.rc_reg_base = UINT64_C(0x1000120000);
    mip_g_plat.desc.rc_reg_size = 0x9310u;
    mip_g_plat.desc.mip_cpu_pa = UINT64_C(0x1000130000);
    mip_g_plat.desc.mip_span = 0xc0u;
    mip_g_plat.desc.msi_pci_addr = UINT64_C(0xfffffff000);
    mip_g_plat.desc.base_spi = 128u;
    mip_g_plat.desc.count = 64u;
    mip_g_plat.desc.offset = 0u;
    mip_g_plat.rc_va = (volatile uint8_t *)mip_g_rc_regs;
    mip_g_plat.mip_va = (volatile uint8_t *)mip_g_mip_regs;
    mip_g_plat.rc_span = 0x10000u;
    mip_g_plat.mip_span = 0x1000u;

    /* Existing xHCI BAR2 DMA window [0..2 GiB) */
    mip_g_rc_regs[0x4034u / 4u] = 16u;
}

static void test_inbound_window_borrow_program_and_conflicts(void)
{
    struct aarch64_rp1_msi_window win;

    /* 1. Borrow existing 4 KiB window in BAR4 with zero RC writes */
    mip_reset_env(8u, false);
    mip_g_rc_regs[0x40d4u / 4u] = 0xfffff000u | 0x1cu;
    mip_g_rc_regs[0x40d8u / 4u] = 0x000000ffu;
    mip_g_rc_regs[0x410cu / 4u] = 0x00130000u | 1u;
    mip_g_rc_regs[0x4110u / 4u] = 0x00000010u;
    assert_eq(0, aarch64_rp1_msi_window_claim(&mip_g_plat, &win));
    assert_false(win.programmed);
    assert_eq(4u, win.slot);
    assert_eq(0u, mip_g_rc_write_count);
    assert_eq(0, aarch64_rp1_msi_window_restore(&mip_g_plat, &win));
    assert_eq(0u, mip_g_rc_write_count);

    /* 2. Program free BAR4, verify order (size last; disable size first on restore) */
    mip_reset_env(8u, false);
    assert_eq(0, aarch64_rp1_msi_window_claim(&mip_g_plat, &win));
    assert_true(win.programmed);
    assert_eq(4u, win.slot);
    assert_eq(0xfffff000u | 0x1cu, mip_g_rc_regs[0x40d4u / 4u]);
    assert_eq(0x000000ffu, mip_g_rc_regs[0x40d8u / 4u]);
    assert_eq(0x00130000u | 1u, mip_g_rc_regs[0x410cu / 4u]);
    assert_eq(0x00000010u, mip_g_rc_regs[0x4110u / 4u]);
    assert_true(mip_g_rc_write_count >= 5u);
    assert_eq(0x40d4u, g_rc_write_log[mip_g_rc_write_count - 1u]);

    mip_g_rc_write_count = 0;
    assert_eq(0, aarch64_rp1_msi_window_restore(&mip_g_plat, &win));
    assert_eq(0x40d4u, g_rc_write_log[0]); /* size cleared first */
    assert_eq(0u, mip_g_rc_regs[0x40d4u / 4u]);
    assert_eq(0u, mip_g_rc_regs[0x410cu / 4u]);
    assert_eq(16u, mip_g_rc_regs[0x4034u / 4u]); /* BAR2 DMA untouched */

    /* 3. Wide window mismatch (> 4 KiB) conflicts */
    mip_reset_env(8u, false);
    mip_g_rc_regs[0x40d4u / 4u] = 0xffff0000u | 1u; /* 64 KiB */
    mip_g_rc_regs[0x40d8u / 4u] = 0x000000ffu;
    mip_g_rc_regs[0x410cu / 4u] = 0x00130000u | 1u;
    mip_g_rc_regs[0x4110u / 4u] = 0x00000010u;
    assert_true(aarch64_rp1_msi_window_claim(&mip_g_plat, &win) < 0);

    /* 4. Internal MSI address match conflicts */
    mip_reset_env(8u, false);
    mip_g_rc_regs[0x4044u / 4u] = 0xfffff000u | 1u;
    mip_g_rc_regs[0x4048u / 4u] = 0x000000ffu;
    assert_true(aarch64_rp1_msi_window_claim(&mip_g_plat, &win) < 0);

    /* 5. Unknown size encoding conflicts */
    mip_reset_env(8u, false);
    mip_g_rc_regs[0x40d4u / 4u] = 25u; /* unknown */
    assert_true(aarch64_rp1_msi_window_claim(&mip_g_plat, &win) < 0);

    /* 6. No free slot (all BAR4..10 busy with non-overlapping ranges) */
    mip_reset_env(8u, false);
    for (unsigned i = 0; i < 7u; i++) {
        mip_g_rc_regs[(0x40d4u + 8u * i) / 4u] = (i * 0x10000u) | 0x1cu;
        mip_g_rc_regs[(0x410cu + 8u * i) / 4u] = 1u;
    }
    assert_true(aarch64_rp1_msi_window_claim(&mip_g_plat, &win) < 0);

    /* 7. Readback failure on BAR4 + restore failure quarantines slot */
    mip_reset_env(8u, false);
    g_drop_rc_bar4_write = true;
    g_drop_rc_bar4_restore = true;
    assert_true(aarch64_rp1_msi_window_claim(&mip_g_plat, &win) < 0);
    assert_true(win.quarantined);
    g_drop_rc_bar4_write = false;
    g_drop_rc_bar4_restore = false;
    assert_eq(0, aarch64_rp1_msi_window_claim(&mip_g_plat, &win));
    assert_eq(5u, win.slot); /* skipped quarantined slot 4 */
}

static void test_mip_slots_and_gic_spi_state(void)
{
    struct bcm2712_mip_route r0, r1, r2;
    struct gic_spi_state saved;

    /* 1. base_spi=128, offset=8, count=8, skip slot 0 (pending) & slot 1 (handler) -> slot 2 */
    mip_reset_env(8u, false); /* nr_intids = 256 */
    mip_g_plat.desc.base_spi = 128u;
    mip_g_plat.desc.offset = 8u;
    mip_g_plat.desc.count = 8u;
    mip_g_bsp_target = 0x04u;

    /* INTID 168 (slot 0): pending in GIC -> must be skipped without touching */
    mip_g_gicd[(0x200u + (168u / 32u) * 4u) / 4u] = (1u << (168u % 32u));
    /* INTID 169 (slot 1): existing handler -> must be skipped */
    assert_eq(0, gic_register_handler(169u, dummy_handler, 1u, "other"));

    /* Pre-populate INTID 170 (slot 2) GIC state to verify full snapshot & restore */
    mip_g_gicd[(0x400u + (170u / 4u) * 4u) / 4u] = (0xa0u << ((170u % 4u) * 8u));
    mip_g_gicd[(0x800u + (170u / 4u) * 4u) / 4u] = (0x02u << ((170u % 4u) * 8u));
    assert_eq(0, gic_spi_get_state(&mip_g_gic_dev, 170u, &saved));
    assert_eq(0xa0u, saved.priority);
    assert_eq(0x02u, saved.target);
    assert_false(saved.edge);
    assert_true(saved.group_writable);

    assert_eq(0, bcm2712_mip_reserve(&mip_g_plat, dummy_handler, 0x25u, &r0));
    assert_eq(10u, r0.data);
    assert_eq(170u, r0.intid);
    assert_eq(UINT64_C(0xfffffff000), r0.address);
    assert_eq(0, bcm2712_mip_enable(&r0));
    assert_eq(0, bcm2712_mip_disable(&r0));
    assert_eq(0, bcm2712_mip_clear_probe(&r0));
    assert_eq(0, bcm2712_mip_release(&r0, true));

    /* Verify GIC priority, target, edge restored */
    struct gic_spi_state after;
    assert_eq(0, gic_spi_get_state(&mip_g_gic_dev, 170u, &after));
    assert_eq(0xa0u, after.priority);
    assert_eq(0x02u, after.target);
    assert_false(after.edge);
    assert_true(gic_get_handler(170u, NULL) == NULL);

    /* 2. SecurityExtn=1 disables group_writable */
    mip_reset_env(8u, true);
    assert_eq(0, gic_spi_get_state(&mip_g_gic_dev, 160u, &saved));
    assert_false(saved.group_writable);

    /* 3. Span OOB beyond nr_intids rejected */
    mip_reset_env(5u, false); /* nr_intids = 160 */
    mip_g_plat.desc.base_spi = 128u;
    mip_g_plat.desc.offset = 0u;
    mip_g_plat.desc.count = 8u; /* 32+128+8 = 168 > 160 */
    assert_true(bcm2712_mip_reserve(&mip_g_plat, dummy_handler, 0u, &r1) < 0);

    /* 4. Fault injection: GIC ICFGR write dropped + MIP hmask restore fails -> quarantined */
    mip_reset_env(8u, false);
    mip_g_plat.desc.base_spi = 128u;
    mip_g_plat.desc.offset = 0u;
    mip_g_plat.desc.count = 2u;
    assert_eq(0, bcm2712_mip_reserve(&mip_g_plat, dummy_handler, 1u, &r1));
    mip_g_mip_regs[0x40u / 4u] = (1u << 1u); /* slot 1 was masked */
    g_drop_gic_icfgr_write = true;
    g_drop_mip_hmask_set = true;
    assert_true(bcm2712_mip_reserve(&mip_g_plat, dummy_handler, 2u, &r2) < 0);
    assert_true(r2.quarantined);
    g_drop_gic_icfgr_write = false;
    g_drop_mip_hmask_set = false;
    /* Exhausted: no more slots */
    assert_true(bcm2712_mip_reserve(&mip_g_plat, dummy_handler, 3u, &r2) < 0);
    assert_eq(0, bcm2712_mip_release(&r1, true));
}

/* ==================== BCM2712 MIP MSI ==================== */

/* ── Mock hardware & stubs ────────────────────────────────────────────── */
static uint32_t msi_g_rc_regs[0x10000 / 4];
static uint32_t msi_g_mip_regs[0x1000 / 4];
static uint32_t msi_g_msix_table[64 * 4];
static uint32_t msi_g_gicd[0x400];
static uint32_t msi_g_gicc[0x20];
static struct gic_dev msi_g_gic_dev;
static struct aarch64_rp1_irq_platform msi_g_plat;

static uint8_t msi_g_bsp_target = 0x01u;
static bool g_v2m_enabled = false;
static bool msi_g_drop_mip_cfg_write = false;
static uint32_t g_drop_mip_cfg_slot = 0xFFFFFFFFu;
static unsigned msi_g_rc_write_count = 0;

/* Mock PCI config space (256 bytes) */
static uint32_t g_pci_cfg[64];

/* Callback observation */
static uint32_t g_cb_count = 0;
static uint32_t g_cb_last_irq = 0;
static void *g_cb_last_ctx = NULL;

void *kmalloc(size_t size, int flags)
{
    (void)flags;
    return calloc(1, size ? size : 1);
}

static struct gic_dev *msi_gic_dev_current(void) { return &msi_g_gic_dev; }
static uint8_t msi_gic_target_bit_get(uint32_t cpu) { return cpu == 0 ? msi_g_bsp_target : 0u; }

/* Strong ITS getter fixture: the dispatcher probes gicv3_its_msi_domain_ops()
 * first; the switch selects it without linking the real GICv3 ITS backend. */
static bool g_test_its_enabled = false;

static bool test_its_msi_supported(const struct pci_device *pdev)
{
    return pdev != NULL && g_test_its_enabled;
}

static const struct pci_msi_domain_ops s_test_its_domain_ops = {
    .supported = test_its_msi_supported,
};

const struct pci_msi_domain_ops *gicv3_its_msi_domain_ops(void)
{
    return &s_test_its_domain_ops;
}

bool aarch64_v2m_query(const struct pci_device *pdev,
                       uint64_t *out_doorbell_phys,
                       uint32_t *out_base_spi,
                       uint32_t *out_num_spis)
{
    if (!pdev || !g_v2m_enabled) {
        return false;
    }
    if (out_doorbell_phys) *out_doorbell_phys = 0x08020040ULL;
    if (out_base_spi) *out_base_spi = 80u;
    if (out_num_spis) *out_num_spis = 64u;
    return true;
}

/* Recording PCI MMIO mapper fixture: captures the latest request and
 * returns a caller-chosen code/output (default keeps the old -ENOTSUP). */
static int g_map_mmio_ret = -ENOTSUP;
static void *g_map_mmio_out = NULL;
static int g_map_mmio_calls = 0;
static const struct pci_device *g_map_mmio_last_pdev = NULL;
static uint64_t g_map_mmio_last_phys = 0;
static uint64_t g_map_mmio_last_len = 0;

int aarch64_pci_map_mmio_dev(const struct pci_device *pdev,
                             uint64_t cpu_phys,
                             uint64_t length,
                             void **out_virt)
{
    g_map_mmio_calls++;
    g_map_mmio_last_pdev = pdev;
    g_map_mmio_last_phys = cpu_phys;
    g_map_mmio_last_len = length;
    if (out_virt) *out_virt = g_map_mmio_out;
    return g_map_mmio_ret;
}

int pci_config_read32(struct pci_device *pdev, uint16_t offset, uint32_t *out)
{
    (void)pdev;
    if (!out || (offset & 3u) != 0u || offset >= sizeof(g_pci_cfg))
        return -EINVAL;
    *out = g_pci_cfg[offset / 4u];
    return 0;
}

int pci_config_write32(struct pci_device *pdev, uint16_t offset, uint32_t value)
{
    (void)pdev;
    if ((offset & 3u) != 0u || offset >= sizeof(g_pci_cfg))
        return -EINVAL;
    if (offset == 0x04u) {
        /* Preserve read-only PCI_STATUS bits (e.g. CAP_LIST bit 20). */
        g_pci_cfg[1] = (g_pci_cfg[1] & 0xFFFF0000u) | (value & 0xFFFFu);
        return 0;
    }
    g_pci_cfg[offset / 4u] = value;
    return 0;
}

int pci_bar_window(const struct pci_device *pdev, unsigned int index,
                   enum pci_bar_kind required, uint64_t offset,
                   uint64_t length, uint64_t *physical)
{
    if (!pdev || index >= 6u || !physical)
        return -EINVAL;
    const struct pci_bar *b = &pdev->bars[index];
    if (!b->valid || b->kind != required || offset > b->size || length > b->size - offset)
        return -EINVAL;
    *physical = b->address + offset;
    return 0;
}

static int msi_aarch64_rp1_mmio_read32(const struct aarch64_rp1_irq_platform *p,
                            enum aarch64_rp1_mmio_space space,
                            uint32_t off, uint32_t *value)
{
    if (!p || !p->valid || !value || (off & 3u) != 0u)
        return -EINVAL;
    if (space == RP1_MMIO_RC) {
        if (off >= sizeof(msi_g_rc_regs))
            return -ERANGE;
        *value = msi_g_rc_regs[off / 4u];
        return 0;
    }
    if (space == RP1_MMIO_MIP) {
        if (off >= sizeof(msi_g_mip_regs))
            return -ERANGE;
        *value = msi_g_mip_regs[off / 4u];
        return 0;
    }
    return -EINVAL;
}

static int msi_aarch64_rp1_mmio_write32(const struct aarch64_rp1_irq_platform *p,
                             enum aarch64_rp1_mmio_space space,
                             uint32_t off, uint32_t value)
{
    if (!p || !p->valid || (off & 3u) != 0u)
        return -EINVAL;
    if (space == RP1_MMIO_RC) {
        if (off >= sizeof(msi_g_rc_regs))
            return -ERANGE;
        msi_g_rc_write_count++;
        msi_g_rc_regs[off / 4u] = value;
        return 0;
    }
    if (space == RP1_MMIO_MIP) {
        if (off >= sizeof(msi_g_mip_regs))
            return -ERANGE;
        if (msi_g_drop_mip_cfg_write && (off == 0x20u || off == 0x30u)) {
            if (g_drop_mip_cfg_slot == 0xFFFFFFFFu ||
                (off == 0x20u && g_drop_mip_cfg_slot < 32u &&
                 (value & (1u << g_drop_mip_cfg_slot)) != 0u)) {
                return 0;
            }
        }
        msi_g_mip_regs[off / 4u] = value;
        return 0;
    }
    return -EINVAL;
}

static void msi_gic_host_mmio_write(volatile uint32_t *address, uint32_t value)
{
    if (address >= &msi_g_gicd[0x100u / 4u] && address < &msi_g_gicd[0x180u / 4u]) {
        *address |= value;
        return;
    }
    if (address >= &msi_g_gicd[0x180u / 4u] && address < &msi_g_gicd[0x200u / 4u]) {
        uint32_t idx = (uint32_t)(address - &msi_g_gicd[0x180u / 4u]);
        msi_g_gicd[(0x100u / 4u) + idx] &= ~value;
        return;
    }
    if (address >= &msi_g_gicd[0x200u / 4u] && address < &msi_g_gicd[0x280u / 4u]) {
        *address |= value;
        return;
    }
    if (address >= &msi_g_gicd[0x280u / 4u] && address < &msi_g_gicd[0x300u / 4u]) {
        uint32_t idx = (uint32_t)(address - &msi_g_gicd[0x280u / 4u]);
        msi_g_gicd[(0x200u / 4u) + idx] &= ~value;
        return;
    }
    *address = value;
}

static uint32_t msi_gic_host_mmio_read(volatile uint32_t *address)
{
    return *address;
}

extern void gicv2m_msi_set_gic_dev_for_test(struct gic_dev *dev);
extern void gicv2m_msi_reset_for_test(void);

static void legacy_dummy_handler(uint32_t intid, uint64_t param, struct pt_regs *regs)
{
    (void)intid; (void)param; (void)regs;
}

static void pci_test_handler(uint32_t irq_id, void *ctx, pt_regs_t *regs)
{
    (void)regs;
    g_cb_count++;
    g_cb_last_irq = irq_id;
    g_cb_last_ctx = ctx;
}

static void init_mock_pdev(struct pci_device *pdev)
{
    memset(pdev, 0, sizeof(*pdev));
    pdev->bars[0].valid = true;
    pdev->bars[0].kind = PCI_BAR_MMIO64;
    pdev->bars[0].address = msi_g_plat.endpoint.bar0_cpu;
    pdev->bars[0].size = 0x4000ULL;
}

static uint32_t get_vec_irq(const struct pci_device *pdev, uint16_t idx)
{
    uint32_t irq = 0;
    assert_eq(0, pci_irq_vector_info(pdev, idx, &irq, NULL));
    return irq;
}

static void msi_reset_env(void)
{
    memset(msi_g_rc_regs, 0, sizeof(msi_g_rc_regs));
    memset(msi_g_mip_regs, 0, sizeof(msi_g_mip_regs));
    memset(msi_g_msix_table, 0, sizeof(msi_g_msix_table));
    memset(msi_g_gicd, 0, sizeof(msi_g_gicd));
    memset(msi_g_gicc, 0, sizeof(msi_g_gicc));
    memset(&msi_g_plat, 0, sizeof(msi_g_plat));
    memset(g_pci_cfg, 0, sizeof(g_pci_cfg));

    msi_g_bsp_target = 0x01u;
    g_v2m_enabled = false;
    g_test_its_enabled = false;
    g_map_mmio_ret = -ENOTSUP;
    g_map_mmio_out = NULL;
    g_map_mmio_calls = 0;
    g_map_mmio_last_pdev = NULL;
    g_map_mmio_last_phys = 0;
    g_map_mmio_last_len = 0;
    msi_g_drop_mip_cfg_write = false;
    g_drop_mip_cfg_slot = 0xFFFFFFFFu;
    msi_g_rc_write_count = 0;
    g_cb_count = 0;
    g_cb_last_irq = 0;
    g_cb_last_ctx = NULL;

    bcm2712_mip_reset_for_test();
    bcm2712_mip_msi_reset_for_test();
    gicv2m_msi_reset_for_test();

    /* GICv2 with 256 INTIDs (nr_lines = 8) */
    msi_g_gicd[0x008u / 4u] = 0x0200043bu;
    msi_g_gicd[0x004u / 4u] = 7u;
    assert_eq(0, gic_dev_init(&msi_g_gic_dev, msi_g_gicd, msi_g_gicc));
    gicv2m_msi_set_gic_dev_for_test(&msi_g_gic_dev);
    for (uint32_t i = 0; i < 1020u; i++)
        (void)gic_unregister_handler(i);

    msi_g_plat.valid = true;
    msi_g_plat.desc.valid = true;
    msi_g_plat.desc.rc_reg_base = UINT64_C(0x1000120000);
    msi_g_plat.desc.rc_reg_size = 0x9310u;
    msi_g_plat.desc.mip_cpu_pa = UINT64_C(0x1000130000);
    msi_g_plat.desc.mip_span = 0xc0u;
    msi_g_plat.desc.msi_pci_addr = UINT64_C(0xfffffff000);
    msi_g_plat.desc.base_spi = 128u;
    msi_g_plat.desc.count = 64u;
    msi_g_plat.desc.offset = 0u;
    msi_g_plat.endpoint.bar0_cpu = UINT64_C(0x1f00000000);
    msi_g_plat.bar0.table_offset = 0x0000u;
    msi_g_plat.bar0.entries = 61u;
    msi_g_plat.rc_va = (volatile uint8_t *)msi_g_rc_regs;
    msi_g_plat.mip_va = (volatile uint8_t *)msi_g_mip_regs;
    msi_g_plat.table_va = (volatile uint8_t *)msi_g_msix_table;
    msi_g_plat.rc_span = 0x10000u;
    msi_g_plat.mip_span = 0x1000u;
    msi_g_plat.table_span = sizeof(msi_g_msix_table);

    /* Existing BAR2 DMA window [0..2 GiB) */
    msi_g_rc_regs[0x4034u / 4u] = 16u;

    bcm2712_mip_msi_set_platform_for_test(&msi_g_plat);
}

static void setup_pci_msix_and_msi_caps(bool msi_64bit, uint8_t msi_mmc)
{
    memset(g_pci_cfg, 0, sizeof(g_pci_cfg));
    /* Command: MEM + BME, Status: CAP_LIST (bit 20) */
    g_pci_cfg[0x04 / 4] = (1u << 20) | 0x0006u;
    /* Cap pointer -> 0x40 */
    g_pci_cfg[0x34 / 4] = 0x40u;

    /* Cap 0x40: MSI-X (ID=0x11, next=0x60, 8 vectors -> N-1=7) */
    g_pci_cfg[0x40 / 4] = 0x0011u | (0x60u << 8) | (7u << 16);
    g_pci_cfg[0x44 / 4] = 0x0000u; /* BIR 0, offset 0 */
    g_pci_cfg[0x48 / 4] = 0x1000u; /* PBA BIR 0, offset 0x1000 */

    /* Cap 0x60: MSI (ID=0x05, next=0, MMC=msi_mmc, 64bit=msi_64bit, PVM=1) */
    uint16_t msi_ctrl = (uint16_t)(((uint16_t)(msi_mmc & 7u) << 1) |
                                   (msi_64bit ? (1u << 7) : 0u) |
                                   (1u << 8));
    g_pci_cfg[0x60 / 4] = 0x0005u | ((uint32_t)msi_ctrl << 16);
}

static void test_supported_and_domain_selection(void)
{
    struct pci_device pdev;
    msi_reset_env();
    init_mock_pdev(&pdev);

    assert_false(bcm2712_mip_msi_domain_ops()->supported(NULL));
    assert_true(bcm2712_mip_msi_domain_ops()->supported(&pdev));
    assert_false(gicv3_its_msi_domain_ops()->supported(NULL));

    /* MIP ready and both other switches on: dispatcher short-circuits to ITS */
    g_test_its_enabled = true;
    g_v2m_enabled = true;
    assert_true(arch_pci_msi_domain(&pdev) == gicv3_its_msi_domain_ops());

    /* ITS off, GICv2m active: routes to the GICv2m getter */
    g_test_its_enabled = false;
    assert_true(arch_pci_msi_domain(&pdev) == gicv2m_msi_domain_ops());

    /* GICv2m off too: the real MIP getter */
    g_v2m_enabled = false;
    assert_true(arch_pci_msi_domain(&pdev) == bcm2712_mip_msi_domain_ops());

    /* Total mismatch: fallback is the GICv2m getter, whose supported() is
     * false here; PCI core reports -ENOTSUP through the fallback ops */
    bcm2712_mip_msi_set_platform_for_test(NULL);
    assert_true(arch_pci_msi_domain(&pdev) == gicv2m_msi_domain_ops());
    assert_false(arch_pci_msi_domain(&pdev)->supported(&pdev));
    assert_eq(-ENOTSUP, pci_alloc_irq_vectors(&pdev, 1u, 1u, PCI_IRQ_FLAG_MSI));
    bcm2712_mip_msi_set_platform_for_test(&msi_g_plat);

    /* NULL device: the fallback getter is returned; its supported(NULL) is
     * false and PCI core rejects the NULL allocation with -EINVAL */
    g_v2m_enabled = true;
    assert_true(arch_pci_msi_domain(NULL) == gicv2m_msi_domain_ops());
    assert_false(gicv2m_msi_domain_ops()->supported(NULL));
    assert_eq(-EINVAL, pci_alloc_irq_vectors(NULL, 1u, 1u, PCI_IRQ_FLAG_MSI));
    g_v2m_enabled = false;

    /* Invalid platform or GICv3 or zero BSP target -> unsupported */
    bcm2712_mip_msi_set_platform_for_test(NULL);
    assert_false(bcm2712_mip_msi_domain_ops()->supported(&pdev));
    bcm2712_mip_msi_set_platform_for_test(&msi_g_plat);

    msi_g_gic_dev.is_v3 = true;
    assert_false(bcm2712_mip_msi_domain_ops()->supported(&pdev));
    msi_g_gic_dev.is_v3 = false;

    msi_g_bsp_target = 0u;
    assert_false(bcm2712_mip_msi_domain_ops()->supported(&pdev));
    msi_g_bsp_target = 0x01u;
}

static void test_msix_e2e_lifecycle_and_dispatch(void)
{
    msi_reset_env();
    setup_pci_msix_and_msi_caps(true, 2u);

    struct pci_device pdev;
    init_mock_pdev(&pdev);

    int n = pci_alloc_irq_vectors(&pdev, 1u, 2u, PCI_IRQ_FLAG_MSIX);
    assert_eq(2, n);
    assert_eq((int)PCI_IRQ_MODE_MSIX, (int)pdev.msi.mode);

    /* Inbound BAR4 window programmed: 0xfffffff000 -> 0x1000130000 */
    assert_eq(0xfffff000u | 0x1cu, msi_g_rc_regs[0x40d4u / 4u]);
    assert_eq(0x000000ffu, msi_g_rc_regs[0x40d8u / 4u]);
    assert_eq(0x00130000u | 1u, msi_g_rc_regs[0x410cu / 4u]);
    assert_eq(0x00000010u, msi_g_rc_regs[0x4110u / 4u]);

    /* MIP slots 0 & 1 configured: edge=1, vpu_mask=1, host_mask=0 */
    assert_eq(0x3u, msi_g_mip_regs[0x20u / 4u]);
    assert_eq(0x3u, msi_g_mip_regs[0x60u / 4u]);
    assert_eq(0x0u, msi_g_mip_regs[0x40u / 4u]);

    /* MSI-X table entry 0 & 1 programmed with 64-bit address & hw_slot data */
    assert_eq(0xfffff000u, msi_g_msix_table[0]);
    assert_eq(0x000000ffu, msi_g_msix_table[1]);
    assert_eq(0u, msi_g_msix_table[2]);
    assert_eq(0xfffff000u, msi_g_msix_table[4]);
    assert_eq(0x000000ffu, msi_g_msix_table[5]);
    assert_eq(1u, msi_g_msix_table[6]);

    int marker = 42;
    assert_eq(0, pci_irq_request(&pdev, 0u, pci_test_handler, &marker, "rp1-test"));
    assert_eq(160u, get_vec_irq(&pdev, 0u));

    /* Verify GIC SPI 160 enabled and handler dispatches to pci_test_handler */
    struct gic_spi_state st;
    assert_eq(0, gic_spi_get_state(&msi_g_gic_dev, 160u, &st));
    assert_true(st.enable);
    /* Default BSP target bit routes SPI 160 to 0x01 */
    assert_eq(0x01u, st.target);

    uint64_t param = 0;
    gic_handler_fn fn = gic_get_handler(160u, &param);
    assert_true(fn != NULL);
    fn(160u, param, NULL);
    assert_eq(1u, g_cb_count);
    assert_eq(160u, g_cb_last_irq);
    assert_true(g_cb_last_ctx == &marker);

    /* A non-default BSP target bit must be honored by the SPI bind path */
    assert_eq(0, pci_irq_free(&pdev, 0u));
    msi_g_bsp_target = 0x04u;
    assert_eq(0, pci_irq_request(&pdev, 0u, pci_test_handler, &marker, "rp1-test"));
    assert_eq(0, gic_spi_get_state(&msi_g_gic_dev, 160u, &st));
    assert_eq(0x04u, st.target);
    assert_eq(0xA0u, st.priority);

    /* Mask / Unmask MSI-X vector 0 */
    assert_eq(0, pci_irq_mask(&pdev, 0u));
    assert_true((msi_g_msix_table[3] & 1u) != 0u);
    assert_eq(0, pci_irq_unmask(&pdev, 0u));
    assert_true((msi_g_msix_table[3] & 1u) == 0u);

    /* Teardown restores MIP, GIC, and RC BAR4 window */
    assert_eq(0, pci_irq_free(&pdev, 0u));
    assert_true(gic_get_handler(160u, NULL) == NULL);
    pci_free_irq_vectors(&pdev);

    assert_eq(0u, msi_g_mip_regs[0x20u / 4u]);
    assert_eq(0u, msi_g_mip_regs[0x60u / 4u]);
    assert_eq(0u, msi_g_rc_regs[0x40d4u / 4u]);
    assert_eq(0u, msi_g_rc_regs[0x410cu / 4u]);
}

static void test_spi_bind_errors_and_unbind_ownership(void)
{
    const struct pci_msi_domain_ops *ops = bcm2712_mip_msi_domain_ops();
    struct pci_device pdev;
    msi_reset_env();
    init_mock_pdev(&pdev);
    int cookie = 0;

    /* NULL vector / NULL handler are rejected before any GIC access */
    struct pci_msi_vector probe;
    memset(&probe, 0, sizeof(probe));
    assert_eq(-EINVAL, ops->bind_handler(&pdev, NULL, pci_test_handler, NULL, "t"));
    assert_eq(-EINVAL, ops->bind_handler(&pdev, &probe, NULL, NULL, "t"));

    /* SPI range: below SPI_FIRST, at nr_intids, at GIC_HANDLER_MAX */
    probe.arch_irq = 31u;
    assert_eq(-EINVAL, ops->bind_handler(&pdev, &probe, pci_test_handler, NULL, "t"));
    probe.arch_irq = msi_g_gic_dev.nr_intids;
    assert_eq(-EINVAL, ops->bind_handler(&pdev, &probe, pci_test_handler, NULL, "t"));
    probe.arch_irq = GIC_HANDLER_MAX;
    assert_eq(-EINVAL, ops->bind_handler(&pdev, &probe, pci_test_handler, NULL, "t"));
    assert_null(gic_get_handler(probe.arch_irq, NULL));

    /* GICv3 or a zero BSP target bit: a valid bind is rejected with
     * -ENOTSUP and leaves no vector field or GIC handler changes */
    probe.arch_irq = 160u;
    msi_g_gic_dev.is_v3 = true;
    assert_eq(-ENOTSUP, ops->bind_handler(&pdev, &probe, pci_test_handler, &cookie, "t"));
    msi_g_gic_dev.is_v3 = false;
    assert_null(probe.handler);
    assert_null(probe.ctx);
    assert_null(gic_get_handler(160u, NULL));

    msi_g_bsp_target = 0u;
    assert_eq(-ENOTSUP, ops->bind_handler(&pdev, &probe, pci_test_handler, &cookie, "t"));
    msi_g_bsp_target = 0x01u;
    assert_null(gic_get_handler(160u, NULL));

    /* SPI 160 occupied by a legacy handler: bind fails with -EBUSY, the
     * original handler is retained and the vector stays clean */
    struct bcm2712_mip_route route;
    assert_eq(0, bcm2712_mip_reserve(&msi_g_plat, legacy_dummy_handler, 7u, &route));
    assert_eq(160u, route.intid);
    assert_eq(-EBUSY, ops->bind_handler(&pdev, &probe, pci_test_handler, &cookie, "t"));
    assert_null(probe.handler);
    assert_null(probe.ctx);
    assert_true(gic_get_handler(160u, NULL) == legacy_dummy_handler);

    /* Free the SPI and preset its enable bit: set_edge fails with -1 and the
     * bind rolls back (disable, unregister, clear handler/ctx) */
    assert_eq(0, bcm2712_mip_release(&route, true));
    (void)gic_unregister_handler(160u);
    msi_g_gicd[(0x100u / 4u) + (160u / 32u)] |= (1u << (160u % 32u));
    struct gic_spi_state st;
    assert_eq(-1, ops->bind_handler(&pdev, &probe, pci_test_handler, &cookie, "t"));
    assert_eq(0, gic_spi_get_state(&msi_g_gic_dev, 160u, &st));
    assert_false(st.enable);
    assert_null(gic_get_handler(160u, NULL));
    assert_null(probe.handler);
    assert_null(probe.ctx);

    /* Immediate rebind succeeds now that the SPI is disabled again */
    assert_eq(0, ops->bind_handler(&pdev, &probe, pci_test_handler, &cookie, "t"));

    /* Preset pending and clear the target bit: direct unbind ignores the
     * target bit, clears enable/pending/GIC handler, and leaves the vector
     * fields owned by the caller untouched */
    msi_g_gicd[(0x200u / 4u) + (160u / 32u)] |= (1u << (160u % 32u));
    msi_g_bsp_target = 0u;
    assert_eq(0, ops->unbind_handler(&pdev, &probe));
    assert_eq(0, gic_spi_get_state(&msi_g_gic_dev, 160u, &st));
    assert_false(st.enable);
    assert_false(st.pending);
    assert_null(gic_get_handler(160u, NULL));
    assert_false(probe.registered);
    assert_true(probe.handler == pci_test_handler);
    assert_true(probe.ctx == &cookie);
    msi_g_bsp_target = 0x01u;

    /* Fresh environment: alloc + bind through the real ops, mark the vector
     * registered as the PCI core would, then free_vectors must fully clean
     * up the GIC handler, vector fields, MIP slot, and inbound window */
    msi_reset_env();
    init_mock_pdev(&pdev);
    struct pci_msi_vector vec2;
    memset(&vec2, 0, sizeof(vec2));
    assert_eq(0, ops->alloc_vectors(&pdev, 1u, false, &vec2));
    assert_eq(160u, vec2.arch_irq);
    assert_eq(0, ops->bind_handler(&pdev, &vec2, pci_test_handler, &cookie, "t"));
    vec2.registered = true;
    ops->free_vectors(&pdev, &vec2, 1u);
    assert_null(gic_get_handler(160u, NULL));
    assert_false(vec2.registered);
    assert_null(vec2.handler);
    assert_null(vec2.ctx);
    assert_eq(0u, msi_g_mip_regs[0x20u / 4u]);
    assert_eq(0u, msi_g_rc_regs[0x40d4u / 4u]);
}

static void test_msix_table_mapping(void)
{
    const struct pci_msi_domain_ops *mip_ops = bcm2712_mip_msi_domain_ops();
    const struct pci_msi_domain_ops *v2m_ops = gicv2m_msi_domain_ops();

    msi_reset_env();
    struct pci_device pdev;
    init_mock_pdev(&pdev);

    /* Both SPI backends share the same no-op MSI-X table unmap */
    assert_true(mip_ops->unmap_msix_table == v2m_ops->unmap_msix_table);

    uint64_t table_base = msi_g_plat.endpoint.bar0_cpu + msi_g_plat.bar0.table_offset;
    uint64_t table_span = (uint64_t)msi_g_plat.table_span;
    void *sentinel = (void *)(uintptr_t)0xDEADBEEFULL;
    void *virt = sentinel;

    /* Last complete 16-byte entry of the pre-mapped RP1 window maps
     * directly through table_va without entering the PCI mapper */
    uint64_t pa = table_base + table_span - 16ULL;
    assert_eq(0, mip_ops->map_msix_table(&pdev, pa, 16ULL, &virt));
    assert_true(virt == (void *)((uintptr_t)msi_g_plat.table_va + table_span - 16ULL));
    assert_eq(0, g_map_mmio_calls);

    /* The no-op unmap keeps the window intact: same range maps again with
     * the identical address */
    mip_ops->unmap_msix_table(&pdev, virt, 16ULL);
    virt = sentinel;
    assert_eq(0, mip_ops->map_msix_table(&pdev, pa, 16ULL, &virt));
    assert_true(virt == (void *)((uintptr_t)msi_g_plat.table_va + table_span - 16ULL));
    assert_eq(0, g_map_mmio_calls);

    /* Crossing past the window end hands the request to the PCI mapper */
    g_map_mmio_calls = 0;
    g_map_mmio_ret = -ENOENT;
    virt = sentinel;
    assert_eq(-ENOENT, mip_ops->map_msix_table(&pdev, pa, 17ULL, &virt));
    assert_null(virt);
    assert_eq(1, g_map_mmio_calls);
    assert_true(g_map_mmio_last_pdev == &pdev);
    assert_eq(pa, g_map_mmio_last_phys);
    assert_eq(17ULL, g_map_mmio_last_len);

    /* A mapper success passes its output straight through */
    g_map_mmio_calls = 0;
    g_map_mmio_ret = 0;
    g_map_mmio_out = sentinel;
    virt = NULL;
    assert_eq(0, mip_ops->map_msix_table(&pdev, pa, 17ULL, &virt));
    assert_true(virt == sentinel);
    assert_eq(1, g_map_mmio_calls);
    g_map_mmio_ret = -ENOTSUP;
    g_map_mmio_out = NULL;

    /* Invalid parameters are rejected without touching the mapper */
    g_map_mmio_calls = 0;
    virt = sentinel;
    assert_eq(-EINVAL, mip_ops->map_msix_table(&pdev, pa, 0ULL, &virt));
    assert_eq(-EINVAL, mip_ops->map_msix_table(&pdev, pa, 16ULL, NULL));
    assert_eq(-EINVAL, mip_ops->map_msix_table(NULL, pa, 16ULL, &virt));
    assert_eq(0, g_map_mmio_calls);

    /* GICv2m without an active frame: cleared output and -ENOTSUP, mapper
     * untouched (the supported-path mapping cases live in the ECAM suite) */
    virt = sentinel;
    assert_eq(-ENOTSUP, v2m_ops->map_msix_table(&pdev, pa, 16ULL, &virt));
    assert_null(virt);
    assert_eq(0, g_map_mmio_calls);
}

static void test_coexistence_with_legacy_rp1_irq_and_window_borrow(void)
{
    msi_reset_env();
    setup_pci_msix_and_msi_caps(true, 2u);

    /* Pre-configure BAR4 window (as if firmware or rp1_irq already claimed it) */
    msi_g_rc_regs[0x40d4u / 4u] = 0xfffff000u | 0x1cu;
    msi_g_rc_regs[0x40d8u / 4u] = 0x000000ffu;
    msi_g_rc_regs[0x410cu / 4u] = 0x00130000u | 1u;
    msi_g_rc_regs[0x4110u / 4u] = 0x00000010u;

    /* Legacy rp1_irq reserves slot 0 */
    struct bcm2712_mip_route legacy_route;
    assert_eq(0, bcm2712_mip_reserve(&msi_g_plat, legacy_dummy_handler, 7u, &legacy_route));
    assert_eq(0u, legacy_route.hw_slot);
    assert_eq(160u, legacy_route.intid);

    msi_g_rc_write_count = 0;

    /* PCI MSI-X domain must skip slot 0 and borrow BAR4 with zero RC writes */
    struct pci_device pdev;
    init_mock_pdev(&pdev);
    assert_eq(2, pci_alloc_irq_vectors(&pdev, 2u, 2u, PCI_IRQ_FLAG_MSIX));
    assert_eq(0u, msi_g_rc_write_count);
    assert_eq(161u, get_vec_irq(&pdev, 0u));
    assert_eq(162u, get_vec_irq(&pdev, 1u));
    assert_eq(1u, pdev.msi.vectors[0].msg.data);
    assert_eq(2u, pdev.msi.vectors[1].msg.data);

    /* Freeing PCI vectors must NOT touch borrowed BAR4 or legacy slot 0 */
    pci_free_irq_vectors(&pdev);
    assert_eq(0u, msi_g_rc_write_count);
    assert_eq(0xfffff000u | 0x1cu, msi_g_rc_regs[0x40d4u / 4u]);
    assert_true(gic_get_handler(160u, NULL) != NULL);

    assert_eq(0, bcm2712_mip_release(&legacy_route, true));
}

static void test_multi_vector_msi_pow2_alignment_and_32bit_rejection(void)
{
    msi_reset_env();
    /* Occupy slot 0 so 4-vector MSI must align to hw_slot = 4 */
    struct bcm2712_mip_route r0;
    assert_eq(0, bcm2712_mip_reserve(&msi_g_plat, legacy_dummy_handler, 1u, &r0));
    assert_eq(0u, r0.hw_slot);

    /* 64-bit MSI with MMC=2 (4 vectors) */
    setup_pci_msix_and_msi_caps(true, 2u);
    struct pci_device pdev;
    init_mock_pdev(&pdev);

    assert_eq(4, pci_alloc_irq_vectors(&pdev, 4u, 4u, PCI_IRQ_FLAG_MSI));
    assert_eq((int)PCI_IRQ_MODE_MSI, (int)pdev.msi.mode);
    assert_eq(4u, pdev.msi.vectors[0].msg.data);
    assert_eq(5u, pdev.msi.vectors[1].msg.data);
    assert_eq(6u, pdev.msi.vectors[2].msg.data);
    assert_eq(7u, pdev.msi.vectors[3].msg.data);
    assert_eq(164u, get_vec_irq(&pdev, 0u));
    assert_eq(167u, get_vec_irq(&pdev, 3u));
    assert_eq(UINT64_C(0xfffffff000), pdev.msi.vectors[0].msg.address);
    pci_free_irq_vectors(&pdev);

    /* 32-bit-only MSI must reject 64-bit MIP address and roll back cleanly */
    setup_pci_msix_and_msi_caps(false, 0u);
    init_mock_pdev(&pdev);
    int rc = pci_alloc_irq_vectors(&pdev, 1u, 1u, PCI_IRQ_FLAG_MSI);
    assert_true(rc < 0);
    /* RC BAR4 restored after rollback */
    assert_eq(0u, msi_g_rc_regs[0x40d4u / 4u]);

    assert_eq(0, bcm2712_mip_release(&r0, true));
}

static void test_rollback_on_mip_write_failure_and_enospc(void)
{
    msi_reset_env();
    setup_pci_msix_and_msi_caps(true, 2u);

    /* Inject MIP CFGL write drop on hw_slot 1 during 2-vector alloc */
    msi_g_drop_mip_cfg_write = true;
    g_drop_mip_cfg_slot = 1u;

    struct pci_device pdev;
    init_mock_pdev(&pdev);
    assert_eq(-EIO, pci_alloc_irq_vectors(&pdev, 2u, 2u, PCI_IRQ_FLAG_MSIX));

    /* Slot 0 rolled back and RC BAR4 window restored */
    assert_eq(0u, msi_g_mip_regs[0x20u / 4u]);
    assert_eq(0u, msi_g_rc_regs[0x40d4u / 4u]);

    /* Exhaustion check when desc.count < requested */
    msi_g_drop_mip_cfg_write = false;
    msi_g_plat.desc.count = 2u;
    assert_eq(-ENOSPC, pci_alloc_irq_vectors(&pdev, 4u, 4u, PCI_IRQ_FLAG_MSIX));
}

/* ==================== RP1 IRQ ==================== */

/* ── Mock hardware & stubs ────────────────────────────────────────────── */
static uint32_t irq_g_rc_regs[0x10000 / 4];
static uint32_t irq_g_mip_regs[0x1000 / 4];
static uint32_t g_apb_regs[0x1000 / 4];
static uint32_t irq_g_msix_table[64 * 4];
static uint32_t g_msix_pba[4];
static uint32_t irq_g_gicd[0x400];
static uint32_t irq_g_gicc[0x20];
static struct gic_dev irq_g_gic_dev;
static struct aarch64_rp1_irq_platform irq_g_plat;

static uint64_t g_now_ticks;
static uint64_t g_freq_hz = 54000000ULL;
static uint64_t g_ticks_per_poll = 1000ULL;

static bool g_deliver_test_msi = true;
static bool g_late_pba_after_timeout;
static bool g_drop_gic_disable;
static bool g_drop_mip_mask;
static bool g_drop_rp1_mask;
static bool g_drop_table_write;
static bool g_drop_final_enable_rb;
static bool g_drop_win_claim;
static unsigned g_unsafe_calls;
static jmp_buf g_unsafe_jmp;
static bool g_catch_unsafe;

static unsigned g_usb_apb_writes;
static unsigned g_pba_writes;
static unsigned g_msgctl_writes;
static unsigned g_mask_rb_before_enable;
static unsigned g_cb25_calls;
static unsigned g_cb31_calls;
static unsigned g_order_seq[16];
static unsigned g_order_len;

void device_fail_unsafe(struct device *dev, const char *reason)
{
    (void)dev; (void)reason;
    g_unsafe_calls++;
    if (g_catch_unsafe)
        longjmp(g_unsafe_jmp, 1);
    while (1) {}
}

uint64_t rp1_irq_test_now(void)
{
    g_now_ticks += g_ticks_per_poll;
    return g_now_ticks;
}

uint64_t rp1_irq_test_freq(void)
{
    return g_freq_hz;
}

static struct gic_dev *irq_gic_dev_current(void) { return &irq_g_gic_dev; }
static uint8_t irq_gic_target_bit_get(uint32_t cpu) { return cpu == 0 ? 0x01u : 0u; }
const struct aarch64_rp1_irq_platform *aarch64_rp1_irq_platform_get(void) { return &irq_g_plat; }

static int irq_aarch64_rp1_mmio_read32(const struct aarch64_rp1_irq_platform *p,
                            enum aarch64_rp1_mmio_space space,
                            uint32_t off, uint32_t *value)
{
    if (!p || !p->valid || !value || (off & 3u) != 0u)
        return -EINVAL;
    switch (space) {
    case RP1_MMIO_RC:
        *value = irq_g_rc_regs[off / 4u];
        return 0;
    case RP1_MMIO_MIP:
        *value = irq_g_mip_regs[off / 4u];
        return 0;
    case RP1_MMIO_APB:
        if (g_drop_final_enable_rb && off == 0x08u + 4u * 25u) {
            *value = 0u;
            return 0;
        }
        *value = g_apb_regs[off / 4u];
        return 0;
    case RP1_MMIO_TABLE:
        *value = irq_g_msix_table[off / 4u];
        return 0;
    case RP1_MMIO_PBA:
        if (g_late_pba_after_timeout && off == 0u)
            *value = (1u << 25);
        else
            *value = g_msix_pba[off / 4u];
        return 0;
    default:
        return -EINVAL;
    }
}

static int irq_aarch64_rp1_mmio_write32(const struct aarch64_rp1_irq_platform *p,
                             enum aarch64_rp1_mmio_space space,
                             uint32_t off, uint32_t value)
{
    if (!p || !p->valid || (off & 3u) != 0u)
        return -EINVAL;
    switch (space) {
    case RP1_MMIO_RC:
        if (g_drop_win_claim && off == 0x40d4u)
            return 0;
        irq_g_rc_regs[off / 4u] = value;
        return 0;
    case RP1_MMIO_MIP:
        if (g_drop_mip_mask && (off == 0x40u || off == 0x50u))
            return 0;
        irq_g_mip_regs[off / 4u] = value;
        return 0;
    case RP1_MMIO_APB: {
        uint32_t base_off = off;
        bool is_set = false, is_clr = false;
        if (off >= 0x800u && off < 0xc00u) { base_off = off - 0x800u; is_set = true; }
        else if (off >= 0xc00u) { base_off = off - 0xc00u; is_clr = true; }
        if (base_off == 0x08u + 4u * 30u || base_off == 0x08u + 4u * 31u)
            g_usb_apb_writes++;
        if (g_drop_rp1_mask && is_clr && (value & 1u))
            return 0;
        if (is_set) {
            g_apb_regs[base_off / 4u] |= (value & ~4u);
            if ((value & 2u) && g_deliver_test_msi) {
                /* Simulate RP1 MSI-X delivery to GIC via table entry */
                uint32_t src = (base_off - 0x08u) / 4u;
                uint32_t slot = irq_g_msix_table[src * 4u + 2u];
                uint32_t intid = 32u + irq_g_plat.desc.base_spi + slot;
                irq_g_gicd[(0x200u + (intid / 32u) * 4u) / 4u] |= (1u << (intid % 32u));
            }
            if ((value & 4u) && g_order_len < 16u)
                g_order_seq[g_order_len++] = 2u; /* IACK */
        } else if (is_clr) {
            g_apb_regs[base_off / 4u] &= ~value;
        } else {
            g_apb_regs[base_off / 4u] = value;
        }
        return 0;
    }
    case RP1_MMIO_TABLE:
        if (g_drop_table_write)
            return 0;
        if (g_drop_rp1_mask && (off % 16u) == 12u && (value & 1u))
            return 0;
        irq_g_msix_table[off / 4u] = value;
        if ((off % 16u) == 12u && (value & 1u) && (irq_g_rc_regs[0x8052u / 4u] & 0x8000u) == 0u)
            g_mask_rb_before_enable++;
        return 0;
    case RP1_MMIO_PBA:
        g_pba_writes++;
        return -EACCES;
    default:
        return -EINVAL;
    }
}

int aarch64_rp1_cfg_read16(const struct aarch64_rp1_irq_platform *p, uint16_t off, uint16_t *value)
{
    (void)p;
    uint32_t dw = irq_g_rc_regs[(0x8000u + (off & ~3u)) / 4u];
    *value = (uint16_t)((off & 2u) ? (dw >> 16) : (dw & 0xffffu));
    return 0;
}

int aarch64_rp1_cfg_write16(const struct aarch64_rp1_irq_platform *p, uint16_t off, uint16_t value)
{
    (void)p;
    if (off == 0x52u)
        g_msgctl_writes++;
    uint32_t idx = (0x8000u + (off & ~3u)) / 4u;
    if (off & 2u)
        irq_g_rc_regs[idx] = (irq_g_rc_regs[idx] & 0x0000ffffu) | ((uint32_t)value << 16);
    else
        irq_g_rc_regs[idx] = (irq_g_rc_regs[idx] & 0xffff0000u) | value;
    return 0;
}

int aarch64_rp1_irq_flush(const struct aarch64_rp1_irq_platform *p, uint32_t source)
{
    (void)p; (void)source;
    if (g_order_len < 16u)
        g_order_seq[g_order_len++] = 3u; /* FLUSH */
    return 0;
}

static void irq_gic_host_mmio_write(volatile uint32_t *address, uint32_t value)
{
    if (address == &irq_g_gicc[0x010u / 4u]) {
        if (g_order_len < 16u)
            g_order_seq[g_order_len++] = 4u; /* EOI */
    }
    if (address >= &irq_g_gicd[0x100u / 4u] && address < &irq_g_gicd[0x180u / 4u]) {
        *address |= value;
        return;
    }
    if (address >= &irq_g_gicd[0x180u / 4u] && address < &irq_g_gicd[0x200u / 4u]) {
        if (g_drop_gic_disable)
            return;
        uint32_t idx = (uint32_t)(address - &irq_g_gicd[0x180u / 4u]);
        irq_g_gicd[(0x100u / 4u) + idx] &= ~value;
        return;
    }
    if (address >= &irq_g_gicd[0x200u / 4u] && address < &irq_g_gicd[0x280u / 4u]) {
        *address |= value;
        return;
    }
    if (address >= &irq_g_gicd[0x280u / 4u] && address < &irq_g_gicd[0x300u / 4u]) {
        uint32_t idx = (uint32_t)(address - &irq_g_gicd[0x280u / 4u]);
        irq_g_gicd[(0x200u / 4u) + idx] &= ~value;
        return;
    }
    *address = value;
}

static uint32_t irq_gic_host_mmio_read(volatile uint32_t *address) { return *address; }

static void cb_uart25(void *arg)
{
    (void)arg;
    g_cb25_calls++;
    if (g_order_len < 16u)
        g_order_seq[g_order_len++] = 1u; /* CALLBACK */
}

static void cb_usb31(void *arg)
{
    (void)arg;
    g_cb31_calls++;
    if (g_order_len < 16u)
        g_order_seq[g_order_len++] = 1u; /* CALLBACK */
}

static void irq_reset_env(void)
{
    memset(irq_g_rc_regs, 0, sizeof(irq_g_rc_regs));
    memset(irq_g_mip_regs, 0, sizeof(irq_g_mip_regs));
    memset(g_apb_regs, 0, sizeof(g_apb_regs));
    memset(irq_g_msix_table, 0, sizeof(irq_g_msix_table));
    memset(g_msix_pba, 0, sizeof(g_msix_pba));
    memset(irq_g_gicd, 0, sizeof(irq_g_gicd));
    memset(irq_g_gicc, 0, sizeof(irq_g_gicc));
    memset(&irq_g_plat, 0, sizeof(irq_g_plat));

    g_now_ticks = 0;
    g_deliver_test_msi = true;
    g_late_pba_after_timeout = false;
    g_drop_gic_disable = false;
    g_drop_mip_mask = false;
    g_drop_rp1_mask = false;
    g_drop_table_write = false;
    g_drop_final_enable_rb = false;
    g_drop_win_claim = false;
    g_unsafe_calls = 0;
    g_catch_unsafe = false;
    g_usb_apb_writes = 0;
    g_pba_writes = 0;
    g_msgctl_writes = 0;
    g_mask_rb_before_enable = 0;
    g_cb25_calls = 0;
    g_cb31_calls = 0;
    g_order_len = 0;

    irq_g_gicd[0x008u / 4u] = 0x0200043bu;
    irq_g_gicd[0x004u / 4u] = 7u; /* 256 INTIDs */
    assert_eq(0, gic_dev_init(&irq_g_gic_dev, irq_g_gicd, irq_g_gicc));
    for (uint32_t i = 0; i < 1020u; i++)
        (void)gic_unregister_handler(i);

    irq_g_plat.valid = true;
    irq_g_plat.desc.valid = true;
    irq_g_plat.desc.mip_cpu_pa = UINT64_C(0x1000130000);
    irq_g_plat.desc.mip_span = 0xc0u;
    irq_g_plat.desc.msi_pci_addr = UINT64_C(0xfffffff000);
    irq_g_plat.desc.base_spi = 128u;
    irq_g_plat.desc.count = 64u;
    irq_g_plat.desc.offset = 0u;
    irq_g_plat.bar0.entries = 61u;
    irq_g_plat.bar0.msix_cap = 0x50u;
    irq_g_plat.rc_va = (volatile uint8_t *)irq_g_rc_regs;
    irq_g_plat.mip_va = (volatile uint8_t *)irq_g_mip_regs;
    irq_g_plat.apb_va = (volatile uint8_t *)g_apb_regs;
    irq_g_plat.table_va = (volatile uint8_t *)irq_g_msix_table;
    irq_g_plat.pba_va = (volatile uint8_t *)g_msix_pba;
    irq_g_plat.rc_span = 0x10000u;
    irq_g_plat.mip_span = 0x1000u;
    irq_g_plat.apb_span = 0x1000u;
    irq_g_plat.table_span = 61u * 16u;
    irq_g_plat.pba_span = 8u;

    /* WoR state: MSI-X Enable=0, USBHOST APB already enabled */
    irq_g_rc_regs[0x8050u / 4u] = (60u << 16) | 0x0011u;
    g_apb_regs[(0x08u + 4u * 30u) / 4u] = 1u;
    g_apb_regs[(0x08u + 4u * 31u) / 4u] = 0u;

    extern void rp1_irq_test_reset(void);
    rp1_irq_test_reset();
}

static void dispatch_intid(uint32_t intid)
{
    irq_g_gicc[0x00Cu / 4u] = intid;
    gic_dev_dispatch(&irq_g_gic_dev, NULL);
}

static void test_two_sources_and_dispatch_order(void)
{
    struct rp1_irq *irq25 = NULL, *irq31 = NULL, *dup = NULL;

    irq_reset_env();

    /* Invalid sources / trigger types */
    assert_true(rp1_irq_prepare(61u, RP1_IRQ_LEVEL_HIGH, cb_uart25, NULL, &dup) < 0);
    assert_true(rp1_irq_prepare(25u, RP1_IRQ_EDGE_RISING, cb_uart25, NULL, &dup) < 0);
    assert_true(rp1_irq_prepare(31u, RP1_IRQ_LEVEL_HIGH, cb_usb31, NULL, &dup) < 0);

    /* Source 25 (level-high) */
    assert_eq(0, rp1_irq_prepare(25u, RP1_IRQ_LEVEL_HIGH, cb_uart25, NULL, &irq25));
    assert_true(g_mask_rb_before_enable >= 61u);
    assert_eq(0u, g_usb_apb_writes);
    assert_eq(0u, g_pba_writes);
    assert_eq(0u, g_cb25_calls); /* callback NOT called during probe */

    /* Prepare-state trampoline must ignore callback */
    dispatch_intid(rp1_irq_intid(irq25));
    assert_eq(0u, g_cb25_calls);

    assert_eq(0, rp1_irq_commit(irq25));
    /* Duplicate source 25 rejected */
    assert_true(rp1_irq_prepare(25u, RP1_IRQ_LEVEL_HIGH, cb_uart25, NULL, &dup) < 0);

    /* Source 31 (edge-rising) */
    assert_eq(0, rp1_irq_prepare(31u, RP1_IRQ_EDGE_RISING, cb_usb31, NULL, &irq31));
    assert_eq(0, rp1_irq_commit(irq31));
    assert_true(rp1_irq_intid(irq25) != rp1_irq_intid(irq31));

    /* Level dispatch order: callback(1), IACK(2), flush(3), EOI(4) */
    g_order_len = 0;
    dispatch_intid(rp1_irq_intid(irq25));
    assert_eq(1u, g_cb25_calls);
    assert_eq(4u, g_order_len);
    assert_eq(1u, g_order_seq[0]);
    assert_eq(2u, g_order_seq[1]);
    assert_eq(3u, g_order_seq[2]);
    assert_eq(4u, g_order_seq[3]);

    /* Edge dispatch order: callback(1), flush(3), EOI(4) — no IACK */
    g_order_len = 0;
    dispatch_intid(rp1_irq_intid(irq31));
    assert_eq(1u, g_cb31_calls);
    assert_eq(3u, g_order_len);
    assert_eq(1u, g_order_seq[0]);
    assert_eq(3u, g_order_seq[1]);
    assert_eq(4u, g_order_seq[2]);
}

static void test_firmware_owner_and_rollbacks(void)
{
    struct rp1_irq *irq25 = NULL, *irq26 = NULL;

    /* 1. Firmware Enable=1 rejected without touching global control */
    irq_reset_env();
    irq_g_rc_regs[0x8050u / 4u] |= (0x8000u << 16);
    assert_true(rp1_irq_prepare(25u, RP1_IRQ_LEVEL_HIGH, cb_uart25, NULL, &irq25) < 0);
    assert_eq(0u, g_msgctl_writes);

    /* 2. Clean abort restores everything */
    irq_reset_env();
    assert_eq(0, rp1_irq_prepare(25u, RP1_IRQ_LEVEL_HIGH, cb_uart25, NULL, &irq25));
    assert_eq(0, rp1_irq_abort(irq25, true));
    assert_eq(0u, (irq_g_rc_regs[0x8050u / 4u] >> 16) & 0x8000u);

    /* 3. Timeout with late PBA quarantines second source while first keeps delivering */
    irq_reset_env();
    assert_eq(0, rp1_irq_prepare(25u, RP1_IRQ_LEVEL_HIGH, cb_uart25, NULL, &irq25));
    assert_eq(0, rp1_irq_commit(irq25));
    g_deliver_test_msi = false;
    g_late_pba_after_timeout = true;
    assert_true(rp1_irq_prepare(26u, RP1_IRQ_LEVEL_HIGH, cb_uart25, NULL, &irq26) < 0);
    /* First source still delivers */
    dispatch_intid(rp1_irq_intid(irq25));
    assert_eq(1u, g_cb25_calls);

    /* 4. Unverified device mask forces quarantine even on abort */
    irq_reset_env();
    assert_eq(0, rp1_irq_prepare(25u, RP1_IRQ_LEVEL_HIGH, cb_uart25, NULL, &irq25));
    uint32_t intid25 = rp1_irq_intid(irq25);
    assert_eq(-EIO, rp1_irq_abort(irq25, false));
    dispatch_intid(intid25);
    assert_eq(0u, g_cb25_calls);

    /* 5. GIC disable fails, MIP mask verified -> quarantine allows poll (no unsafe) */
    irq_reset_env();
    g_drop_gic_disable = true;
    assert_eq(0, rp1_irq_prepare(25u, RP1_IRQ_LEVEL_HIGH, cb_uart25, NULL, &irq25));
    assert_eq(-EIO, rp1_irq_abort(irq25, false));
    assert_eq(0u, g_unsafe_calls);

    /* 6. All 3 barriers fail -> device_fail_unsafe */
    irq_reset_env();
    assert_eq(0, rp1_irq_prepare(25u, RP1_IRQ_LEVEL_HIGH, cb_uart25, NULL, &irq25));
    g_drop_gic_disable = true;
    g_drop_mip_mask = true;
    g_drop_rp1_mask = true;
    g_catch_unsafe = true;
    if (setjmp(g_unsafe_jmp) == 0) {
        (void)rp1_irq_abort(irq25, false);
        assert_true(false);
    }
    assert_eq(1u, g_unsafe_calls);

    /* 7. Fault coverage: window claim fail, table write fail, final enable readback fail */
    irq_reset_env();
    g_drop_win_claim = true;
    assert_true(rp1_irq_prepare(25u, RP1_IRQ_LEVEL_HIGH, cb_uart25, NULL, &irq25) < 0);

    irq_reset_env();
    g_drop_table_write = true;
    assert_true(rp1_irq_prepare(25u, RP1_IRQ_LEVEL_HIGH, cb_uart25, NULL, &irq25) < 0);

    irq_reset_env();
    g_drop_final_enable_rb = true;
    assert_true(rp1_irq_prepare(25u, RP1_IRQ_LEVEL_HIGH, cb_uart25, NULL, &irq25) < 0);

    /* 8. Table restore failure during abort keeps MIP slot quarantined */
    irq_reset_env();
    assert_eq(0, rp1_irq_prepare(25u, RP1_IRQ_LEVEL_HIGH, cb_uart25, NULL, &irq25));
    uint32_t intid_q = rp1_irq_intid(irq25);
    g_drop_table_write = true;
    assert_eq(-EIO, rp1_irq_abort(irq25, true));
    assert_true(gic_get_handler(intid_q, NULL) != NULL);
}


static unsigned g_cb6_calls;

static void cb_eth6(void *arg)
{
    (void)arg;
    g_cb6_calls++;
    if (g_order_len < 16u)
        g_order_seq[g_order_len++] = 1u;
}

static void test_release_and_coexistence(void)
{
    struct rp1_irq *irq6 = NULL, *irq31 = NULL, *irq6_reused = NULL;

    /* 1. Invalid release arguments rejected */
    irq_reset_env();
    g_cb6_calls = 0;
    assert_eq(-EINVAL, rp1_irq_release(NULL, true));
    assert_eq(0, rp1_irq_prepare(6u, RP1_IRQ_LEVEL_HIGH, cb_eth6, NULL, &irq6));
    /* Cannot release an uncommitted (PREPARING) slot */
    assert_eq(-EINVAL, rp1_irq_release(irq6, true));
    assert_eq(0, rp1_irq_commit(irq6));

    /* 2. Normal prepare -> commit -> release(true) recycles slot for reuse */
    uint32_t intid6 = rp1_irq_intid(irq6);
    assert_eq(0, rp1_irq_release(irq6, true));
    assert_true(gic_get_handler(intid6, NULL) == NULL);
    /* Double release rejected */
    assert_eq(-EINVAL, rp1_irq_release(irq6, true));
    /* Same source can be prepared and committed again */
    assert_eq(0, rp1_irq_prepare(6u, RP1_IRQ_LEVEL_HIGH, cb_eth6, NULL, &irq6_reused));
    assert_eq(0, rp1_irq_commit(irq6_reused));
    dispatch_intid(rp1_irq_intid(irq6_reused));
    assert_eq(1u, g_cb6_calls);

    /* 3. release(false) forces quarantine and returns -EIO */
    irq_reset_env();
    g_cb6_calls = 0;
    assert_eq(0, rp1_irq_prepare(6u, RP1_IRQ_LEVEL_HIGH, cb_eth6, NULL, &irq6));
    assert_eq(0, rp1_irq_commit(irq6));
    intid6 = rp1_irq_intid(irq6);
    assert_eq(-EIO, rp1_irq_release(irq6, false));
    /* Quarantined slot cannot be reused and callback is blocked */
    assert_eq(-EBUSY, rp1_irq_prepare(6u, RP1_IRQ_LEVEL_HIGH, cb_eth6, NULL, &irq6_reused));
    dispatch_intid(intid6);
    assert_eq(0u, g_cb6_calls);

    /* 4. Lingering GIC active=1 during release(true) forces quarantine (-EIO) */
    irq_reset_env();
    g_cb6_calls = 0;
    assert_eq(0, rp1_irq_prepare(6u, RP1_IRQ_LEVEL_HIGH, cb_eth6, NULL, &irq6));
    assert_eq(0, rp1_irq_commit(irq6));
    intid6 = rp1_irq_intid(irq6);
    irq_g_gicd[(0x300u + (intid6 / 32u) * 4u) / 4u] |= (1u << (intid6 % 32u));
    assert_eq(-EIO, rp1_irq_release(irq6, true));
    assert_eq(-EBUSY, rp1_irq_prepare(6u, RP1_IRQ_LEVEL_HIGH, cb_eth6, NULL, &irq6_reused));

    /* 5. Lingering GIC pending=1 during release(true) forces quarantine (-EIO) */
    irq_reset_env();
    g_cb6_calls = 0;
    assert_eq(0, rp1_irq_prepare(6u, RP1_IRQ_LEVEL_HIGH, cb_eth6, NULL, &irq6));
    assert_eq(0, rp1_irq_commit(irq6));
    intid6 = rp1_irq_intid(irq6);
    irq_g_gicd[(0x200u + (intid6 / 32u) * 4u) / 4u] |= (1u << (intid6 % 32u));
    assert_eq(-EIO, rp1_irq_release(irq6, true));
    assert_eq(-EBUSY, rp1_irq_prepare(6u, RP1_IRQ_LEVEL_HIGH, cb_eth6, NULL, &irq6_reused));

    /* 6. Dual-slot coexistence (xHCI source 31 + eth source 6):
     * releasing eth keeps xHCI COMMITTED, MSI-X Enable=1, and xHCI dispatch intact */
    irq_reset_env();
    g_cb6_calls = 0;
    assert_eq(0, rp1_irq_prepare(31u, RP1_IRQ_EDGE_RISING, cb_usb31, NULL, &irq31));
    assert_eq(0, rp1_irq_commit(irq31));
    assert_eq(0, rp1_irq_prepare(6u, RP1_IRQ_LEVEL_HIGH, cb_eth6, NULL, &irq6));
    assert_eq(0, rp1_irq_commit(irq6));
    uint32_t intid31 = rp1_irq_intid(irq31);

    assert_eq(0, rp1_irq_release(irq6, true));
    /* Global MSI-X Enable bit must stay 1 */
    assert_true(((irq_g_rc_regs[0x8050u / 4u] >> 16) & 0x8000u) != 0u);
    /* xHCI slot still dispatches */
    dispatch_intid(intid31);
    assert_eq(1u, g_cb31_calls);

    /* Re-prepare eth and abort while xHCI is committed; xHCI remains intact */
    assert_eq(0, rp1_irq_prepare(6u, RP1_IRQ_LEVEL_HIGH, cb_eth6, NULL, &irq6));
    assert_eq(0, rp1_irq_abort(irq6, true));
    assert_true(((irq_g_rc_regs[0x8050u / 4u] >> 16) & 0x8000u) != 0u);
    dispatch_intid(intid31);
    assert_eq(2u, g_cb31_calls);
}

/* ── Mode-dispatched shared mock surface ─────────────────────────── */

struct gic_dev *gic_dev_current(void)
{
    if (g_rp1_mode == RP1_MODE_MIP) return mip_gic_dev_current();
    if (g_rp1_mode == RP1_MODE_MSI) return msi_gic_dev_current();
    return irq_gic_dev_current();
}

uint8_t gic_target_bit_get(uint32_t cpu)
{
    if (g_rp1_mode == RP1_MODE_MIP) return mip_gic_target_bit_get(cpu);
    if (g_rp1_mode == RP1_MODE_MSI) return msi_gic_target_bit_get(cpu);
    return irq_gic_target_bit_get(cpu);
}

int aarch64_rp1_mmio_read32(const struct aarch64_rp1_irq_platform *p,
                            enum aarch64_rp1_mmio_space space,
                            uint32_t off, uint32_t *value)
{
    if (g_rp1_mode == RP1_MODE_MIP) return mip_aarch64_rp1_mmio_read32(p, space, off, value);
    if (g_rp1_mode == RP1_MODE_MSI) return msi_aarch64_rp1_mmio_read32(p, space, off, value);
    return irq_aarch64_rp1_mmio_read32(p, space, off, value);
}

int aarch64_rp1_mmio_write32(const struct aarch64_rp1_irq_platform *p,
                             enum aarch64_rp1_mmio_space space,
                             uint32_t off, uint32_t value)
{
    if (g_rp1_mode == RP1_MODE_MIP) return mip_aarch64_rp1_mmio_write32(p, space, off, value);
    if (g_rp1_mode == RP1_MODE_MSI) return msi_aarch64_rp1_mmio_write32(p, space, off, value);
    return irq_aarch64_rp1_mmio_write32(p, space, off, value);
}

void gic_host_mmio_write(volatile uint32_t *address, uint32_t value)
{
    if (g_rp1_mode == RP1_MODE_MIP) { mip_gic_host_mmio_write(address, value); return; }
    if (g_rp1_mode == RP1_MODE_MSI) { msi_gic_host_mmio_write(address, value); return; }
    irq_gic_host_mmio_write(address, value);
}

uint32_t gic_host_mmio_read(volatile uint32_t *address)
{
    if (g_rp1_mode == RP1_MODE_MIP) return mip_gic_host_mmio_read(address);
    if (g_rp1_mode == RP1_MODE_MSI) return msi_gic_host_mmio_read(address);
    return irq_gic_host_mmio_read(address);
}

extern void aarch64_rp1_pcie_reset_for_test(void);
extern void rp1_irq_test_reset(void);

static void reset_all_rp1_subsystems(void)
{
    aarch64_rp1_pcie_reset_for_test();
    bcm2712_mip_reset_for_test();
    bcm2712_mip_msi_reset_for_test();
    gicv2m_msi_reset_for_test();
    rp1_irq_test_reset();
}

static void setup_mip(void) { g_rp1_mode = RP1_MODE_MIP; reset_all_rp1_subsystems(); }
static void setup_msi(void) { g_rp1_mode = RP1_MODE_MSI; reset_all_rp1_subsystems(); }
static void setup_irq(void) { g_rp1_mode = RP1_MODE_IRQ; reset_all_rp1_subsystems(); }

HOST_CASE(HOSTTEST_SUITE_ID, test_inbound_window_borrow_program_and_conflicts, setup_mip, test_inbound_window_borrow_program_and_conflicts, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_mip_slots_and_gic_spi_state, setup_mip, test_mip_slots_and_gic_spi_state, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_supported_and_domain_selection, setup_msi, test_supported_and_domain_selection, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_msix_e2e_lifecycle_and_dispatch, setup_msi, test_msix_e2e_lifecycle_and_dispatch, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_spi_bind_errors_and_unbind_ownership, setup_msi, test_spi_bind_errors_and_unbind_ownership, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_msix_table_mapping, setup_msi, test_msix_table_mapping, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_coexistence_with_legacy_rp1_irq_and_window_borrow, setup_msi, test_coexistence_with_legacy_rp1_irq_and_window_borrow, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_multi_vector_msi_pow2_alignment_and_32bit_rejection, setup_msi, test_multi_vector_msi_pow2_alignment_and_32bit_rejection, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_rollback_on_mip_write_failure_and_enospc, setup_msi, test_rollback_on_mip_write_failure_and_enospc, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_two_sources_and_dispatch_order, setup_irq, test_two_sources_and_dispatch_order, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_firmware_owner_and_rollbacks, setup_irq, test_firmware_owner_and_rollbacks, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_release_and_coexistence, setup_irq, test_release_and_coexistence, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
