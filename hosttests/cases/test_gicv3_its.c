/* @os01-test
 * id: test_gicv3_its
 * layer: host
 * subsystem: intr
 * timing: strict
 * tier: nightly
 * link: aarch64-gicv3-its
 * scenarios: [intr.aarch64.gicv3_its]
 */
/* hosttests/cases/test_gicv3_its.c — Host unit tests for GICv3 LPI, ITS, and PCI MSI backend */
#include "test_framework.h"
#include <arch/aarch64/gic.h>
#include <arch/aarch64/gicv3_its.h>
#include <arch/aarch64/pcie.h>
#include <arch/pci_msi.h>
#include <bus/pci/pci.h>
#include <errno.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

/* ── Mock GICR & GITS register banks ───────────────────────────────── */
static uint8_t s_gicr_cpu0[0x10000];
static uint8_t s_gicr_cpu1[0x10000];
static uint8_t s_gits_regs[0x20000];

static struct gic_dev s_mock_gic;
static struct aarch64_pcie_topology s_mock_topo;

static uint32_t s_flush_count = 0U;
static uint32_t s_flush_inval_count = 0U;
static bool s_stall_next_cmd = false;
static uint32_t s_cwriter_calls = 0U;

struct captured_cmd {
    uint64_t dw[4];
};
static struct captured_cmd s_captured[64];
static uint32_t s_captured_count = 0U;
static uint64_t s_last_read_off = 0ULL;

static void test_flush_hook(void *va, size_t len)
{
    (void)va;
    (void)len;
    s_flush_count++;
}

static void test_flush_inval_hook(void *va, size_t len)
{
    (void)va;
    (void)len;
    s_flush_inval_count++;
}

static int test_mmio_map(uint64_t phys, uint64_t size, volatile void **out_va)
{
    (void)phys;
    (void)size;
    *out_va = (volatile void *)s_gits_regs;
    return 0;
}

static int test_redist_lookup(uint32_t cpu, struct gicv3_redist_info *out)
{
    memset(out, 0, sizeof(*out));
    if (cpu == 0U) {
        out->virt_base = (volatile uint32_t *)s_gicr_cpu0;
        out->phys_base = 0x080A0000ULL;
        out->processor_number = 0x10U;
        out->plpis = true;
        out->valid = true;
        return 0;
    }
    if (cpu == 1U) {
        out->virt_base = (volatile uint32_t *)s_gicr_cpu1;
        out->phys_base = 0x080C0000ULL;
        out->processor_number = 0x11U;
        out->plpis = true;
        out->valid = true;
        return 0;
    }
    return -1;
}

static void test_cwriter_hook(uint32_t its_idx, uint64_t cwriter_val)
{
    s_cwriter_calls++;
    volatile uint64_t *creadr = (volatile uint64_t *)(s_gits_regs + 0x0090U);
    if (s_stall_next_cmd) {
        *creadr = s_last_read_off | 1ULL; /* Stalled bit */
        return;
    }
    uint8_t *cmdq = (uint8_t *)gicv3_its_get_cmd_queue_for_test(its_idx);
    while (cmdq && s_last_read_off != cwriter_val) {
        if (s_captured_count < 64U) {
            memcpy(&s_captured[s_captured_count], cmdq + s_last_read_off, 32U);
            s_captured_count++;
        }
        s_last_read_off = (s_last_read_off + 32U) % 65536U;
    }
    *creadr = cwriter_val;
}

