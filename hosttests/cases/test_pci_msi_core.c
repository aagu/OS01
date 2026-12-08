/* @os01-test
 * id: test_pci_msi_core
 * layer: host
 * subsystem: drivers
 * timing: strict
 * tier: pr
 * link: pci-msi-core
 * scenarios: [drivers.pci.msi_core]
 */
/* hosttests/cases/test_pci_msi_core.c — Cross-arch PCI MSI / MSI-X core unit tests */
#include "test_framework.h"
#include <bus/pci/pci.h>
#include <bus/pci/msi.h>
#include <arch/pci.h>
#include <arch/pci_msi.h>
#include <errno.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#define TEST_CASE(name) printf("\n  [TEST] %s\n", name)

/* ── Memory allocation hooks ─────────────────────────────────────── */
static int s_kmalloc_live = 0;

void *kmalloc(size_t size)
{
    s_kmalloc_live++;
    return malloc(size ? size : 1);
}

size_t kfree(void *ptr)
{
    if (ptr) {
        s_kmalloc_live--;
        free(ptr);
    }
    return 1;
}

/* ── Fake PCI Config Space Backend ───────────────────────────────── */
static uint32_t s_cfg[64]; /* 256 bytes = 64 dwords */
static uint32_t s_last_cmd_written = 0xFFFFFFFFU;
static int      s_cfg_write_fail_at = -1;
static int      s_cfg_write_count = 0;

static void cfg_reset(void)
{
    memset(s_cfg, 0, sizeof(s_cfg));
    s_last_cmd_written = 0xFFFFFFFFU;
    s_cfg_write_fail_at = -1;
    s_cfg_write_count = 0;
}

static void cfg_set32(uint16_t off, uint32_t val)
{
    s_cfg[off >> 2] = val;
}

static uint32_t cfg_get32(uint16_t off)
{
    return s_cfg[off >> 2];
}

static int mock_cfg_read32(uint16_t domain, uint8_t bus, uint8_t slot, uint8_t fn,
                           uint16_t offset, uint32_t *out, enum pci_error_scope *scope)
{
    (void)domain; (void)bus; (void)slot; (void)fn;
    if (scope) *scope = PCI_ERROR_FUNCTION;
    if ((offset & 3U) != 0 || offset >= 256U) {
        return -EINVAL;
    }
    *out = s_cfg[offset >> 2];
    return 0;
}

static int mock_cfg_write32(uint16_t domain, uint8_t bus, uint8_t slot, uint8_t fn,
                            uint16_t offset, uint32_t value, enum pci_error_scope *scope)
{
    (void)domain; (void)bus; (void)slot; (void)fn;
    if (scope) *scope = PCI_ERROR_FUNCTION;
    if ((offset & 3U) != 0 || offset >= 256U) {
        return -EINVAL;
    }
    if (s_cfg_write_fail_at >= 0 && s_cfg_write_count == s_cfg_write_fail_at) {
        return -EIO;
    }
    s_cfg_write_count++;
    if (offset == 0x04U) {
        s_last_cmd_written = value;
        /* Simulate W1C in upper 16 bits (PCI_STATUS): writing 1 clears bits. */
        uint32_t status = (s_cfg[1] >> 16) & ~(value >> 16);
        s_cfg[1] = (value & 0xFFFFU) | (status << 16);
        return 0;
    }
    s_cfg[offset >> 2] = value;
    return 0;
}

static const struct pci_root s_mock_roots[] = { { .domain = 0, .bus = 0 } };
static const struct pci_backend s_mock_pci_backend = {
    .roots = s_mock_roots,
    .root_count = 1,
    .read32 = mock_cfg_read32,
    .write32 = mock_cfg_write32,
};

const struct pci_backend *arch_pci_backend(void)
{
    return &s_mock_pci_backend;
}

/* ── Mock MSI Domain ─────────────────────────────────────────────── */
static bool     s_dom_enabled = true;
static bool     s_dom_supported = true;
static int      s_dom_alloc_rc = 0;
static int      s_dom_bind_rc = 0;
static int      s_dom_map_rc = 0;
static uint64_t s_dom_doorbell_addr = 0xFEE00000ULL;
static uint32_t s_dom_base_data = 0x44U;
static bool     s_dom_break_contig = false;

