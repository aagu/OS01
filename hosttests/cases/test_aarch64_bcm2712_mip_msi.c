/* @os01-test
 * id: test_aarch64_bcm2712_mip_msi
 * layer: host
 * subsystem: intr
 * timing: strict
 * tier: pr
 * link: rp1-mip-msi
 * scenarios: [intr.aarch64.bcm2712_mip_msi]
 */
#include "test_framework.h"
#include <arch/pci_msi.h>
#include <arch/aarch64/pci_msi.h>
#include <arch/aarch64/bcm2712_mip.h>
#include <arch/aarch64/gic.h>
#include <arch/aarch64/gicv3_its.h>
#include <arch/aarch64/pcie.h>
#include <arch/aarch64/rp1_pcie.h>
#include <bus/pci/msi.h>
#include <bus/pci/pci.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* ── Mock hardware & stubs ────────────────────────────────────────────── */
static uint32_t g_rc_regs[0x10000 / 4];
static uint32_t g_mip_regs[0x1000 / 4];
static uint32_t g_msix_table[64 * 4];
static uint32_t g_gicd[0x400];
static uint32_t g_gicc[0x20];
static struct gic_dev g_gic_dev;
static struct aarch64_rp1_irq_platform g_plat;

static uint8_t g_bsp_target = 0x01u;
static bool g_v2m_enabled = false;
static bool g_drop_mip_cfg_write = false;
static uint32_t g_drop_mip_cfg_slot = 0xFFFFFFFFu;
static unsigned g_rc_write_count = 0;

/* Mock PCI config space (256 bytes) */
static uint32_t g_pci_cfg[64];

/* Callback observation */
static uint32_t g_cb_count = 0;
static uint32_t g_cb_last_irq = 0;
static void *g_cb_last_ctx = NULL;

int g_log_level = 3;
void _log_info_impl(const char *fmt, ...) { (void)fmt; }
void _log_warn_impl(const char *fmt, ...) { (void)fmt; }
void _log_err_impl(const char *fmt, ...) { (void)fmt; }

void *kmalloc(size_t size, int flags)
{
    (void)flags;
    return calloc(1, size ? size : 1);
}

struct gic_dev *gic_dev_current(void) { return &g_gic_dev; }
uint8_t gic_target_bit_get(uint32_t cpu) { return cpu == 0 ? g_bsp_target : 0u; }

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

int aarch64_rp1_mmio_read32(const struct aarch64_rp1_irq_platform *p,
                            enum aarch64_rp1_mmio_space space,
                            uint32_t off, uint32_t *value)
{
    if (!p || !p->valid || !value || (off & 3u) != 0u)
        return -EINVAL;
    if (space == RP1_MMIO_RC) {
        if (off >= sizeof(g_rc_regs))
            return -ERANGE;
        *value = g_rc_regs[off / 4u];
        return 0;
    }
    if (space == RP1_MMIO_MIP) {
        if (off >= sizeof(g_mip_regs))
            return -ERANGE;
        *value = g_mip_regs[off / 4u];
        return 0;
    }
    return -EINVAL;
}

int aarch64_rp1_mmio_write32(const struct aarch64_rp1_irq_platform *p,
                             enum aarch64_rp1_mmio_space space,
                             uint32_t off, uint32_t value)
{
    if (!p || !p->valid || (off & 3u) != 0u)
        return -EINVAL;
    if (space == RP1_MMIO_RC) {
        if (off >= sizeof(g_rc_regs))
            return -ERANGE;
        g_rc_write_count++;
        g_rc_regs[off / 4u] = value;
        return 0;
    }
    if (space == RP1_MMIO_MIP) {
        if (off >= sizeof(g_mip_regs))
            return -ERANGE;
        if (g_drop_mip_cfg_write && (off == 0x20u || off == 0x30u)) {
            if (g_drop_mip_cfg_slot == 0xFFFFFFFFu ||
                (off == 0x20u && g_drop_mip_cfg_slot < 32u &&
                 (value & (1u << g_drop_mip_cfg_slot)) != 0u)) {
                return 0;
            }
        }
        g_mip_regs[off / 4u] = value;
        return 0;
    }
    return -EINVAL;
}

