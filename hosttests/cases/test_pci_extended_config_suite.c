/* @os01-test
 * id: test_pci_extended_config_suite
 * layer: host
 * subsystem: drivers
 * timing: strict
 * tier: pr
 * link: pci-extended-config
 * scenarios: [drivers.pci.extended_config, drivers.pci.phase2_bridge_dma, drivers.pci.msi_core]
 */
/* ── Aggregated from test_pci_extended_config.c and test_pci_phase2_bridge_dma.c ── */
/* hosttests/cases/test_pci_extended_config.c — 4 KiB ECAM config, BAR & ranges tests */
#include "test_framework.h"
#include <device/device.h>
#include <bus/pci/pci.h>
#include <bus/pci/driver.h>
#include <arch/pci.h>
#include <errno.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>

static int s_kmalloc_live = 0;
static int s_use_msi_backend = 0;
static const struct pci_backend *msi_s_active_backend = NULL;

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

#define MAX_FAKE_DEVS 16
#define CFG_DWORDS    1024 /* 4096 bytes */

struct fake_dev {
    uint16_t domain;
    uint8_t bus;
    uint8_t slot;
    uint8_t fn;
    bool present;
    uint32_t dwords[CFG_DWORDS];
};

struct fake_range {
    uint16_t domain;
    uint8_t space;
    uint64_t pci_base;
    uint64_t cpu_base;
    uint64_t size;
};

static struct fake_dev s_devs[MAX_FAKE_DEVS];
static unsigned int s_dev_count = 0;
static struct pci_root s_roots[4];
static unsigned int s_root_count = 0;
static struct fake_range s_ranges[16];
static unsigned int s_range_count = 0;
static uint8_t s_bus_start = 0;
static uint8_t s_bus_end = 255;

static struct pci_backend s_backend;
static const struct pci_backend *s_active_backend = &s_backend;
static const struct pci_backend *p2_s_active_backend = NULL;
static int s_use_p2_backend = 0;

const struct pci_backend *arch_pci_backend(void)
{
    return s_use_msi_backend ? msi_s_active_backend : (s_use_p2_backend ? p2_s_active_backend : s_active_backend);
}

static int fake_read32(uint16_t domain, uint8_t bus, uint8_t slot, uint8_t fn,
                       uint16_t offset, uint32_t *out, enum pci_error_scope *scope)
{
    if (scope) {
        *scope = PCI_ERROR_FUNCTION;
    }
    if (!out || (offset & 3U) != 0 || offset >= 4096U) {
        return -EINVAL;
    }
    for (unsigned int i = 0; i < s_dev_count; i++) {
        struct fake_dev *d = &s_devs[i];
        if (d->present && d->domain == domain && d->bus == bus && d->slot == slot && d->fn == fn) {
            *out = d->dwords[offset / 4U];
            return 0;
        }
    }
    *out = 0xFFFFFFFFU;
    return 0;
}

static int fake_write32(uint16_t domain, uint8_t bus, uint8_t slot, uint8_t fn,
                        uint16_t offset, uint32_t value, enum pci_error_scope *scope)
{
    if (scope) {
        *scope = PCI_ERROR_FUNCTION;
    }
    if ((offset & 3U) != 0 || offset >= 4096U) {
        return -EINVAL;
    }
    for (unsigned int i = 0; i < s_dev_count; i++) {
        struct fake_dev *d = &s_devs[i];
        if (d->present && d->domain == domain && d->bus == bus && d->slot == slot && d->fn == fn) {
            d->dwords[offset / 4U] = value;
            return 0;
        }
    }
    return 0;
}

static int fake_route_gsi(const struct pci_device *pdev, uint32_t *out)
{
    (void)pdev;
    (void)out;
    return -ENOTSUP;
}

static int fake_translate_resource(uint16_t domain, uint8_t space,
                                   uint64_t pci_addr, uint64_t size,
                                   uint64_t *out_cpu_addr)
{
    if (!out_cpu_addr) {
        return -EINVAL;
    }
    if (size > 0 && pci_addr > UINT64_MAX - size) {
        return -EOVERFLOW;
    }
    for (unsigned int i = 0; i < s_range_count; i++) {
        const struct fake_range *r = &s_ranges[i];
        if (r->domain != domain || r->space != space) {
            continue;
        }
        if (pci_addr < r->pci_base) {
            continue;
        }
        uint64_t off = pci_addr - r->pci_base;
        if (off >= r->size) {
            continue;
        }
        if (size > r->size - off) {
            continue;
        }
        *out_cpu_addr = r->cpu_base + off;
        return 0;
    }
    return -ENOENT;
}

static int fake_bus_range(uint16_t domain, uint8_t *out_start, uint8_t *out_end)
{
    if (domain != 0) {
        return -ENODEV;
    }
    if (out_start) {
        *out_start = s_bus_start;
    }
    if (out_end) {
        *out_end = s_bus_end;
    }
    return 0;
}