static int      s_alloc_calls = 0;
static int      s_free_calls = 0;
static int      s_bind_calls = 0;
static int      s_unbind_calls = 0;
static int      s_map_calls = 0;
static int      s_unmap_calls = 0;
static bool     s_bind_saw_masked = false;
static bool     s_unbind_saw_masked = false;

static uint32_t s_msix_table[64 * 4]; /* up to 64 entries */

static void dom_reset(void)
{
    s_dom_enabled = true;
    s_dom_supported = true;
    s_dom_alloc_rc = 0;
    s_dom_bind_rc = 0;
    s_dom_map_rc = 0;
    s_dom_doorbell_addr = 0xFEE00000ULL;
    s_dom_base_data = 0x44U;
    s_dom_break_contig = false;
    s_alloc_calls = 0;
    s_free_calls = 0;
    s_bind_calls = 0;
    s_unbind_calls = 0;
    s_map_calls = 0;
    s_unmap_calls = 0;
    s_bind_saw_masked = false;
    s_unbind_saw_masked = false;
    memset(s_msix_table, 0, sizeof(s_msix_table));
}

static bool mock_dom_supported(const struct pci_device *pdev)
{
    (void)pdev;
    return s_dom_supported;
}

static int mock_dom_alloc(const struct pci_device *pdev, uint16_t count,
                          bool contiguous_pow2, struct pci_msi_vector *out_vecs)
{
    (void)pdev;
    (void)contiguous_pow2;
    s_alloc_calls++;
    if (s_dom_alloc_rc != 0) {
        return s_dom_alloc_rc;
    }
    for (uint16_t i = 0; i < count; i++) {
        out_vecs[i].arch_irq = s_dom_base_data + i;
        out_vecs[i].msg.address = s_dom_doorbell_addr;
        out_vecs[i].msg.data = s_dom_base_data + i;
        if (s_dom_break_contig && i == 1) {
            out_vecs[i].msg.data = s_dom_base_data + 5U;
        }
    }
    return 0;
}

static void mock_dom_free(const struct pci_device *pdev,
                          struct pci_msi_vector *vecs, uint16_t count)
{
    (void)pdev;
    (void)vecs;
    (void)count;
    s_free_calls++;
}

static int mock_dom_bind(const struct pci_device *pdev,
                         struct pci_msi_vector *vec,
                         pci_irq_handler_fn handler, void *ctx, const char *name)
{
    (void)handler;
    (void)ctx;
    (void)name;
    s_bind_calls++;
    /* Verify device is still masked when bind_handler is called! */
    if (pdev->msi.mode == PCI_IRQ_MODE_MSIX) {
        uint16_t idx = (uint16_t)(vec - pdev->msi.vectors);
        s_bind_saw_masked = (s_msix_table[idx * 4 + 3] & 1U) != 0;
    } else if (pdev->msi.mode == PCI_IRQ_MODE_MSI) {
        if (pdev->msi.has_pvm) {
            uint16_t off = (uint16_t)(pdev->msi.cap_offset + (pdev->msi.is_64bit ? 0x10U : 0x0CU));
            uint16_t idx = (uint16_t)(vec - pdev->msi.vectors);
            s_bind_saw_masked = (cfg_get32(off) & (1U << idx)) != 0;
        } else {
            s_bind_saw_masked = ((cfg_get32(pdev->msi.cap_offset) >> 16) & 1U) == 0;
        }
    }
    return s_dom_bind_rc;
}

static int mock_dom_unbind(const struct pci_device *pdev, struct pci_msi_vector *vec)
{
    s_unbind_calls++;
    /* Verify device is already masked BEFORE unbind_handler is called! */
    if (pdev->msi.mode == PCI_IRQ_MODE_MSIX) {
        uint16_t idx = (uint16_t)(vec - pdev->msi.vectors);
        s_unbind_saw_masked = (s_msix_table[idx * 4 + 3] & 1U) != 0;
    } else if (pdev->msi.mode == PCI_IRQ_MODE_MSI) {
        if (pdev->msi.has_pvm) {
            uint16_t off = (uint16_t)(pdev->msi.cap_offset + (pdev->msi.is_64bit ? 0x10U : 0x0CU));
            uint16_t idx = (uint16_t)(vec - pdev->msi.vectors);
            s_unbind_saw_masked = (cfg_get32(off) & (1U << idx)) != 0;
        } else {
            s_unbind_saw_masked = ((cfg_get32(pdev->msi.cap_offset) >> 16) & 1U) == 0;
        }
    }
    return 0;
}