static void setup_common(uint64_t gits_typer, bool indirect_dev, bool coll_baser)
{
    gicv3_its_reset_for_test();
    memset(s_gicr_cpu0, 0, sizeof(s_gicr_cpu0));
    memset(s_gicr_cpu1, 0, sizeof(s_gicr_cpu1));
    memset(s_gits_regs, 0, sizeof(s_gits_regs));
    memset(&s_mock_gic, 0, sizeof(s_mock_gic));
    memset(&s_mock_topo, 0, sizeof(s_mock_topo));

    s_flush_count = 0U;
    s_flush_inval_count = 0U;
    s_stall_next_cmd = false;
    s_last_read_off = *(uint64_t *)(s_gits_regs + 0x0088U);
    s_cwriter_calls = 0U;
    s_captured_count = 0U;
    s_last_read_off = 0ULL;

    s_mock_gic.is_v3 = true;
    s_mock_gic.lpis_supported = true;
    s_mock_gic.lpi_id_bits = 16U;

    /* GITS_TYPER */
    *(uint64_t *)(s_gits_regs + 0x0008U) = gits_typer;
    /* GITS_BASER0: Type=1 (Devices), EntrySize=7 (8 bytes) */
    *(uint64_t *)(s_gits_regs + 0x0100U) =
        (1ULL << 56) | (7ULL << 48) | (indirect_dev ? (1ULL << 62) : 0ULL);
    if (coll_baser) {
        /* GITS_BASER1: Type=4 (Collections), EntrySize=7 (8 bytes) */
        *(uint64_t *)(s_gits_regs + 0x0108U) = (4ULL << 56) | (7ULL << 48);
    }

    /* Default DTB topology with 1 ITS + 1 PCIe root + msi-map */
    s_mock_topo.its_count = 1U;
    s_mock_topo.its[0].valid = true;
    s_mock_topo.its[0].phandle = 0x8002U;
    s_mock_topo.its[0].its_id = 0U;
    s_mock_topo.its[0].reg_cpu_base = 0x08080000ULL;
    s_mock_topo.its[0].reg_size = 0x20000ULL;

    s_mock_topo.root_count = 1U;
    s_mock_topo.roots[0].valid = true;
    s_mock_topo.roots[0].domain = 0U;
    s_mock_topo.roots[0].bus_start = 0U;
    s_mock_topo.roots[0].bus_end = 255U;
    s_mock_topo.roots[0].msi_map_count = 1U;
    s_mock_topo.roots[0].msi_maps[0].rid_base = 0U;
    s_mock_topo.roots[0].msi_maps[0].msi_phandle = 0x8002U;
    s_mock_topo.roots[0].msi_maps[0].out_base = 0x100U;
    s_mock_topo.roots[0].msi_maps[0].length = 0x10000U;
    s_mock_topo.roots[0].msi_maps[0].is_iort = false;

    gicv3_its_set_gic_dev_for_test(&s_mock_gic);
    gicv3_its_set_topology_for_test(&s_mock_topo);
    gicv3_its_set_redist_lookup_for_test(test_redist_lookup);
    gicv3_its_set_mmio_map_for_test(test_mmio_map);
    gicv3_its_set_cache_hooks_for_test(test_flush_hook, test_flush_inval_hook);
    gicv3_its_set_cwriter_hook_for_test(test_cwriter_hook);
}

/* ── Test 1: LPI init + firmware pre-enable fail-closed ────────────── */
static void test_lpi_init_and_firmware_pre_enable(void)
{
    /* Physical=1, ITT_entry_size=8(7), IDbits=16(15), Devbits=10(9), PTA=1, HCC=8 */
    uint64_t typer = 1ULL | (7ULL << 4) | (15ULL << 8) | (9ULL << 13) | (1ULL << 19) | (8ULL << 24);
    setup_common(typer, false, true);

    /* Case A: firmware pre-enabled GICR_CTLR.EnableLPIs = 1 -> fail-closed */
    *(uint32_t *)(s_gicr_cpu0 + 0x0000U) = 1U;
    *(uint64_t *)(s_gicr_cpu0 + 0x0070U) = 0xDEADBEEF0000ULL;
    assert_eq(-EBUSY, gicv3_lpi_init());
    assert_false(gicv3_lpi_is_ready_for_test());
    assert_eq(0xDEADBEEF0000ULL, *(uint64_t *)(s_gicr_cpu0 + 0x0070U));

    /* Case B: clean boot -> EnableLPIs=1, PROPBASER/PENDBASER valid */
    setup_common(typer, false, true);
    assert_eq(0, gicv3_lpi_init());
    assert_true(gicv3_lpi_is_ready_for_test());
    assert_false(gicv3_lpi_is_non_coherent_for_test());
    assert_eq(1U, *(uint32_t *)(s_gicr_cpu0 + 0x0000U) & 1U);
    uint64_t prop = *(uint64_t *)(s_gicr_cpu0 + 0x0070U);
    uint64_t pend = *(uint64_t *)(s_gicr_cpu0 + 0x0078U);
    assert_eq(13ULL, prop & 0x1FULL);
    assert_eq(7ULL, (prop >> 7) & 7ULL);   /* RaWaWb */
    assert_eq(1ULL, (prop >> 10) & 3ULL);  /* Inner Shareable */
    assert_true((pend & (1ULL << 62)) != 0ULL); /* PTZ */
}