static void reset_env(uint16_t max_cfg, bool with_translate, bool with_bus_range)
{
    s_use_msi_backend = 0;
    s_use_p2_backend = 0;
    s_dev_count = 0;
    s_root_count = 0;
    s_range_count = 0;
    s_bus_start = 0;
    s_bus_end = 255;

    memset(&s_backend, 0, sizeof(s_backend));
    s_backend.roots = s_roots;
    s_backend.root_count = 0;
    s_backend.read32 = fake_read32;
    s_backend.write32 = fake_write32;
    s_backend.route_gsi = fake_route_gsi;
    s_backend.max_config_offset = max_cfg;
    s_backend.translate_resource = with_translate ? fake_translate_resource : NULL;
    s_backend.bus_range = with_bus_range ? fake_bus_range : NULL;
    s_active_backend = &s_backend;

    device_core_init();
    pci_core_reset_for_test();
}

static void add_root(uint16_t domain, uint8_t bus)
{
    s_roots[s_root_count].domain = domain;
    s_roots[s_root_count].bus = bus;
    s_root_count++;
    s_backend.root_count = s_root_count;
}

static struct fake_dev *add_dev(uint16_t domain, uint8_t bus, uint8_t slot, uint8_t fn,
                                uint16_t vendor, uint16_t device, uint32_t class_code, uint8_t hdr)
{
    struct fake_dev *d = &s_devs[s_dev_count++];
    memset(d, 0, sizeof(*d));
    d->domain = domain;
    d->bus = bus;
    d->slot = slot;
    d->fn = fn;
    d->present = true;
    d->dwords[0] = ((uint32_t)device << 16) | vendor;
    d->dwords[2] = class_code << 8;
    d->dwords[3] = (uint32_t)hdr << 16;
    return d;
}

static void add_range(uint16_t domain, uint8_t space, uint64_t pci_base, uint64_t cpu_base, uint64_t size)
{
    struct fake_range *r = &s_ranges[s_range_count++];
    r->domain = domain;
    r->space = space;
    r->pci_base = pci_base;
    r->cpu_base = cpu_base;
    r->size = size;
}

TEST_FUNC(test_legacy_vs_ecam_config_limits)
{
    /* Legacy backend: max_config_offset = 0 -> limit 252 */
    reset_env(0, false, false);
    add_root(0, 0);
    struct fake_dev *d = add_dev(0, 0, 1, 0, 0x1b36, 0x0008, 0x060000, 0);
    d->dwords[0x100 / 4U] = 0xCAFEBABEU;
    d->dwords[0xFFC / 4U] = 0xDEADBEEFU;

    assert_eq(0, pci_enumerate());
    struct pci_device *pdev = pci_device_lookup(0, 0, 1, 0);
    assert_not_null(pdev);

    uint32_t val = 0;
    assert_eq(0, pci_config_read32(pdev, 0xFC, &val));
    assert_eq(-EINVAL, pci_config_read32(pdev, 256, &val));
    assert_eq(-EINVAL, pci_config_read32(pdev, 4092, &val));
    assert_eq(-EINVAL, pci_config_write32(pdev, 256, 0x12345678U));
    assert_eq(-EINVAL, pci_config_write32(pdev, 4092, 0x12345678U));

    /* ECAM backend: max_config_offset = 4092 -> 0x100..0xFFC allowed */
    reset_env(4092, false, false);
    add_root(0, 0);
    d = add_dev(0, 0, 1, 0, 0x1af4, 0x1044, 0x00ff00, 0);
    d->dwords[0x100 / 4U] = 0x12340001U;
    d->dwords[0xFFC / 4U] = 0x89ABCDEFU;

    assert_eq(0, pci_enumerate());
    pdev = pci_device_lookup(0, 0, 1, 0);
    assert_not_null(pdev);

    assert_eq(0, pci_config_read32(pdev, 0x100, &val));
    assert_eq(0x12340001U, val);
    assert_eq(0, pci_config_read32(pdev, 0xFFC, &val));
    assert_eq(0x89ABCDEFU, val);
    assert_eq(0, pci_config_write32(pdev, 0x200, 0x55AA33CCU));
    assert_eq(0, pci_config_read32(pdev, 0x200, &val));
    assert_eq(0x55AA33CCU, val);

    assert_eq(-EINVAL, pci_config_read32(pdev, 4096, &val));
    assert_eq(-EINVAL, pci_config_read32(pdev, 0x102, &val));
    assert_eq(-EINVAL, pci_config_write32(pdev, 4096, 1));
    assert_eq(-EINVAL, pci_config_write32(pdev, 0x101, 1));
}