void gic_host_mmio_write(volatile uint32_t *address, uint32_t value)
{
    if (address >= &g_gicd[0x100u / 4u] && address < &g_gicd[0x180u / 4u]) {
        *address |= value;
        return;
    }
    if (address >= &g_gicd[0x180u / 4u] && address < &g_gicd[0x200u / 4u]) {
        uint32_t idx = (uint32_t)(address - &g_gicd[0x180u / 4u]);
        g_gicd[(0x100u / 4u) + idx] &= ~value;
        return;
    }
    if (address >= &g_gicd[0x200u / 4u] && address < &g_gicd[0x280u / 4u]) {
        *address |= value;
        return;
    }
    if (address >= &g_gicd[0x280u / 4u] && address < &g_gicd[0x300u / 4u]) {
        uint32_t idx = (uint32_t)(address - &g_gicd[0x280u / 4u]);
        g_gicd[(0x200u / 4u) + idx] &= ~value;
        return;
    }
    *address = value;
}

uint32_t gic_host_mmio_read(volatile uint32_t *address)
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
    pdev->bars[0].address = g_plat.endpoint.bar0_cpu;
    pdev->bars[0].size = 0x4000ULL;
}

static uint32_t get_vec_irq(const struct pci_device *pdev, uint16_t idx)
{
    uint32_t irq = 0;
    assert_eq(0, pci_irq_vector_info(pdev, idx, &irq, NULL));
    return irq;
}

static void reset_env(void)
{
    memset(g_rc_regs, 0, sizeof(g_rc_regs));
    memset(g_mip_regs, 0, sizeof(g_mip_regs));
    memset(g_msix_table, 0, sizeof(g_msix_table));
    memset(g_gicd, 0, sizeof(g_gicd));
    memset(g_gicc, 0, sizeof(g_gicc));
    memset(&g_plat, 0, sizeof(g_plat));
    memset(g_pci_cfg, 0, sizeof(g_pci_cfg));

    g_bsp_target = 0x01u;
    g_v2m_enabled = false;
    g_test_its_enabled = false;
    g_map_mmio_ret = -ENOTSUP;
    g_map_mmio_out = NULL;
    g_map_mmio_calls = 0;
    g_map_mmio_last_pdev = NULL;
    g_map_mmio_last_phys = 0;
    g_map_mmio_last_len = 0;
    g_drop_mip_cfg_write = false;
    g_drop_mip_cfg_slot = 0xFFFFFFFFu;
    g_rc_write_count = 0;
    g_cb_count = 0;
    g_cb_last_irq = 0;
    g_cb_last_ctx = NULL;

    bcm2712_mip_reset_for_test();
    bcm2712_mip_msi_reset_for_test();
    gicv2m_msi_reset_for_test();

    /* GICv2 with 256 INTIDs (nr_lines = 8) */
    g_gicd[0x008u / 4u] = 0x0200043bu;
    g_gicd[0x004u / 4u] = 7u;
    assert_eq(0, gic_dev_init(&g_gic_dev, g_gicd, g_gicc));
    gicv2m_msi_set_gic_dev_for_test(&g_gic_dev);
    for (uint32_t i = 0; i < 1020u; i++)
        (void)gic_unregister_handler(i);

    g_plat.valid = true;
    g_plat.desc.valid = true;
    g_plat.desc.rc_reg_base = UINT64_C(0x1000120000);
    g_plat.desc.rc_reg_size = 0x9310u;
    g_plat.desc.mip_cpu_pa = UINT64_C(0x1000130000);
    g_plat.desc.mip_span = 0xc0u;
    g_plat.desc.msi_pci_addr = UINT64_C(0xfffffff000);
    g_plat.desc.base_spi = 128u;
    g_plat.desc.count = 64u;
    g_plat.desc.offset = 0u;
    g_plat.endpoint.bar0_cpu = UINT64_C(0x1f00000000);
    g_plat.bar0.table_offset = 0x0000u;
    g_plat.bar0.entries = 61u;
    g_plat.rc_va = (volatile uint8_t *)g_rc_regs;
    g_plat.mip_va = (volatile uint8_t *)g_mip_regs;
    g_plat.table_va = (volatile uint8_t *)g_msix_table;
    g_plat.rc_span = 0x10000u;
    g_plat.mip_span = 0x1000u;
    g_plat.table_span = sizeof(g_msix_table);

    /* Existing BAR2 DMA window [0..2 GiB) */
    g_rc_regs[0x4034u / 4u] = 16u;

    bcm2712_mip_msi_set_platform_for_test(&g_plat);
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
    reset_env();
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
    bcm2712_mip_msi_set_platform_for_test(&g_plat);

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
    bcm2712_mip_msi_set_platform_for_test(&g_plat);

    g_gic_dev.is_v3 = true;
    assert_false(bcm2712_mip_msi_domain_ops()->supported(&pdev));
    g_gic_dev.is_v3 = false;

    g_bsp_target = 0u;
    assert_false(bcm2712_mip_msi_domain_ops()->supported(&pdev));
    g_bsp_target = 0x01u;
}