static int mock_dom_map(const struct pci_device *pdev, uint64_t table_phys,
                        uint64_t table_bytes, void **out_virt)
{
    (void)pdev;
    (void)table_phys;
    (void)table_bytes;
    s_map_calls++;
    if (s_dom_map_rc != 0) {
        return s_dom_map_rc;
    }
    *out_virt = s_msix_table;
    return 0;
}

static void mock_dom_unmap(const struct pci_device *pdev, void *virt, uint64_t table_bytes)
{
    (void)pdev;
    (void)virt;
    (void)table_bytes;
    s_unmap_calls++;
}

static const struct pci_msi_domain_ops s_mock_domain = {
    .supported = mock_dom_supported,
    .alloc_vectors = mock_dom_alloc,
    .free_vectors = mock_dom_free,
    .bind_handler = mock_dom_bind,
    .unbind_handler = mock_dom_unbind,
    .map_msix_table = mock_dom_map,
    .unmap_msix_table = mock_dom_unmap,
};

const struct pci_msi_domain_ops *arch_pci_msi_domain(const struct pci_device *pdev)
{
    (void)pdev;
    return s_dom_enabled ? &s_mock_domain : NULL;
}

static void dummy_handler(uint32_t irq_id, void *ctx, pt_regs_t *regs)
{
    (void)irq_id;
    (void)ctx;
    (void)regs;
}

static void make_dev(struct pci_device *pdev)
{
    memset(pdev, 0, sizeof(*pdev));
    pdev->bus = 0;
    pdev->slot = 2;
    pdev->fn = 0;
    pdev->bars[0].kind = PCI_BAR_MMIO64;
    pdev->bars[0].address = 0x10000000ULL;
    pdev->bars[0].size = 0x10000ULL;
    pdev->bars[0].valid = true;
}

/* ── Test Cases ──────────────────────────────────────────────────── */
static void test_cap_discovery_and_guards(void)
{
    TEST_CASE("Capability discovery, MMC bounds, config_limit, cycle & OOB guards");
    struct pci_device dev;
    make_dev(&dev);

    /* Case A: Both MSI (64-bit PVM, MMC=2 -> 4 vecs) and MSI-X (8 entries) */
    cfg_reset();
    cfg_set32(0x04, (1U << 20)); /* Cap List present */
    cfg_set32(0x34, 0x50U);
    /* MSI at 0x50 -> next 0x70, ctrl: 64bit(1<<7) | PVM(1<<8) | MMC=2 (2<<1) */
    uint16_t msi_ctrl = (2U << 1) | (1U << 7) | (1U << 8);
    cfg_set32(0x50, 0x05U | (0x70U << 8) | ((uint32_t)msi_ctrl << 16));
    /* MSI-X at 0x70 -> next 0, table size = 7 (8 entries) */
    cfg_set32(0x70, 0x11U | (7U << 16));
    cfg_set32(0x74, 0x3000U | 0U); /* BAR0 + 0x3000 */

    uint16_t msi_max = 0, msix_max = 0;
    assert_eq(pci_msi_cap_info(&dev, &msi_max, &msix_max), 0);
    assert_eq(msi_max, 4U);
    assert_eq(msix_max, 8U);

    /* Case B: Cycle in capability list -> -ELOOP */
    cfg_reset();
    cfg_set32(0x04, (1U << 20));
    cfg_set32(0x34, 0x50U);
    cfg_set32(0x50, 0x05U | (0x60U << 8));
    cfg_set32(0x60, 0x11U | (0x50U << 8));
    assert_eq(pci_msi_cap_info(&dev, &msi_max, &msix_max), -ELOOP);

    /* Case C: Unaligned / low cap pointer -> -EINVAL */
    cfg_reset();
    cfg_set32(0x04, (1U << 20));
    cfg_set32(0x34, 0x3CU);
    assert_eq(pci_msi_cap_info(&dev, &msi_max, &msix_max), -EINVAL);

    /* Case D: Malformed MMC=6 (>5) and config_limit overflow (0xF4 + 0x18 > 0x100) */
    cfg_reset();
    cfg_set32(0x04, (1U << 20));
    cfg_set32(0x34, 0x50U);
    cfg_set32(0x50, 0x05U | ((6U << 1) << 16));
    assert_eq(pci_msi_cap_info(&dev, &msi_max, &msix_max), 0);
    assert_eq(msi_max, 0U);

    cfg_reset();
    cfg_set32(0x04, (1U << 20));
    cfg_set32(0x34, 0xF0U);
    cfg_set32(0xF0, 0x05U | (((1U << 7) | (1U << 8)) << 16)); /* needs 0x18 -> 0x108 > 0x100 */
    assert_eq(pci_msi_cap_info(&dev, &msi_max, &msix_max), 0);
    assert_eq(msi_max, 0U);
}