/* ── Test 2: Single-level ITS init, PTA=1/PTA=0 MAPC, AP init ──────── */
static void test_its_single_level_and_smp_mapc(void)
{
    /* PTA=1, dev_bits=10 (flat_bytes = 1024*8 = 8 KiB <= 64 KiB) */
    uint64_t typer = 1ULL | (7ULL << 4) | (15ULL << 8) | (9ULL << 13) | (1ULL << 19) | (8ULL << 24);
    setup_common(typer, false, true);
    assert_eq(0, gicv3_lpi_init());
    assert_eq(0, gicv3_its_init(NULL));
    assert_true(gicv3_its_ready());

    uint64_t baser0 = *(uint64_t *)(s_gits_regs + 0x0100U);
    assert_true((baser0 & (1ULL << 63)) != 0ULL);  /* Valid */
    assert_true((baser0 & (1ULL << 62)) == 0ULL);  /* Single-level */
    assert_eq(1U, *(uint32_t *)(s_gits_regs + 0x0000U) & 1U); /* GITS_CTLR.Enabled */

    /* BSP batch: MAPC(0), INVALL(0), SYNC(0) */
    assert_eq(3U, s_captured_count);
    assert_eq(0x09ULL, s_captured[0].dw[0] & 0xFFULL); /* MAPC */
    assert_eq(0ULL, s_captured[0].dw[2] & 0xFFFFULL);  /* ICID 0 */
    assert_eq(0x080A0000ULL >> 16, (s_captured[0].dw[2] >> 16) & 0xFFFFFFFFFULL); /* PTA=1 */
    assert_true((s_captured[0].dw[2] & (1ULL << 63)) != 0ULL); /* V=1 */
    assert_eq(0x0DULL, s_captured[1].dw[0] & 0xFFULL); /* INVALL */
    assert_eq(0x05ULL, s_captured[2].dw[0] & 0xFFULL); /* SYNC */

    /* AP CPU 1 wake: LPI init + ITS MAPC(1)/INVALL(1)/SYNC(1) */
    assert_eq(0, gicv3_lpi_init_cpu(1U));
    assert_eq(0, gicv3_its_init_cpu(1U));
    assert_eq(6U, s_captured_count);
    assert_eq(0x09ULL, s_captured[3].dw[0] & 0xFFULL);
    assert_eq(1ULL, s_captured[3].dw[2] & 0xFFFFULL);
    assert_eq(0x080C0000ULL >> 16, (s_captured[3].dw[2] >> 16) & 0xFFFFFFFFFULL);

    /* Now verify PTA=0 uses Processor_Number (0x10) instead of phys_base >> 16 */
    uint64_t typer_pta0 = 1ULL | (7ULL << 4) | (15ULL << 8) | (9ULL << 13) | (0ULL << 19) | (8ULL << 24);
    setup_common(typer_pta0, false, false); /* also tests HCC-only without Type=4 BASER */
    assert_eq(0, gicv3_lpi_init());
    assert_eq(0, gicv3_its_init(NULL));
    assert_eq(3U, s_captured_count);
    assert_eq(0x10ULL, (s_captured[0].dw[2] >> 16) & 0xFFFFULL);
}

/* ── Test 3: Two-level indirect GITS_BASER + DeviceID bounds check ─── */
static void test_its_two_level_indirect_and_bounds(void)
{
    /* dev_bits = 16 (flat_bytes = 65536*8 = 512 KiB > 64 KiB) -> Indirect = 1 */
    uint64_t typer = 1ULL | (7ULL << 4) | (15ULL << 8) | (15ULL << 13) | (1ULL << 19) | (8ULL << 24);
    setup_common(typer, true, true);
    assert_eq(0, gicv3_lpi_init());
    assert_eq(0, gicv3_its_init(NULL));

    uint64_t baser0 = *(uint64_t *)(s_gits_regs + 0x0100U);
    assert_true((baser0 & (1ULL << 62)) != 0ULL); /* Indirect = 1 */
    assert_eq(0U, gicv3_its_get_l2_alloc_count_for_test(0U));

    const struct pci_msi_domain_ops *ops = gicv3_its_msi_domain_ops();
    struct pci_device pdev;
    memset(&pdev, 0, sizeof(pdev));
    pdev.domain = 0U;
    pdev.bus = 0U;
    pdev.slot = 2U;
    pdev.fn = 0U;

    struct pci_msi_vector vecs[4];
    assert_eq(0, ops->alloc_vectors(&pdev, 4U, true, vecs));
    assert_eq(1U, gicv3_its_get_l2_alloc_count_for_test(0U));
    ops->free_vectors(&pdev, vecs, 4U);

    /* Out-of-range DeviceID (>= 2^16): map out_base = 0x10000 -> -ERANGE */
    s_mock_topo.roots[0].msi_maps[0].out_base = 0x10000U;
    assert_eq(-ERANGE, ops->alloc_vectors(&pdev, 1U, false, vecs));
    assert_eq(1U, gicv3_its_get_l2_alloc_count_for_test(0U)); /* No L2 allocated */
}