TEST_FUNC(test_unprogrammed_mmio_bars_and_bar5_64bit)
{
    reset_env(4092, true, true);
    add_root(0, 0);
    /* QEMU virt ranges: IO 0x0->0x3eff0000, MMIO32 0x10000000->0x10000000, MMIO64 0x80_00000000 */
    add_range(0, PCI_SPACE_IO, 0x0ULL, 0x3eff0000ULL, 0x10000ULL);
    add_range(0, PCI_SPACE_MMIO32, 0x10000000ULL, 0x10000000ULL, 0x2eff0000ULL);
    add_range(0, PCI_SPACE_MMIO64, 0x8000000000ULL, 0x8000000000ULL, 0x8000000000ULL);

    /* Unprogrammed 64-bit / prefetchable MMIO BARs: 0x4, 0x8, 0xC with upper=0 */
    struct fake_dev *ok_dev = add_dev(0, 0, 1, 0, 0x1af4, 0x1044, 0x00ff00, 0);
    ok_dev->dwords[4] = 0x00000004U; /* BAR0: 64-bit unprogrammed (upper BAR1=0) */
    ok_dev->dwords[5] = 0x00000000U;
    ok_dev->dwords[6] = 0x00000008U; /* BAR2: 32-bit prefetch unprogrammed */
    ok_dev->dwords[7] = 0x0000000CU; /* BAR3: 64-bit prefetch unprogrammed (upper BAR4=0) */
    ok_dev->dwords[8] = 0x00000000U;
    ok_dev->dwords[9] = 0x00000000U; /* BAR5: 0 */

    /* BAR5 64-bit must still fail as bad_bar */
    struct fake_dev *bad_bar5 = add_dev(0, 0, 2, 0, 0x8086, 0x1001, 0x020000, 0);
    bad_bar5->dwords[9] = 0xF0000004U;

    /* BAR5 0x00000004 (64-bit at BAR5) must also fail as bad_bar */
    struct fake_dev *bad_bar5_zero = add_dev(0, 0, 3, 0, 0x8086, 0x1002, 0x020000, 0);
    bad_bar5_zero->dwords[9] = 0x00000004U;

    assert_eq(0, pci_enumerate());
    assert_eq(3, pci_device_count());

    struct pci_device *p_ok = pci_device_lookup(0, 0, 1, 0);
    assert_not_null(p_ok);
    assert_false(p_ok->enum_error);
    assert_eq(DEV_DISCOVERED, p_ok->dev.state);
    for (unsigned int i = 0; i < 6; i++) {
        assert_eq(PCI_BAR_NONE, p_ok->bars[i].kind);
        assert_false(p_ok->bars[i].valid);
    }

    struct pci_device *p_bad5 = pci_device_lookup(0, 0, 2, 0);
    assert_not_null(p_bad5);
    assert_true(p_bad5->enum_error);
    assert_eq(DEV_FAILED, p_bad5->dev.state);

    struct pci_device *p_bad5z = pci_device_lookup(0, 0, 3, 0);
    assert_not_null(p_bad5z);
    assert_true(p_bad5z->enum_error);
    assert_eq(DEV_FAILED, p_bad5z->dev.state);
}

TEST_FUNC(test_mmio64_below_4g_fallback_and_translation)
{
    reset_env(4092, true, true);
    add_root(0, 0);
    add_range(0, PCI_SPACE_IO, 0x0ULL, 0x3eff0000ULL, 0x10000ULL);
    add_range(0, PCI_SPACE_MMIO32, 0x10000000ULL, 0x10000000ULL, 0x2eff0000ULL);
    add_range(0, PCI_SPACE_MMIO64, 0x8000000000ULL, 0x8000000000ULL, 0x8000000000ULL);

    /* Device with 64-bit BAR assigned below 4 GiB (in MMIO32 window 0x10004000) + IO BAR 0x1000 */
    struct fake_dev *d = add_dev(0, 0, 1, 0, 0x1af4, 0x1005, 0x00ff00, 0);
    d->dwords[4] = 0x00001001U; /* BAR0: IO @ 0x1000 */
    d->dwords[5] = 0x10004004U; /* BAR1..2: MMIO64 @ 0x10004000 (upper=0) */
    d->dwords[6] = 0x00000000U;

    /* Out-of-range non-zero BAR -> bad_bar */
    struct fake_dev *oob = add_dev(0, 0, 2, 0, 0x1234, 0x5678, 0x020000, 0);
    oob->dwords[4] = 0x70000000U;

    assert_eq(0, pci_enumerate());

    struct pci_device *pdev = pci_device_lookup(0, 0, 1, 0);
    assert_not_null(pdev);
    assert_false(pdev->enum_error);
    assert_eq(PCI_BAR_IO, pdev->bars[0].kind);
    assert_true(pdev->bars[0].valid);
    assert_true(pdev->bars[0].translated);
    assert_eq(0x1000ULL, pdev->bars[0].bus_address);
    assert_eq(0x3eff1000ULL, pdev->bars[0].address);

    assert_eq(PCI_BAR_MMIO64, pdev->bars[1].kind);
    assert_true(pdev->bars[1].valid);
    assert_true(pdev->bars[1].translated);
    assert_eq(0x10004000ULL, pdev->bars[1].bus_address);
    assert_eq(0x10004000ULL, pdev->bars[1].address);
    assert_eq(PCI_BAR_UPPER, pdev->bars[2].kind);
    assert_eq(0x10004000ULL, pdev->bars[2].address);

    uint64_t phys = 0;
    assert_eq(0, pci_bar_window(pdev, 0, PCI_BAR_IO, 0x10, 4, &phys));
    assert_eq(0x3eff1010ULL, phys);
    assert_eq(0, pci_bar_window(pdev, 1, PCI_BAR_MMIO64, 0x20, 4, &phys));
    assert_eq(0x10004020ULL, phys);

    struct pci_device *p_oob = pci_device_lookup(0, 0, 2, 0);
    assert_not_null(p_oob);
    assert_true(p_oob->enum_error);
    assert_eq(DEV_FAILED, p_oob->dev.state);
}