static void test_msix_e2e_lifecycle_and_dispatch(void)
{
    reset_env();
    setup_pci_msix_and_msi_caps(true, 2u);

    struct pci_device pdev;
    init_mock_pdev(&pdev);

    int n = pci_alloc_irq_vectors(&pdev, 1u, 2u, PCI_IRQ_FLAG_MSIX);
    assert_eq(2, n);
    assert_eq((int)PCI_IRQ_MODE_MSIX, (int)pdev.msi.mode);

    /* Inbound BAR4 window programmed: 0xfffffff000 -> 0x1000130000 */
    assert_eq(0xfffff000u | 0x1cu, g_rc_regs[0x40d4u / 4u]);
    assert_eq(0x000000ffu, g_rc_regs[0x40d8u / 4u]);
    assert_eq(0x00130000u | 1u, g_rc_regs[0x410cu / 4u]);
    assert_eq(0x00000010u, g_rc_regs[0x4110u / 4u]);

    /* MIP slots 0 & 1 configured: edge=1, vpu_mask=1, host_mask=0 */
    assert_eq(0x3u, g_mip_regs[0x20u / 4u]);
    assert_eq(0x3u, g_mip_regs[0x60u / 4u]);
    assert_eq(0x0u, g_mip_regs[0x40u / 4u]);

    /* MSI-X table entry 0 & 1 programmed with 64-bit address & hw_slot data */
    assert_eq(0xfffff000u, g_msix_table[0]);
    assert_eq(0x000000ffu, g_msix_table[1]);
    assert_eq(0u, g_msix_table[2]);
    assert_eq(0xfffff000u, g_msix_table[4]);
    assert_eq(0x000000ffu, g_msix_table[5]);
    assert_eq(1u, g_msix_table[6]);

    int marker = 42;
    assert_eq(0, pci_irq_request(&pdev, 0u, pci_test_handler, &marker, "rp1-test"));
    assert_eq(160u, get_vec_irq(&pdev, 0u));

    /* Verify GIC SPI 160 enabled and handler dispatches to pci_test_handler */
    struct gic_spi_state st;
    assert_eq(0, gic_spi_get_state(&g_gic_dev, 160u, &st));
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
    g_bsp_target = 0x04u;
    assert_eq(0, pci_irq_request(&pdev, 0u, pci_test_handler, &marker, "rp1-test"));
    assert_eq(0, gic_spi_get_state(&g_gic_dev, 160u, &st));
    assert_eq(0x04u, st.target);
    assert_eq(0xA0u, st.priority);

    /* Mask / Unmask MSI-X vector 0 */
    assert_eq(0, pci_irq_mask(&pdev, 0u));
    assert_true((g_msix_table[3] & 1u) != 0u);
    assert_eq(0, pci_irq_unmask(&pdev, 0u));
    assert_true((g_msix_table[3] & 1u) == 0u);

    /* Teardown restores MIP, GIC, and RC BAR4 window */
    assert_eq(0, pci_irq_free(&pdev, 0u));
    assert_true(gic_get_handler(160u, NULL) == NULL);
    pci_free_irq_vectors(&pdev);

    assert_eq(0u, g_mip_regs[0x20u / 4u]);
    assert_eq(0u, g_mip_regs[0x60u / 4u]);
    assert_eq(0u, g_rc_regs[0x40d4u / 4u]);
    assert_eq(0u, g_rc_regs[0x410cu / 4u]);
}