/* ── Test 4: Full MSI/MSI-X lifecycle, MAPD/MAPTI/INV/DISCARD, dispatch, stall rollback */
static uint32_t s_fired_irq = 0U;
static void *s_fired_ctx = NULL;
static uint32_t s_fired_count = 0U;

static void test_pci_handler(uint32_t irq_id, void *ctx, pt_regs_t *regs)
{
    (void)regs;
    s_fired_irq = irq_id;
    s_fired_ctx = ctx;
    s_fired_count++;
}

static void test_its_msi_lifecycle_and_stall_rollback(void)
{
    uint64_t typer = 1ULL | (7ULL << 4) | (15ULL << 8) | (15ULL << 13) | (1ULL << 19) | (8ULL << 24);
    setup_common(typer, true, true);
    assert_eq(0, gicv3_lpi_init());
    assert_eq(0, gicv3_its_init(NULL));

    const struct pci_msi_domain_ops *ops = gicv3_its_msi_domain_ops();
    struct pci_device pdev;
    memset(&pdev, 0, sizeof(pdev));
    pdev.domain = 0U;
    pdev.bus = 0U;
    pdev.slot = 3U;
    pdev.fn = 0U; /* RID = 0x18, out_base = 0x100 -> DeviceID = 0x118 */

    assert_true(ops->supported(&pdev));

    s_captured_count = 0U;
    struct pci_msi_vector vecs[4];
    assert_eq(0, ops->alloc_vectors(&pdev, 4U, true, vecs));
    for (uint32_t i = 0U; i < 4U; i++) {
        assert_eq(8192U + i, vecs[i].arch_irq);
        assert_eq(0x08080000ULL + 0x10040ULL, vecs[i].msg.address);
        assert_eq(i, vecs[i].msg.data);
    }

    /* Verify MAPD encoding: DeviceID=0x118, Size = event_id_bits - 1 = 5 - 1 = 4, V=1 */
    assert_eq(2U, s_captured_count);
    assert_eq(0x08ULL, s_captured[0].dw[0] & 0xFFULL);
    assert_eq(0x118ULL, s_captured[0].dw[0] >> 32);
    assert_eq(4ULL, s_captured[0].dw[1] & 0x1FULL); /* 32 events -> 5 bits -> Size=4 */
    assert_true((s_captured[0].dw[2] & (1ULL << 63)) != 0ULL);

    /* Bind handler on vecs[1] (LPI 8193, EventID 1) */
    s_captured_count = 0U;
    int cookie = 0x42;
    assert_eq(0, ops->bind_handler(&pdev, &vecs[1], test_pci_handler, &cookie, "xhci"));
    uint8_t *prop = gicv3_lpi_get_prop_table_for_test();
    assert_eq(0xA1U, prop[1]); /* Priority 0xA0 | Enable */
    assert_eq(3U, s_captured_count);
    assert_eq(0x0AULL, s_captured[0].dw[0] & 0xFFULL); /* MAPTI */
    assert_eq(0x118ULL, s_captured[0].dw[0] >> 32);
    assert_eq(1ULL, s_captured[0].dw[1] & 0xFFFFFFFFULL); /* EventID 1 */
    assert_eq(8193ULL, s_captured[0].dw[1] >> 32);        /* pINTID 8193 */
    assert_eq(0x0CULL, s_captured[1].dw[0] & 0xFFULL);    /* INV */
    assert_eq(0x05ULL, s_captured[2].dw[0] & 0xFFULL);    /* SYNC */

    /* Dispatch LPI 8193 -> invokes PCI handler */
    s_fired_irq = 0U;
    s_fired_ctx = NULL;
    s_fired_count = 0U;
    gicv3_lpi_dispatch(8193U, NULL);
    assert_eq(1U, s_fired_count);
    assert_eq(8193U, s_fired_irq);
    assert_true(s_fired_ctx == &cookie);

    /* Unbind handler -> prop disabled, INV + DISCARD + SYNC */
    s_captured_count = 0U;
    assert_eq(0, ops->unbind_handler(&pdev, &vecs[1]));
    assert_eq(0xA0U, prop[1]);
    assert_eq(3U, s_captured_count);
    assert_eq(0x0CULL, s_captured[0].dw[0] & 0xFFULL); /* INV */
    assert_eq(0x0FULL, s_captured[1].dw[0] & 0xFFULL); /* DISCARD */
    assert_eq(0x05ULL, s_captured[2].dw[0] & 0xFFULL); /* SYNC */

    /* Dispatch after unbind -> no-op */
    gicv3_lpi_dispatch(8193U, NULL);
    assert_eq(1U, s_fired_count);

    /* Simulate Stalled queue during bind_handler -> -ETIMEDOUT + clean rollback */
    s_stall_next_cmd = true;
    assert_eq(-ETIMEDOUT, ops->bind_handler(&pdev, &vecs[2], test_pci_handler, &cookie, "xhci"));
    assert_eq(0xA0U, prop[2]); /* Rolled back to disabled */
    gicv3_lpi_dispatch(8194U, NULL);
    assert_eq(1U, s_fired_count);
    s_stall_next_cmd = false;
    s_last_read_off = *(uint64_t *)(s_gits_regs + 0x0088U);

    /* MSI-X table mapping: the host fixture treats a resolved physical
     * address as a direct pointer, and the shared unmap is a no-op */
    void *tbl = (void *)(uintptr_t)0xDEADULL;
    assert_eq(0, ops->map_msix_table(&pdev, 0x1000ULL, 16ULL, &tbl));
    assert_true(tbl == (void *)(uintptr_t)0x1000ULL);
    ops->unmap_msix_table(&pdev, tbl, 16ULL);
    tbl = (void *)(uintptr_t)0xDEADULL;
    assert_eq(-ENOTSUP, ops->map_msix_table(NULL, 0x1000ULL, 16ULL, &tbl));
    assert_null(tbl);

    /* Free vectors -> MAPD(V=0) + SYNC, LPIs returned to pool */
    s_captured_count = 0U;
    ops->free_vectors(&pdev, vecs, 4U);
    assert_eq(2U, s_captured_count);
    assert_eq(0x08ULL, s_captured[0].dw[0] & 0xFFULL);
    assert_true((s_captured[0].dw[2] & (1ULL << 63)) == 0ULL); /* V=0 */

    /* Re-allocate proves zero LPI bitmap leak */
    struct pci_msi_vector vecs2[4];
    assert_eq(0, ops->alloc_vectors(&pdev, 4U, true, vecs2));
    assert_eq(8192U, vecs2[0].arch_irq);
    ops->free_vectors(&pdev, vecs2, 4U);
}