TEST_FUNC(test_non_identity_mmio32_above_4g_and_bridge_bus_range)
{
    /* RPi5-like non-identity MMIO32: PCI 0x0 -> CPU 0x1f_0000_0000 */
    reset_env(4092, true, true);
    s_bus_start = 0;
    s_bus_end = 3;
    add_root(0, 0);
    add_range(0, PCI_SPACE_MMIO32, 0x0ULL, 0x1f00000000ULL, 0xfffffffcULL);

    struct fake_dev *d = add_dev(0, 0, 1, 0, 0x1111, 0x2222, 0x020000, 0);
    d->dwords[4] = 0x00000008U; /* Prefetch MMIO32 at PCI 0x0 -> valid when range starts at 0x0 */
    d->dwords[5] = 0x00008000U; /* PCI 0x8000 -> CPU 0x1f_0000_8000 */
    d->dwords[6] = 0x00000000U; /* BAR2=0 -> PCI_BAR_NONE even when range starts at 0x0 */

    /* Type 1 bridge whose subordinate=5 exceeds bus_end=3 -> isolated */
    struct fake_dev *br_bad = add_dev(0, 0, 2, 0, 0x1b36, 0x000c, 0x060400, 0x01);
    br_bad->dwords[0x18 / 4U] = (5U << 16) | (1U << 8) | 0U;
    /* Child on bus 5 should NOT be scanned */
    add_dev(0, 5, 0, 0, 0x9999, 0x8888, 0x010601, 0);

    assert_eq(0, pci_enumerate());
    struct pci_device *pdev = pci_device_lookup(0, 0, 1, 0);
    assert_not_null(pdev);
    assert_false(pdev->enum_error);
    assert_eq(PCI_BAR_MMIO32, pdev->bars[0].kind);
    assert_true(pdev->bars[0].valid);
    assert_true(pdev->bars[0].translated);
    assert_eq(0x0ULL, pdev->bars[0].bus_address);
    assert_eq(0x1f00000000ULL, pdev->bars[0].address);

    assert_eq(PCI_BAR_MMIO32, pdev->bars[1].kind);
    assert_eq(0x8000ULL, pdev->bars[1].bus_address);
    assert_eq(0x1f00008000ULL, pdev->bars[1].address);

    uint64_t phys = 0;
    assert_eq(0, pci_bar_window(pdev, 1, PCI_BAR_MMIO32, 0x100, 0x40, &phys));
    assert_eq(0x1f00008100ULL, phys);

    struct pci_device *p_br = pci_device_lookup(0, 0, 2, 0);
    assert_not_null(p_br);
    assert_true(p_br->enum_error);
    assert_null(pci_device_lookup(0, 5, 0, 0));
}


/* ── Aggregated from test_pci_phase2_bridge_dma.c ── */
/* hosttests/cases/test_pci_phase2_bridge_dma.c — PCIe Phase 2 bridge hierarchy,
 * INTx swizzle, ancestor BME propagation, and DMA translation core unit tests. */
#include <device/device.h>
#include <bus/pci/pci.h>
#include <bus/pci/driver.h>
#include <arch/pci.h>
#include <errno.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>

#define MAX_FAKE_DEVS 16

struct p2_fake_dev {
    uint16_t domain;
    uint8_t bus;
    uint8_t slot;
    uint8_t fn;
    bool present;
    bool fail_write_cmd;
    uint32_t dwords[64];
    uint32_t last_cmd_written;
    uint32_t cmd_write_count;
};

static struct p2_fake_dev p2_s_devs[MAX_FAKE_DEVS];
static unsigned int p2_s_dev_count = 0;

struct p2_fake_dma_window {
    uint64_t pci_base;
    uint64_t cpu_base;
    uint64_t size;
};

static struct p2_fake_dma_window p2_s_dma_wins[4];
static unsigned int p2_s_dma_win_count = 0;
static bool p2_s_use_dma_callbacks = false;

static struct pci_root p2_s_roots[1] = { { .domain = 0, .bus = 0 } };
static struct pci_backend p2_s_backend;