static void test_msix_lifecycle_and_ordering(void)
{
    TEST_CASE("MSI-X priority, full-table pre-mask, W1C status safety, bind/unbind ordering");
    struct pci_device dev;
    make_dev(&dev);
    cfg_reset();
    dom_reset();

    /* Status has Cap List (bit 20) + a W1C error bit (bit 27) that must NOT be cleared */
    cfg_set32(0x04, (1U << 20) | (1U << 27));
    cfg_set32(0x34, 0x50U);
    /* MSI cap at 0x50 with MSI Enable initially 1 (must be cleared when MSI-X wins) */
    cfg_set32(0x50, 0x05U | (0x70U << 8) | (1U << 16));
    /* MSI-X cap at 0x70 with 4 entries */
    cfg_set32(0x70, 0x11U | (3U << 16));
    cfg_set32(0x74, 0x3000U | 0U);

    /* Poison entry 2 & 3 vec_ctrl = 0 to prove full-table pre-masking sets them to 1 */
    s_msix_table[2 * 4 + 3] = 0;
    s_msix_table[3 * 4 + 3] = 0;

    int n = pci_alloc_irq_vectors(&dev, 1, 2, PCI_IRQ_FLAG_MSIX | PCI_IRQ_FLAG_MSI);
    assert_eq(n, 2);
    assert_eq(dev.msi.mode, PCI_IRQ_MODE_MSIX);
    assert_eq(dev.msi.nr_vectors, 2U);

    /* Upper 16 bits of PCI_COMMAND writes must be 0 so W1C bit 27 stays intact */
    assert_eq(s_last_cmd_written >> 16, 0U);
    assert_true((cfg_get32(0x04) & (1U << 27)) != 0);
    assert_true((cfg_get32(0x04) & (1U << 1)) != 0);  /* MEMORY_SPACE set */
    assert_true((cfg_get32(0x04) & (1U << 10)) != 0); /* INTX_DISABLE set */

    /* Competing MSI Enable must be cleared; MSI-X Enable=1, Function Mask=0 */
    assert_eq((cfg_get32(0x50) >> 16) & 1U, 0U);
    assert_true(((cfg_get32(0x70) >> 16) & (1U << 15)) != 0);
    assert_eq((cfg_get32(0x70) >> 16) & (1U << 14), 0U);

    /* All 4 hardware table entries must be masked; entries 0..1 programmed */
    assert_eq(s_msix_table[0 * 4 + 0], 0xFEE00000U);
    assert_eq(s_msix_table[0 * 4 + 2], 0x44U);
    assert_eq(s_msix_table[0 * 4 + 3], 1U);
    assert_eq(s_msix_table[1 * 4 + 2], 0x45U);
    assert_eq(s_msix_table[1 * 4 + 3], 1U);
    assert_eq(s_msix_table[2 * 4 + 3], 1U);
    assert_eq(s_msix_table[3 * 4 + 3], 1U);

    /* Double alloc -> -EBUSY */
    assert_eq(pci_alloc_irq_vectors(&dev, 1, 1, PCI_IRQ_FLAG_MSIX), -EBUSY);

    /* Request vector 0: bind_handler must see masked=1, afterwards unmasked=0 */
    assert_eq(pci_irq_request(&dev, 0, dummy_handler, &dev, "xhci-0"), 0);
    assert_true(s_bind_saw_masked);
    assert_eq(s_msix_table[0 * 4 + 3], 0U);

    /* Duplicate request -> -EBUSY */
    assert_eq(pci_irq_request(&dev, 0, dummy_handler, &dev, "xhci-0"), -EBUSY);

    /* Mask / Unmask */
    assert_eq(pci_irq_mask(&dev, 0), 0);
    assert_eq(s_msix_table[0 * 4 + 3], 1U);
    assert_eq(pci_irq_unmask(&dev, 0), 0);
    assert_eq(s_msix_table[0 * 4 + 3], 0U);

    /* Query vector info */
    uint32_t arch_irq = 0;
    struct pci_msi_msg msg;
    assert_eq(pci_irq_vector_info(&dev, 1, &arch_irq, &msg), 0);
    assert_eq(arch_irq, 0x45U);
    assert_eq(msg.data, 0x45U);

    /* Free vector 0: unbind_handler must see masked=1 */
    assert_eq(pci_irq_free(&dev, 0), 0);
    assert_true(s_unbind_saw_masked);
    assert_eq(s_msix_table[0 * 4 + 3], 1U);

    /* Free vectors + idempotency */
    pci_free_irq_vectors(&dev);
    assert_eq(dev.msi.mode, PCI_IRQ_MODE_NONE);
    assert_eq((cfg_get32(0x70) >> 16) & (1U << 15), 0U);
    assert_eq(s_free_calls, 1);
    assert_eq(s_unmap_calls, 1);
    assert_eq(s_kmalloc_live, 0);

    pci_free_irq_vectors(&dev); /* idempotent second call */
    assert_eq(s_free_calls, 1);
}

