/* @os01-test
 * id: test_pci_phase2_bridge_dma
 * layer: host
 * subsystem: drivers
 * timing: strict
 * tier: pr
 * link: pci-extended-config
 * scenarios: [drivers.pci.phase2_bridge_dma]
 */
/* hosttests/cases/test_pci_phase2_bridge_dma.c — PCIe Phase 2 bridge hierarchy,
 * INTx swizzle, ancestor BME propagation, and DMA translation core unit tests. */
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

void *kmalloc(size_t size)
{
    return malloc(size ? size : 1);
}

size_t kfree(void *ptr)
{
    free(ptr);
    return 1;
}

#define MAX_FAKE_DEVS 16

struct fake_dev {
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

static struct fake_dev s_devs[MAX_FAKE_DEVS];
static unsigned int s_dev_count = 0;

struct fake_dma_window {
    uint64_t pci_base;
    uint64_t cpu_base;
    uint64_t size;
};

static struct fake_dma_window s_dma_wins[4];
static unsigned int s_dma_win_count = 0;
static bool s_use_dma_callbacks = false;

static struct pci_root s_roots[1] = { { .domain = 0, .bus = 0 } };
static struct pci_backend s_backend;
static const struct pci_backend *s_active_backend = &s_backend;

static struct fake_dev *find_dev(uint16_t domain, uint8_t bus, uint8_t slot, uint8_t fn)
{
    for (unsigned int i = 0; i < s_dev_count; i++) {
        if (s_devs[i].present &&
            s_devs[i].domain == domain &&
            s_devs[i].bus == bus &&
            s_devs[i].slot == slot &&
            s_devs[i].fn == fn) {
            return &s_devs[i];
        }
    }
    return NULL;
}

static struct fake_dev *add_dev(uint8_t bus, uint8_t slot, uint8_t fn,
                                uint16_t vendor, uint16_t device,
                                uint8_t hdr_type, uint32_t class_code)
{
    struct fake_dev *d = &s_devs[s_dev_count++];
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

static int mock_read32(uint16_t domain, uint8_t bus, uint8_t slot, uint8_t fn,
                       uint16_t offset, uint32_t *out, enum pci_error_scope *scope)
{
    if (scope) *scope = PCI_ERROR_FUNCTION;
    if ((offset & 3U) != 0 || offset >= 256U) return -EINVAL;
    struct fake_dev *d = find_dev(domain, bus, slot, fn);
    if (!d) {
        *out = 0xFFFFFFFFU;
        return 0;
    }
    *out = d->dwords[offset / 4U];
    return 0;
}

static int mock_write32(uint16_t domain, uint8_t bus, uint8_t slot, uint8_t fn,
                        uint16_t offset, uint32_t value, enum pci_error_scope *scope)
{
    if (scope) *scope = PCI_ERROR_FUNCTION;
    if ((offset & 3U) != 0 || offset >= 256U) return -EINVAL;
    struct fake_dev *d = find_dev(domain, bus, slot, fn);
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

static int mock_translate_dma(uint16_t domain, uint64_t cpu_phys, uint64_t size,
                              uint64_t *out_dma)
{
    (void)domain;
    if (s_dma_win_count == 0) {
        *out_dma = cpu_phys;
        return 0;
    }
    for (unsigned int i = 0; i < s_dma_win_count; i++) {
        const struct fake_dma_window *w = &s_dma_wins[i];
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

static int mock_translate_dma_to_cpu(uint16_t domain, uint64_t dma_addr, uint64_t size,
                                     uint64_t *out_cpu)
{
    (void)domain;
    if (s_dma_win_count == 0) {
        *out_cpu = dma_addr;
        return 0;
    }
    for (unsigned int i = 0; i < s_dma_win_count; i++) {
        const struct fake_dma_window *w = &s_dma_wins[i];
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

const struct pci_backend *arch_pci_backend(void)
{
    return s_active_backend;
}

bool arch_pci_device_ready(const struct pci_device *pdev)
{
    (void)pdev;
    return true;
}

static void reset_env(bool with_dma_cbs)
{
    pci_core_reset_for_test();
    device_core_reset_for_test();
    memset(s_devs, 0, sizeof(s_devs));
    s_dev_count = 0;
    memset(s_dma_wins, 0, sizeof(s_dma_wins));
    s_dma_win_count = 0;
    s_use_dma_callbacks = with_dma_cbs;

    memset(&s_backend, 0, sizeof(s_backend));
    s_backend.roots = s_roots;
    s_backend.root_count = 1;
    s_backend.read32 = mock_read32;
    s_backend.write32 = mock_write32;
    if (with_dma_cbs) {
        s_backend.translate_dma = mock_translate_dma;
        s_backend.translate_dma_to_cpu = mock_translate_dma_to_cpu;
    }
    s_active_backend = &s_backend;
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
    reset_env(false);

    /* Root Port 00:02.0 (sec=1, sub=2) */
    struct fake_dev *rp = add_dev(0, 2, 0, 0x1b36, 0x000c, 0x01, 0x060400);
    rp->dwords[0x18 / 4] = (2U << 16) | (1U << 8) | 0U;

    /* Downstream Switch Bridge 01:00.0 (sec=2, sub=2) */
    struct fake_dev *sw = add_dev(1, 0, 0, 0x1b36, 0x000d, 0x01, 0x060400);
    sw->dwords[0x18 / 4] = (2U << 16) | (2U << 8) | 1U;

    /* Endpoint 02:01.0 behind two bridges */
    struct fake_dev *ep = add_dev(2, 1, 0, 0x1af4, 0x1041, 0x00, 0x020000);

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
    reset_env(false);
    add_dev(0, 1, 0, 0x1af4, 0x1041, 0x00, 0x020000);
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
    reset_env(true);
    s_dma_wins[0] = (struct fake_dma_window){
        .pci_base = 0x1000000000ULL,
        .cpu_base = 0x0000000000ULL,
        .size     = 0x0100000000ULL, /* 4 GiB */
    };
    s_dma_wins[1] = (struct fake_dma_window){
        .pci_base = 0x2000000000ULL,
        .cpu_base = 0x0200000000ULL,
        .size     = 0x0080000000ULL, /* 2 GiB */
    };
    s_dma_win_count = 2;

    add_dev(0, 1, 0, 0x1af4, 0x1041, 0x00, 0x020000);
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
    s_active_backend = NULL;
    assert_eq(BUS_UNAVAILABLE, pci_dma_translate(pdev, 0x1000ULL, 4096ULL, &out));
    assert_eq(BUS_UNAVAILABLE, pci_dma_to_phys(pdev, 0x1000ULL, 4096ULL, &out));
    s_active_backend = &s_backend;
}

TEST_LIST_BEGIN
    TEST_ENTRY(test_swizzle_table),
    TEST_ENTRY(test_two_level_bridge_hierarchy_and_bme),
    TEST_ENTRY(test_dma_translation_core),
TEST_LIST_END

TEST_MAIN()