static void test_spi_bind_errors_and_unbind_ownership(void)
{
    const struct pci_msi_domain_ops *ops = bcm2712_mip_msi_domain_ops();
    struct pci_device pdev;
    reset_env();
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
    probe.arch_irq = g_gic_dev.nr_intids;
    assert_eq(-EINVAL, ops->bind_handler(&pdev, &probe, pci_test_handler, NULL, "t"));
    probe.arch_irq = GIC_HANDLER_MAX;
    assert_eq(-EINVAL, ops->bind_handler(&pdev, &probe, pci_test_handler, NULL, "t"));
    assert_null(gic_get_handler(probe.arch_irq, NULL));

    /* GICv3 or a zero BSP target bit: a valid bind is rejected with
     * -ENOTSUP and leaves no vector field or GIC handler changes */
    probe.arch_irq = 160u;
    g_gic_dev.is_v3 = true;
    assert_eq(-ENOTSUP, ops->bind_handler(&pdev, &probe, pci_test_handler, &cookie, "t"));
    g_gic_dev.is_v3 = false;
    assert_null(probe.handler);
    assert_null(probe.ctx);
    assert_null(gic_get_handler(160u, NULL));

    g_bsp_target = 0u;
    assert_eq(-ENOTSUP, ops->bind_handler(&pdev, &probe, pci_test_handler, &cookie, "t"));
    g_bsp_target = 0x01u;
    assert_null(gic_get_handler(160u, NULL));

    /* SPI 160 occupied by a legacy handler: bind fails with -EBUSY, the
     * original handler is retained and the vector stays clean */
    struct bcm2712_mip_route route;
    assert_eq(0, bcm2712_mip_reserve(&g_plat, legacy_dummy_handler, 7u, &route));
    assert_eq(160u, route.intid);
    assert_eq(-EBUSY, ops->bind_handler(&pdev, &probe, pci_test_handler, &cookie, "t"));
    assert_null(probe.handler);
    assert_null(probe.ctx);
    assert_true(gic_get_handler(160u, NULL) == legacy_dummy_handler);

    /* Free the SPI and preset its enable bit: set_edge fails with -1 and the
     * bind rolls back (disable, unregister, clear handler/ctx) */
    assert_eq(0, bcm2712_mip_release(&route, true));
    (void)gic_unregister_handler(160u);
    g_gicd[(0x100u / 4u) + (160u / 32u)] |= (1u << (160u % 32u));
    struct gic_spi_state st;
    assert_eq(-1, ops->bind_handler(&pdev, &probe, pci_test_handler, &cookie, "t"));
    assert_eq(0, gic_spi_get_state(&g_gic_dev, 160u, &st));
    assert_false(st.enable);
    assert_null(gic_get_handler(160u, NULL));
    assert_null(probe.handler);
    assert_null(probe.ctx);

    /* Immediate rebind succeeds now that the SPI is disabled again */
    assert_eq(0, ops->bind_handler(&pdev, &probe, pci_test_handler, &cookie, "t"));

    /* Preset pending and clear the target bit: direct unbind ignores the
     * target bit, clears enable/pending/GIC handler, and leaves the vector
     * fields owned by the caller untouched */
    g_gicd[(0x200u / 4u) + (160u / 32u)] |= (1u << (160u % 32u));
    g_bsp_target = 0u;
    assert_eq(0, ops->unbind_handler(&pdev, &probe));
    assert_eq(0, gic_spi_get_state(&g_gic_dev, 160u, &st));
    assert_false(st.enable);
    assert_false(st.pending);
    assert_null(gic_get_handler(160u, NULL));
    assert_false(probe.registered);
    assert_true(probe.handler == pci_test_handler);
    assert_true(probe.ctx == &cookie);
    g_bsp_target = 0x01u;

    /* Fresh environment: alloc + bind through the real ops, mark the vector
     * registered as the PCI core would, then free_vectors must fully clean
     * up the GIC handler, vector fields, MIP slot, and inbound window */
    reset_env();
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
    assert_eq(0u, g_mip_regs[0x20u / 4u]);
    assert_eq(0u, g_rc_regs[0x40d4u / 4u]);
}