static struct p2_fake_dev *p2_find_dev(uint16_t domain, uint8_t bus, uint8_t slot, uint8_t fn)
{
    for (unsigned int i = 0; i < p2_s_dev_count; i++) {
        if (p2_s_devs[i].present &&
            p2_s_devs[i].domain == domain &&
            p2_s_devs[i].bus == bus &&
            p2_s_devs[i].slot == slot &&
            p2_s_devs[i].fn == fn) {
            return &p2_s_devs[i];
        }
    }
    return NULL;
}

static struct p2_fake_dev *p2_add_dev(uint8_t bus, uint8_t slot, uint8_t fn,
                                uint16_t vendor, uint16_t device,
                                uint8_t hdr_type, uint32_t class_code)
{
    struct p2_fake_dev *d = &p2_s_devs[p2_s_dev_count++];
    memset(d, 0, sizeof(*d));
    d->domain = 0;
    d->bus = bus;
    d->slot = slot;
    d->fn = fn;
    d->present = true;
    d->dwords[0x00 / 4] = ((uint32_t)device << 16) | (uint32_t)vendor;
    d->dwords[0x04 / 4] = 0xABCD0000U; /* RW1C Status bits set in upper 16 bits */
    d->dwords[0x08 / 4] = (class_code << 8);
    d->dwords[0x0C / 4] = ((uint32_t)hdr_type << 16);
    return d;
}

static int p2_mock_read32(uint16_t domain, uint8_t bus, uint8_t slot, uint8_t fn,
                       uint16_t offset, uint32_t *out, enum pci_error_scope *scope)
{
    if (scope) *scope = PCI_ERROR_FUNCTION;
    if ((offset & 3U) != 0 || offset >= 256U) return -EINVAL;
    struct p2_fake_dev *d = p2_find_dev(domain, bus, slot, fn);
    if (!d) {
        *out = 0xFFFFFFFFU;
        return 0;
    }
    *out = d->dwords[offset / 4U];
    return 0;
}

static int p2_mock_write32(uint16_t domain, uint8_t bus, uint8_t slot, uint8_t fn,
                        uint16_t offset, uint32_t value, enum pci_error_scope *scope)
{
    if (scope) *scope = PCI_ERROR_FUNCTION;
    if ((offset & 3U) != 0 || offset >= 256U) return -EINVAL;
    struct p2_fake_dev *d = p2_find_dev(domain, bus, slot, fn);
    if (!d) return -ENODEV;
    if (offset == 0x04U) {
        if (d->fail_write_cmd) {
            return -EIO;
        }
        d->last_cmd_written = value;
        d->cmd_write_count++;
        /* Simulate PCI RW1C Status in upper 16 bits: writing 1 clears bits! */
        uint32_t old_status = d->dwords[1] & 0xFFFF0000U;
        uint32_t clear_mask = value & 0xFFFF0000U;
        uint32_t new_status = old_status & ~clear_mask;
        d->dwords[1] = new_status | (value & 0xFFFFU);
        return 0;
    }
    d->dwords[offset / 4U] = value;
    return 0;
}

static int p2_mock_translate_dma(uint16_t domain, uint64_t cpu_phys, uint64_t size,
                              uint64_t *out_dma)
{
    (void)domain;
    if (p2_s_dma_win_count == 0) {
        *out_dma = cpu_phys;
        return 0;
    }
    for (unsigned int i = 0; i < p2_s_dma_win_count; i++) {
        const struct p2_fake_dma_window *w = &p2_s_dma_wins[i];
        if (cpu_phys >= w->cpu_base &&
            cpu_phys - w->cpu_base <= w->size &&
            size <= w->size - (cpu_phys - w->cpu_base)) {
            uint64_t off = cpu_phys - w->cpu_base;
            if (w->pci_base > UINT64_MAX - off ||
                size > UINT64_MAX - (w->pci_base + off)) {
                return -EOVERFLOW;
            }
            *out_dma = w->pci_base + off;
            return 0;
        }
    }
    return -ERANGE;
}

static int p2_mock_translate_dma_to_cpu(uint16_t domain, uint64_t dma_addr, uint64_t size,
                                     uint64_t *out_cpu)
{
    (void)domain;
    if (p2_s_dma_win_count == 0) {
        *out_cpu = dma_addr;
        return 0;
    }
    for (unsigned int i = 0; i < p2_s_dma_win_count; i++) {
        const struct p2_fake_dma_window *w = &p2_s_dma_wins[i];
        if (dma_addr >= w->pci_base &&
            dma_addr - w->pci_base <= w->size &&
            size <= w->size - (dma_addr - w->pci_base)) {
            uint64_t off = dma_addr - w->pci_base;
            if (w->cpu_base > UINT64_MAX - off ||
                size > UINT64_MAX - (w->cpu_base + off)) {
                return -EOVERFLOW;
            }
            *out_cpu = w->cpu_base + off;
            return 0;
        }
    }
    return -ERANGE;
}

bool arch_pci_device_ready(const struct pci_device *pdev)
{
    (void)pdev;
    return true;
}