static void test_msi_pvm_and_32bit_overflow(void)
{
    TEST_CASE("MSI 64-bit PVM, 32-bit PVM, and 32-bit address overflow rollback");
    struct pci_device dev;
    make_dev(&dev);

    /* 64-bit PVM MSI with 4 max vecs, requesting min=1, max=3 -> rounds down to 2 */
    cfg_reset();
    dom_reset();
    cfg_set32(0x04, (1U << 20));
    cfg_set32(0x34, 0x50U);
    uint16_t ctrl64 = (2U << 1) | (1U << 7) | (1U << 8); /* MMC=2 (4), 64-bit, PVM */
    cfg_set32(0x50, 0x05U | ((uint32_t)ctrl64 << 16));

    int n = pci_alloc_irq_vectors(&dev, 1, 3, PCI_IRQ_FLAG_MSI);
    assert_eq(n, 2);
    assert_eq(dev.msi.mode, PCI_IRQ_MODE_MSI);
    /* MME = log2(2) = 1 (bits [6:4]), Enable = 1 (bit 0) because PVM is set */
    uint16_t got_ctrl = (uint16_t)(cfg_get32(0x50) >> 16);
    assert_eq((got_ctrl >> 4) & 0x7U, 1U);
    assert_eq(got_ctrl & 1U, 1U);
    assert_eq(cfg_get32(0x54), 0xFEE00000U);
    assert_eq(cfg_get32(0x58), 0U);
    assert_eq(cfg_get32(0x5C), 0x44U);
    assert_eq(cfg_get32(0x60), 0xFFFFFFFFU); /* Mask Bits at +0x10 */

    assert_eq(pci_irq_request(&dev, 1, dummy_handler, NULL, "msi-1"), 0);
    assert_true(s_bind_saw_masked);
    assert_eq(cfg_get32(0x60), 0xFFFFFFFFU & ~(1U << 1));

    assert_eq(pci_irq_mask(&dev, 1), 0);
    assert_eq(cfg_get32(0x60), 0xFFFFFFFFU);
    assert_eq(pci_irq_unmask(&dev, 1), 0);
    assert_eq(cfg_get32(0x60), 0xFFFFFFFFU & ~(1U << 1));

    pci_free_irq_vectors(&dev);
    assert_eq(s_kmalloc_live, 0);

    /* 32-bit PVM MSI with >4GiB address -> -EOVERFLOW + rollback */
    cfg_reset();
    dom_reset();
    s_dom_doorbell_addr = 0x100000000ULL;
    cfg_set32(0x04, (1U << 20));
    cfg_set32(0x34, 0x50U);
    uint16_t ctrl32 = (1U << 8); /* 32-bit, PVM */
    cfg_set32(0x50, 0x05U | ((uint32_t)ctrl32 << 16));

    assert_eq(pci_alloc_irq_vectors(&dev, 1, 1, PCI_IRQ_FLAG_MSI), -EOVERFLOW);
    assert_eq(dev.msi.mode, PCI_IRQ_MODE_NONE);
    assert_eq(s_free_calls, 1);
    assert_eq(s_kmalloc_live, 0);
}