static void test_msix_table_mapping(void)
{
    const struct pci_msi_domain_ops *mip_ops = bcm2712_mip_msi_domain_ops();
    const struct pci_msi_domain_ops *v2m_ops = gicv2m_msi_domain_ops();

    reset_env();
    struct pci_device pdev;
    init_mock_pdev(&pdev);

    /* Both SPI backends share the same no-op MSI-X table unmap */
    assert_true(mip_ops->unmap_msix_table == v2m_ops->unmap_msix_table);

    uint64_t table_base = g_plat.endpoint.bar0_cpu + g_plat.bar0.table_offset;
    uint64_t table_span = (uint64_t)g_plat.table_span;
    void *sentinel = (void *)(uintptr_t)0xDEADBEEFULL;
    void *virt = sentinel;

    /* Last complete 16-byte entry of the pre-mapped RP1 window maps
     * directly through table_va without entering the PCI mapper */
    uint64_t pa = table_base + table_span - 16ULL;
    assert_eq(0, mip_ops->map_msix_table(&pdev, pa, 16ULL, &virt));
    assert_true(virt == (void *)((uintptr_t)g_plat.table_va + table_span - 16ULL));
    assert_eq(0, g_map_mmio_calls);

    /* The no-op unmap keeps the window intact: same range maps again with
     * the identical address */
    mip_ops->unmap_msix_table(&pdev, virt, 16ULL);
    virt = sentinel;
    assert_eq(0, mip_ops->map_msix_table(&pdev, pa, 16ULL, &virt));
    assert_true(virt == (void *)((uintptr_t)g_plat.table_va + table_span - 16ULL));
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
    reset_env();
    setup_pci_msix_and_msi_caps(true, 2u);

    /* Pre-configure BAR4 window (as if firmware or rp1_irq already claimed it) */
    g_rc_regs[0x40d4u / 4u] = 0xfffff000u | 0x1cu;
    g_rc_regs[0x40d8u / 4u] = 0x000000ffu;
    g_rc_regs[0x410cu / 4u] = 0x00130000u | 1u;
    g_rc_regs[0x4110u / 4u] = 0x00000010u;

    /* Legacy rp1_irq reserves slot 0 */
    struct bcm2712_mip_route legacy_route;
    assert_eq(0, bcm2712_mip_reserve(&g_plat, legacy_dummy_handler, 7u, &legacy_route));
    assert_eq(0u, legacy_route.hw_slot);
    assert_eq(160u, legacy_route.intid);

    g_rc_write_count = 0;

    /* PCI MSI-X domain must skip slot 0 and borrow BAR4 with zero RC writes */
    struct pci_device pdev;
    init_mock_pdev(&pdev);
    assert_eq(2, pci_alloc_irq_vectors(&pdev, 2u, 2u, PCI_IRQ_FLAG_MSIX));
    assert_eq(0u, g_rc_write_count);
    assert_eq(161u, get_vec_irq(&pdev, 0u));
    assert_eq(162u, get_vec_irq(&pdev, 1u));
    assert_eq(1u, pdev.msi.vectors[0].msg.data);
    assert_eq(2u, pdev.msi.vectors[1].msg.data);

    /* Freeing PCI vectors must NOT touch borrowed BAR4 or legacy slot 0 */
    pci_free_irq_vectors(&pdev);
    assert_eq(0u, g_rc_write_count);
    assert_eq(0xfffff000u | 0x1cu, g_rc_regs[0x40d4u / 4u]);
    assert_true(gic_get_handler(160u, NULL) != NULL);

    assert_eq(0, bcm2712_mip_release(&legacy_route, true));
}

static void test_multi_vector_msi_pow2_alignment_and_32bit_rejection(void)
{
    reset_env();
    /* Occupy slot 0 so 4-vector MSI must align to hw_slot = 4 */
    struct bcm2712_mip_route r0;
    assert_eq(0, bcm2712_mip_reserve(&g_plat, legacy_dummy_handler, 1u, &r0));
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
    assert_eq(0u, g_rc_regs[0x40d4u / 4u]);

    assert_eq(0, bcm2712_mip_release(&r0, true));
}

static void test_rollback_on_mip_write_failure_and_enospc(void)
{
    reset_env();
    setup_pci_msix_and_msi_caps(true, 2u);

    /* Inject MIP CFGL write drop on hw_slot 1 during 2-vector alloc */
    g_drop_mip_cfg_write = true;
    g_drop_mip_cfg_slot = 1u;

    struct pci_device pdev;
    init_mock_pdev(&pdev);
    assert_eq(-EIO, pci_alloc_irq_vectors(&pdev, 2u, 2u, PCI_IRQ_FLAG_MSIX));

    /* Slot 0 rolled back and RC BAR4 window restored */
    assert_eq(0u, g_mip_regs[0x20u / 4u]);
    assert_eq(0u, g_rc_regs[0x40d4u / 4u]);

    /* Exhaustion check when desc.count < requested */
    g_drop_mip_cfg_write = false;
    g_plat.desc.count = 2u;
    assert_eq(-ENOSPC, pci_alloc_irq_vectors(&pdev, 4u, 4u, PCI_IRQ_FLAG_MSIX));
}

TEST_LIST_BEGIN
    TEST_ENTRY(test_supported_and_domain_selection),
    TEST_ENTRY(test_msix_e2e_lifecycle_and_dispatch),
    TEST_ENTRY(test_spi_bind_errors_and_unbind_ownership),
    TEST_ENTRY(test_msix_table_mapping),
    TEST_ENTRY(test_coexistence_with_legacy_rp1_irq_and_window_borrow),
    TEST_ENTRY(test_multi_vector_msi_pow2_alignment_and_32bit_rejection),
    TEST_ENTRY(test_rollback_on_mip_write_failure_and_enospc),
TEST_LIST_END

int main(void)
{
    TEST_SUITE("AArch64 BCM2712 MIP PCI MSI/MSI-X Backend");
    RUN_ALL_TESTS();
    return __test_stats.failed ? 1 : 0;
}