/* ── Test 5: ACPI IORT Single Mapping & closed interval routing ────── */
static void test_its_acpi_iort_routing(void)
{
    uint64_t typer = 1ULL | (7ULL << 4) | (15ULL << 8) | (15ULL << 13) | (1ULL << 19) | (8ULL << 24);
    setup_common(typer, true, true);

    /* Configure ACPI ITS (phandle=0, its_id=7) + IORT mappings */
    s_mock_topo.its[0].phandle = 0U;
    s_mock_topo.its[0].its_id = 7U;
    s_mock_topo.roots[0].msi_map_count = 2U;
    /* Map 0: closed interval [0x0010, 0x0010 + 0x0008] -> out_base 0x200 */
    s_mock_topo.roots[0].msi_maps[0].rid_base = 0x0010U;
    s_mock_topo.roots[0].msi_maps[0].msi_phandle = 7U;
    s_mock_topo.roots[0].msi_maps[0].out_base = 0x200U;
    s_mock_topo.roots[0].msi_maps[0].length = 0x0008U;
    s_mock_topo.roots[0].msi_maps[0].is_iort = true;
    s_mock_topo.roots[0].msi_maps[0].single_map = false;
    /* Map 1: Single Mapping -> fixed DeviceID 0x555 */
    s_mock_topo.roots[0].msi_maps[1].rid_base = 0U;
    s_mock_topo.roots[0].msi_maps[1].msi_phandle = 7U;
    s_mock_topo.roots[0].msi_maps[1].out_base = 0x555U;
    s_mock_topo.roots[0].msi_maps[1].length = 0U;
    s_mock_topo.roots[0].msi_maps[1].is_iort = true;
    s_mock_topo.roots[0].msi_maps[1].single_map = true;

    assert_eq(0, gicv3_lpi_init());
    assert_eq(0, gicv3_its_init(NULL));

    const struct pci_msi_domain_ops *ops = gicv3_its_msi_domain_ops();
    struct pci_device pdev;
    memset(&pdev, 0, sizeof(pdev));
    /* RID = (0<<8) | (3<<3) | 0 = 0x18 == rid_base + length (closed upper bound!) */
    pdev.slot = 3U;
    s_captured_count = 0U;
    struct pci_msi_vector vec;
    assert_eq(0, ops->alloc_vectors(&pdev, 1U, false, &vec));
    assert_eq(0x208ULL, s_captured[0].dw[0] >> 32); /* 0x200 + (0x18 - 0x10) */
    ops->free_vectors(&pdev, &vec, 1U);

    /* RID = 0x40 misses Map 0, hits Map 1 Single Mapping -> DeviceID 0x555 */
    pdev.slot = 8U;
    s_captured_count = 0U;
    assert_eq(0, ops->alloc_vectors(&pdev, 1U, false, &vec));
    assert_eq(0x555ULL, s_captured[0].dw[0] >> 32);
    ops->free_vectors(&pdev, &vec, 1U);
}