static void p2_reset_env(bool with_dma_cbs)
{
    s_use_msi_backend = 0;
    s_use_p2_backend = 1;
    p2_s_active_backend = &p2_s_backend;
    pci_core_reset_for_test();
    device_core_reset_for_test();
    memset(p2_s_devs, 0, sizeof(p2_s_devs));
    p2_s_dev_count = 0;
    memset(p2_s_dma_wins, 0, sizeof(p2_s_dma_wins));
    p2_s_dma_win_count = 0;
    p2_s_use_dma_callbacks = with_dma_cbs;

    memset(&p2_s_backend, 0, sizeof(p2_s_backend));
    p2_s_backend.roots = p2_s_roots;
    p2_s_backend.root_count = 1;
    p2_s_backend.read32 = p2_mock_read32;
    p2_s_backend.write32 = p2_mock_write32;
    if (with_dma_cbs) {
        p2_s_backend.translate_dma = p2_mock_translate_dma;
        p2_s_backend.translate_dma_to_cpu = p2_mock_translate_dma_to_cpu;
    }
    p2_s_active_backend = &p2_s_backend;
}

TEST_FUNC(test_swizzle_table)
{
    assert_eq(0, pci_swizzle_intx_pin(0, 0));
    assert_eq(0, pci_swizzle_intx_pin(5, 0));
    assert_eq(0, pci_swizzle_intx_pin(255, 3));

    static const uint8_t expected[4][4] = {
        /* slot%4==0: INTA->A, B->B, C->C, D->D */ { 1, 2, 3, 4 },
        /* slot%4==1: INTA->B, B->C, C->D, D->A */ { 2, 3, 4, 1 },
        /* slot%4==2: INTA->C, B->D, C->A, D->B */ { 3, 4, 1, 2 },
        /* slot%4==3: INTA->D, B->A, C->B, D->C */ { 4, 1, 2, 3 },
    };

    for (uint8_t slot = 0; slot < 32; slot++) {
        for (uint8_t pin = 1; pin <= 4; pin++) {
            assert_eq(expected[slot & 3U][pin - 1U], pci_swizzle_intx_pin(pin, slot));
        }
    }
}

TEST_FUNC(test_two_level_bridge_hierarchy_and_bme)
{
    p2_reset_env(false);

    /* Root Port 00:02.0 (sec=1, sub=2) */
    struct p2_fake_dev *rp = p2_add_dev(0, 2, 0, 0x1b36, 0x000c, 0x01, 0x060400);
    rp->dwords[0x18 / 4] = (2U << 16) | (1U << 8) | 0U;

    /* Downstream Switch Bridge 01:00.0 (sec=2, sub=2) */
    struct p2_fake_dev *sw = p2_add_dev(1, 0, 0, 0x1b36, 0x000d, 0x01, 0x060400);
    sw->dwords[0x18 / 4] = (2U << 16) | (2U << 8) | 1U;

    /* Endpoint 02:01.0 behind two bridges */
    struct p2_fake_dev *ep = p2_add_dev(2, 1, 0, 0x1af4, 0x1041, 0x00, 0x020000);

    assert_eq(0, pci_enumerate());
    assert_eq(3U, pci_device_count());

    struct pci_device *d_rp = pci_device_lookup(0, 0, 2, 0);
    struct pci_device *d_sw = pci_device_lookup(0, 1, 0, 0);
    struct pci_device *d_ep = pci_device_lookup(0, 2, 1, 0);
    assert_true(d_rp != NULL && d_sw != NULL && d_ep != NULL);

    assert_true(d_rp->parent_bridge == NULL);
    assert_true(d_rp->dev.parent == NULL);
    assert_eq(1U, d_rp->header_type);
    assert_eq(1U, d_rp->secondary_bus);
    assert_eq(2U, d_rp->subordinate_bus);

    assert_true(d_sw->parent_bridge == d_rp);
    assert_true(d_sw->dev.parent == &d_rp->dev);
    assert_eq(1U, d_sw->header_type);
    assert_eq(2U, d_sw->secondary_bus);
    assert_eq(2U, d_sw->subordinate_bus);

    assert_true(d_ep->parent_bridge == d_sw);
    assert_true(d_ep->dev.parent == &d_sw->dev);
    assert_eq(0U, d_ep->header_type);

    /* Enabling BME on endpoint enables BME on both ancestor bridges AND preserves
     * upper 16-bit RW1C Status bits (0xABCD0000). */
    assert_eq(0, pci_set_bus_master(d_ep, true));
    assert_eq((1U << 2), rp->dwords[1] & (1U << 2));
    assert_eq((1U << 2), sw->dwords[1] & (1U << 2));
    assert_eq((1U << 2), ep->dwords[1] & (1U << 2));
    assert_eq(0xABCD0000U, rp->dwords[1] & 0xFFFF0000U);
    assert_eq(0xABCD0000U, sw->dwords[1] & 0xFFFF0000U);
    assert_eq(0xABCD0000U, ep->dwords[1] & 0xFFFF0000U);
    assert_eq(1U, rp->cmd_write_count);
    assert_eq(1U, sw->cmd_write_count);

    /* Second enable skips redundant ancestor writes because BME is already set */
    assert_eq(0, pci_set_bus_master(d_ep, true));
    assert_eq(1U, rp->cmd_write_count);
    assert_eq(1U, sw->cmd_write_count);

    /* Disabling BME on endpoint clears ONLY endpoint BME, leaving bridges enabled */
    assert_eq(0, pci_set_bus_master(d_ep, false));
    assert_eq(0U, ep->dwords[1] & (1U << 2));
    assert_eq((1U << 2), rp->dwords[1] & (1U << 2));
    assert_eq((1U << 2), sw->dwords[1] & (1U << 2));
    assert_eq(0xABCD0000U, ep->dwords[1] & 0xFFFF0000U);

    /* Ancestor write failure aborts before enabling child BME */
    rp->dwords[1] &= ~(1U << 2);
    rp->fail_write_cmd = true;
    assert_eq(-EIO, pci_set_bus_master(d_ep, true));
    assert_eq(0U, ep->dwords[1] & (1U << 2));
    rp->fail_write_cmd = false;

    /* Cycle detection in parent_bridge returns -ELOOP before touching child */
    d_rp->parent_bridge = d_sw;
    assert_eq(-ELOOP, pci_set_bus_master(d_ep, true));
    assert_eq(0U, ep->dwords[1] & (1U << 2));
    d_rp->parent_bridge = NULL;
}