static void test_msi_non_pvm_and_contig_validation(void)
{
    TEST_CASE("MSI non-PVM delayed enable and contiguous pow2 invariant check");
    struct pci_device dev;
    make_dev(&dev);
    cfg_reset();
    dom_reset();
    cfg_set32(0x04, (1U << 20));
    cfg_set32(0x34, 0x50U);
    /* 32-bit non-PVM MSI, MMC=1 (2 vecs) */
    cfg_set32(0x50, 0x05U | ((1U << 1) << 16));

    int n = pci_alloc_irq_vectors(&dev, 1, 2, PCI_IRQ_FLAG_MSI);
    assert_eq(n, 2);
    /* Non-PVM: MSI Enable MUST still be 0 after alloc */
    assert_eq((cfg_get32(0x50) >> 16) & 1U, 0U);
    assert_eq(pci_irq_mask(&dev, 0), -ENOTSUP);
    assert_eq(pci_irq_unmask(&dev, 0), -ENOTSUP);

    /* First request turns MSI Enable = 1 after bind */
    assert_eq(pci_irq_request(&dev, 0, dummy_handler, NULL, "msi0"), 0);
    assert_true(s_bind_saw_masked);
    assert_eq((cfg_get32(0x50) >> 16) & 1U, 1U);

    /* Freeing last registered vector turns MSI Enable = 0 before unbind */
    assert_eq(pci_irq_free(&dev, 0), 0);
    assert_true(s_unbind_saw_masked);
    assert_eq((cfg_get32(0x50) >> 16) & 1U, 0U);

    pci_free_irq_vectors(&dev);
    assert_eq(s_kmalloc_live, 0);

    /* Broken contiguous backend -> rejected & rolled back */
    dom_reset();
    s_dom_break_contig = true;
    assert_eq(pci_alloc_irq_vectors(&dev, 2, 2, PCI_IRQ_FLAG_MSI), -EINVAL);
    assert_eq(dev.msi.mode, PCI_IRQ_MODE_NONE);
    assert_eq(s_free_calls, 1);
    assert_eq(s_kmalloc_live, 0);
}

static void test_fallback_rollback_and_interrupts_disable(void)
{
    TEST_CASE("MSI-X->MSI fallback, failure rollback, and pci_interrupts_disable integration");
    struct pci_device dev;
    make_dev(&dev);
    cfg_reset();
    dom_reset();
    cfg_set32(0x04, (1U << 20));
    cfg_set32(0x34, 0x50U);
    /* MSI-X points to unmapped BAR3 (invalid), MSI at 0x70 is valid */
    cfg_set32(0x50, 0x11U | (0x70U << 8) | (3U << 16));
    cfg_set32(0x54, 0x0000U | 3U); /* BAR3 invalid */
    cfg_set32(0x70, 0x05U | ((1U << 7) << 16)); /* 64-bit MSI, 1 vec */

    int n = pci_alloc_irq_vectors(&dev, 1, 1, PCI_IRQ_FLAG_MSIX | PCI_IRQ_FLAG_MSI);
    assert_eq(n, 1);
    assert_eq(dev.msi.mode, PCI_IRQ_MODE_MSI);

    /* pci_interrupts_disable must clean up dev.msi via pci_free_irq_vectors */
    assert_eq(pci_irq_request(&dev, 0, dummy_handler, NULL, "fb-msi"), 0);
    assert_eq(pci_interrupts_disable(&dev), 0);
    assert_eq(dev.msi.mode, PCI_IRQ_MODE_NONE);
    assert_eq(s_free_calls, 1);
    assert_eq(s_kmalloc_live, 0);

    /* Domain unsupported -> -ENOTSUP */
    s_dom_supported = false;
    assert_eq(pci_alloc_irq_vectors(&dev, 1, 1, PCI_IRQ_FLAG_MSI), -ENOTSUP);
    s_dom_enabled = false;
    assert_eq(pci_alloc_irq_vectors(&dev, 1, 1, PCI_IRQ_FLAG_MSI), -ENOTSUP);
}

int main(void)
{
    printf("=== PCI MSI/MSI-X Core Host Unit Tests ===\n");
    test_cap_discovery_and_guards();
    test_msix_lifecycle_and_ordering();
    test_msi_pvm_and_32bit_overflow();
    test_msi_non_pvm_and_contig_validation();
    test_fallback_rollback_and_interrupts_disable();
    printf("  Passed: %d/%d, Failed: %d\n", __test_stats.passed, __test_stats.total, __test_stats.failed);
    return __test_stats.failed ? 1 : 0;
}