/* ── Test 6: Non-coherent GICR & GITS downgrade + PoC cache flush ──── */
static uint64_t nc_strip_shareability_read64(volatile void *base, uint32_t off, uint64_t raw)
{
    (void)base;
    /* Hardware clears Shareability bits [11:10] on PROPBASER/PENDBASER/BASER/CBASER */
    if (off == 0x0070U || off == 0x0078U || off == 0x0080U ||
        (off >= 0x0100U && off < 0x0140U)) {
        return raw & ~(3ULL << 10);
    }
    return raw;
}

static void test_non_coherent_downgrade_and_poc_flush(void)
{
    uint64_t typer = 1ULL | (7ULL << 4) | (15ULL << 8) | (9ULL << 13) | (1ULL << 19) | (8ULL << 24);
    setup_common(typer, false, true);
    gicv3_its_set_read64_hook_for_test(nc_strip_shareability_read64);

    assert_eq(0, gicv3_lpi_init());
    assert_true(gicv3_lpi_is_non_coherent_for_test());
    assert_true(s_flush_count > 0U);
    assert_true(s_flush_inval_count > 0U);
    uint64_t prop = *(uint64_t *)(s_gicr_cpu0 + 0x0070U);
    uint64_t pend = *(uint64_t *)(s_gicr_cpu0 + 0x0078U);
    assert_eq(1ULL, (prop >> 7) & 7ULL);   /* InnerCache = NC (0b001) */
    assert_eq(0ULL, (prop >> 10) & 3ULL);  /* Shareability = None */
    assert_eq(1ULL, (pend >> 7) & 7ULL);   /* InnerCache = NC (0b001) */
    assert_eq(0ULL, (pend >> 10) & 3ULL);  /* Shareability = None */

    uint32_t flushes_before = s_flush_count;
    assert_eq(0, gicv3_its_init(NULL));
    assert_true(gicv3_its_is_non_coherent_for_test(0U));
    assert_true(s_flush_count > flushes_before);
    uint64_t baser0 = *(uint64_t *)(s_gits_regs + 0x0100U);
    uint64_t cbaser = *(uint64_t *)(s_gits_regs + 0x0080U);
    assert_eq(1ULL, (baser0 >> 59) & 7ULL); /* GITS_BASER InnerCache = NC */
    assert_eq(0ULL, (baser0 >> 10) & 3ULL); /* Shareability = None */
    assert_eq(1ULL, (cbaser >> 59) & 7ULL); /* GITS_CBASER InnerCache = NC */
    assert_eq(0ULL, (cbaser >> 10) & 3ULL); /* Shareability = None */
}

int main(void)
{
    test_lpi_init_and_firmware_pre_enable();
    test_its_single_level_and_smp_mapc();
    test_its_two_level_indirect_and_bounds();
    test_its_msi_lifecycle_and_stall_rollback();
    test_its_acpi_iort_routing();
    test_non_coherent_downgrade_and_poc_flush();
    printf("\n%s: %d total, %d passed, %d failed\n", "test_gicv3_its",
           __test_stats.total, __test_stats.passed, __test_stats.failed);
    return __test_stats.failed ? 1 : 0;
}