TEST_FUNC(test_dma_translation_core)
{
    /* Part A: NULL backend callbacks -> 1:1 identity */
    p2_reset_env(false);
    p2_add_dev(0, 1, 0, 0x1af4, 0x1041, 0x00, 0x020000);
    assert_eq(0, pci_enumerate());
    struct pci_device *pdev = pci_device_lookup(0, 0, 1, 0);
    assert_true(pdev != NULL);

    uint64_t out = 0;
    assert_eq(0, pci_dma_translate(pdev, 0x40000000ULL, 4096ULL, &out));
    assert_eq(0x40000000ULL, out);
    assert_eq(0, pci_dma_to_phys(pdev, 0x40000000ULL, 4096ULL, &out));
    assert_eq(0x40000000ULL, out);

    /* Argument & overflow validation */
    assert_eq(-EINVAL, pci_dma_translate(NULL, 0x1000ULL, 4096ULL, &out));
    assert_eq(-EINVAL, pci_dma_translate(pdev, 0x1000ULL, 0ULL, &out));
    assert_eq(-EINVAL, pci_dma_translate(pdev, 0x1000ULL, 4096ULL, NULL));
    assert_eq(-EOVERFLOW, pci_dma_translate(pdev, UINT64_MAX - 10ULL, 20ULL, &out));
    assert_eq(-EOVERFLOW, pci_dma_to_phys(pdev, UINT64_MAX - 10ULL, 20ULL, &out));

    /* Part B: Non-identity RPi5-style offset + second window */
    p2_reset_env(true);
    p2_s_dma_wins[0] = (struct p2_fake_dma_window){
        .pci_base = 0x1000000000ULL,
        .cpu_base = 0x0000000000ULL,
        .size     = 0x0100000000ULL, /* 4 GiB */
    };
    p2_s_dma_wins[1] = (struct p2_fake_dma_window){
        .pci_base = 0x2000000000ULL,
        .cpu_base = 0x0200000000ULL,
        .size     = 0x0080000000ULL, /* 2 GiB */
    };
    p2_s_dma_win_count = 2;

    p2_add_dev(0, 1, 0, 0x1af4, 0x1041, 0x00, 0x020000);
    assert_eq(0, pci_enumerate());
    pdev = pci_device_lookup(0, 0, 1, 0);
    assert_true(pdev != NULL);

    assert_eq(0, pci_dma_translate(pdev, 0x00123000ULL, 4096ULL, &out));
    assert_eq(0x1000123000ULL, out);
    assert_eq(0, pci_dma_to_phys(pdev, 0x1000123000ULL, 4096ULL, &out));
    assert_eq(0x00123000ULL, out);

    /* Second window */
    assert_eq(0, pci_dma_translate(pdev, 0x0200400000ULL, 4096ULL, &out));
    assert_eq(0x2000400000ULL, out);
    assert_eq(0, pci_dma_to_phys(pdev, 0x2000400000ULL, 4096ULL, &out));
    assert_eq(0x0200400000ULL, out);

    /* Fail-closed out-of-range */
    assert_eq(-ERANGE, pci_dma_translate(pdev, 0x0150000000ULL, 4096ULL, &out));
    assert_eq(-ERANGE, pci_dma_translate(pdev, 0x00FFFFF800ULL, 4096ULL, &out));
    assert_eq(-ERANGE, pci_dma_to_phys(pdev, 0x0000123000ULL, 4096ULL, &out));

    /* Missing backend */
    p2_s_active_backend = NULL;
    assert_eq(BUS_UNAVAILABLE, pci_dma_translate(pdev, 0x1000ULL, 4096ULL, &out));
    assert_eq(BUS_UNAVAILABLE, pci_dma_to_phys(pdev, 0x1000ULL, 4096ULL, &out));
    p2_s_active_backend = &p2_s_backend;
}


/* ── Aggregated from test_pci_msi_core.c ── */
/* hosttests/cases/test_pci_msi_core.c — Cross-arch PCI MSI / MSI-X core unit tests */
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
/* ── Fake PCI Config Space Backend ───────────────────────────────── */
static uint32_t s_cfg[64]; /* 256 bytes = 64 dwords */
static uint32_t s_last_cmd_written = 0xFFFFFFFFU;
static int      s_cfg_write_fail_at = -1;
static int      s_cfg_write_count = 0;

static void cfg_reset(void)
{
    s_use_msi_backend = 1;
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

static void msi_setup(void)
{
    s_use_msi_backend = 1;
    s_kmalloc_live = 0;
    msi_s_active_backend = &s_mock_pci_backend;
}
static void msi_teardown(void)
{
    s_use_msi_backend = 0;
}

TEST_FUNC(test_unmapped_io_bar_does_not_fail_device)
{
    reset_env(4093, true, true);
    add_root(0, 0);
    /* AArch64-like platform: MMIO32 only, no legacy I/O window. */
    add_range(0, PCI_SPACE_MMIO32, 0x30000000ULL, 0x30000000ULL, 0x50000000ULL);

    /* RTL8126 shape: BAR0 = I/O @ 0x1000, BAR2 = 32-bit MMIO @ 0x38000000. */
    struct fake_dev *d = add_dev(0, 0, 1, 0, 0x10ec, 0x8126, 0x020000, 0);
    d->dwords[4] = 0x00001001U; /* BAR0 I/O */
    d->dwords[5] = 0x00000000U; /* BAR1 unused */
    d->dwords[6] = 0x38000000U; /* BAR2 MMIO32 */

    assert_eq(0, pci_enumerate());
    struct pci_device *pdev = pci_device_lookup(0, 0, 1, 0);
    assert_not_null(pdev);
    assert_false(pdev->enum_error);
    assert_eq(DEV_DISCOVERED, pdev->dev.state);
    assert_false(pdev->bars[0].valid);
    assert_eq(PCI_BAR_NONE, pdev->bars[0].kind);
    assert_true(pdev->bars[2].valid);
    assert_eq(PCI_BAR_MMIO32, pdev->bars[2].kind);
    assert_eq(0x38000000ULL, pdev->bars[2].address);
}

HOST_CASE(pci_ext_cfg, test_legacy_vs_ecam_config_limits, NULL, test_legacy_vs_ecam_config_limits, NULL)
HOST_CASE(pci_ext_cfg, test_unprogrammed_mmio_bars_and_bar5_64bit, NULL, test_unprogrammed_mmio_bars_and_bar5_64bit, NULL)
HOST_CASE(pci_ext_cfg, test_mmio64_below_4g_fallback_and_translation, NULL, test_mmio64_below_4g_fallback_and_translation, NULL)
HOST_CASE(pci_ext_cfg, test_non_identity_mmio32_above_4g_and_bridge_bus_range, NULL, test_non_identity_mmio32_above_4g_and_bridge_bus_range, NULL)
HOST_CASE(pci_ext_cfg, test_swizzle_table, NULL, test_swizzle_table, NULL)
HOST_CASE(pci_ext_cfg, test_two_level_bridge_hierarchy_and_bme, NULL, test_two_level_bridge_hierarchy_and_bme, NULL)
HOST_CASE(pci_ext_cfg, test_dma_translation_core, NULL, test_dma_translation_core, NULL)
HOST_CASE(pci_ext_cfg, test_unmapped_io_bar_does_not_fail_device, NULL, test_unmapped_io_bar_does_not_fail_device, NULL)

HOST_CASE(pci_ext_cfg, test_cap_discovery_and_guards, msi_setup, test_cap_discovery_and_guards, msi_teardown)
HOST_CASE(pci_ext_cfg, test_msix_lifecycle_and_ordering, msi_setup, test_msix_lifecycle_and_ordering, msi_teardown)
HOST_CASE(pci_ext_cfg, test_msi_pvm_and_32bit_overflow, msi_setup, test_msi_pvm_and_32bit_overflow, msi_teardown)
HOST_CASE(pci_ext_cfg, test_msi_non_pvm_and_contig_validation, msi_setup, test_msi_non_pvm_and_contig_validation, msi_teardown)
HOST_CASE(pci_ext_cfg, test_fallback_rollback_and_interrupts_disable, msi_setup, test_fallback_rollback_and_interrupts_disable, msi_teardown)

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
