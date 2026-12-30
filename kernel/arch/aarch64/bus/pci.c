/* kernel/arch/aarch64/bus/pci.c — AArch64 PCIe ECAM MMIO pre-mapping & PCI backend */
#include <arch/pci.h>
#include <acpi/acpi_core.h>
#include <bus/pci/pci.h>
#include <arch/aarch64/pcie.h>
#include <arch/aarch64/rp1_pcie.h>
#include <arch/aarch64/boot_ext.h>
#include <arch/aarch64/boot_mmio.h>
#include <arch/aarch64/page_table.h>
#include <arch/aarch64/boot_direct_map.h>
#include <arch/aarch64/uefi_memory_map.h>
#include <arch/aarch64/handoff_layout.h>
#include <arch/aarch64/boot_layout.h>
#include <core/bootinfo.h>
#include <arch/boot.h>
#include <arch/mmu.h>
#include <memory/pmm.h>
#include <memory/slab.h>
#include <device/device.h>
#include <log/log.h>
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

extern bool dtb_is_qemu_virt(void) __attribute__((weak));

static struct aarch64_pcie_root_desc s_ready_roots[AARCH64_PCIE_MAX_ROOTS];
static struct pci_root s_pci_roots[AARCH64_PCIE_MAX_ROOTS];
static uint32_t s_ready_root_count = 0U;

static const struct aarch64_rp1_irq_platform *s_rp1_plat = NULL;
static aarch64_rp1_cfg_read32_fn s_rp1_cfg_read32 = NULL;
static aarch64_rp1_cfg_write32_fn s_rp1_cfg_write32 = NULL;
static uint16_t s_rp1_domain = 0U;

static bool s_pci_allowlist_active = false;
static uint32_t s_pci_allowlist_count = 0U;
static struct boot_pci_bdf s_pci_allowlist[BOOT_PCI_ALLOWLIST_MAX];

static bool pci_bdf_in_allowlist(uint16_t domain, uint8_t bus, uint8_t slot, uint8_t fn)
{
    for (uint32_t i = 0U; i < s_pci_allowlist_count; i++) {
        if (s_pci_allowlist[i].domain == domain &&
            s_pci_allowlist[i].bus == bus &&
            s_pci_allowlist[i].slot == slot &&
            s_pci_allowlist[i].fn == fn) {
            return true;
        }
    }
    return false;
}

#define AARCH64_PCIE_MAX_XHCI 4U
#define AARCH64_XHCI_BAR0_SIZE 0x4000ULL

/* Shared record for one BAR pre-mapped during Stage-3 PCIe preparation
 * (xHCI BAR0, Bochs BAR0, TC956x BARs).  Field identities match the
 * generic enumeration (kernel/bus/pci/core.c):
 *   - pci_addr  raw PCI bus address decoded from config space — the
 *               value the generic sizing path compares (raw_pci_addr);
 *   - cpu_pa    translated CPU physical address (identity on QEMU
 *               virt, not in general);
 *   - bar_size  full BAR size measured/validated at Stage 3;
 *   - map_size  span actually pre-mapped (may be capped / 2 MiB
 *               rounded below bar_size).
 * Device probes must match by BDF + bar_idx + pci_addr (i.e.
 * pdev->bars[idx].bus_address), never by the translated
 * pdev->bars[idx].address. */
struct aarch64_pci_bar_window {
    bool valid;
    uint16_t domain;
    uint8_t bus;
    uint8_t slot;
    uint8_t fn;
    uint8_t bar_idx;
    uint64_t pci_addr;
    uint64_t cpu_pa;
    uint64_t bar_size;
    uint64_t map_size;
};

static struct aarch64_pci_bar_window s_xhci_bar0_windows[AARCH64_PCIE_MAX_XHCI];
static uint32_t s_xhci_bar0_count = 0U;
static struct aarch64_pci_bar_window s_bochs_bar0_window;

#define AARCH64_PCIE_MAX_TC956X_BARS 16U
#define AARCH64_TC956X_VENDOR_ID     0x1179U
#define AARCH64_TC956X_DEVICE_ID     0x0220U
#define AARCH64_TC956X_BAR_MAX_MAP   (16ULL * 1024ULL * 1024ULL)

static struct aarch64_pci_bar_window s_tc956x_bar_windows[AARCH64_PCIE_MAX_TC956X_BARS];
static uint32_t s_tc956x_bar_count = 0U;

#define AARCH64_PCIE_MAX_RTL8126_BARS 16U
#define AARCH64_RTL8126_VENDOR_ID     0x10ECU
#define AARCH64_RTL8126_DEVICE_ID     0x8126U
#define AARCH64_RTL8126_BAR2_FALLBACK 0x10000ULL /* 64 KiB MAC MMIO */
#define AARCH64_RTL8126_BAR4_FALLBACK 0x4000ULL  /* 16 KiB MSI-X Table/PBA */
#define AARCH64_RTL8126_BAR_MAX_MAP   (16ULL * 1024ULL * 1024ULL)

static struct aarch64_pci_bar_window s_rtl8126_bar_windows[AARCH64_PCIE_MAX_RTL8126_BARS];
static uint32_t s_rtl8126_bar_count = 0U;

#define AARCH64_PCIE_MAX_VIRTIO_BARS 16U
#define AARCH64_VIRTIO_VENDOR_ID     0x1AF4U
#define AARCH64_VIRTIO_DEV_MIN       0x1040U
#define AARCH64_VIRTIO_DEV_MAX       0x107FU
#define AARCH64_VIRTIO_BAR_MAX_MAP   (16ULL * 1024ULL * 1024ULL)

static struct aarch64_pci_bar_window s_virtio_pci_bar_windows[AARCH64_PCIE_MAX_VIRTIO_BARS];
static uint32_t s_virtio_pci_bar_count = 0U;

/* Exact-match a pre-mapped BAR window by BDF + BAR index + raw PCI bus
 * address.  Single matcher for every consumer (prepared-bar-size
 * queries, device-probe lookups) so the record identities cannot drift
 * apart again. */
static const struct aarch64_pci_bar_window *pci_bar_window_match(
    const struct aarch64_pci_bar_window *table, uint32_t count,
    uint16_t domain, uint8_t bus, uint8_t slot, uint8_t fn,
    unsigned int bar_idx, uint64_t pci_addr)
{
    for (uint32_t i = 0U; i < count; i++) {
        const struct aarch64_pci_bar_window *win = &table[i];
        if (win->valid &&
            win->domain == domain &&
            win->bus == bus &&
            win->slot == slot &&
            win->fn == fn &&
            (unsigned int)win->bar_idx == bar_idx &&
            win->pci_addr == pci_addr) {
            return win;
        }
    }
    return NULL;
}

#define GICV2M_MSI_TYPER     0x008ULL
#define GICV2M_MSI_SETSPI_NS 0x040ULL

static bool s_v2m_ready = false;
static uint64_t s_v2m_base = 0ULL;
static uint32_t s_v2m_phandle = 0U;
static uint32_t s_v2m_base_spi = 0U;
static uint32_t s_v2m_num_spis = 0U;

#if defined(__aarch64__) && !defined(AARCH64_PCIE_HOST_TEST)
static inline uint32_t aarch64_pcie_mmio_read32(uintptr_t va)
{
    uint32_t val = 0U;
    __asm__ __volatile__("ldr %w0, [%1]\n\tdsb ld" : "=r"(val) : "r"(va) : "memory");
    return val;
}

static inline void aarch64_pcie_mmio_write32(uintptr_t va, uint32_t val)
{
    __asm__ __volatile__("str %w0, [%1]\n\tdsb st" :: "r"(val), "r"(va) : "memory");
}

static inline void aarch64_pcie_dsb_sy_isb(void)
{
    __asm__ __volatile__("dsb sy\n\tisb" ::: "memory");
}
#else
static inline uint32_t aarch64_pcie_mmio_read32(uintptr_t va)
{
    uint32_t val = *(const volatile uint32_t *)va;
    __asm__ __volatile__("" ::: "memory");
    return val;
}

static inline void aarch64_pcie_mmio_write32(uintptr_t va, uint32_t val)
{
    *(volatile uint32_t *)va = val;
    __asm__ __volatile__("" ::: "memory");
}

static inline void aarch64_pcie_dsb_sy_isb(void)
{
    __asm__ __volatile__("" ::: "memory");
}
#endif

static const struct aarch64_pcie_root_desc *find_ready_root_domain(uint16_t domain)
{
    for (uint32_t i = 0U; i < s_ready_root_count; i++) {
        if (s_ready_roots[i].valid && s_ready_roots[i].domain == domain) {
            return &s_ready_roots[i];
        }
    }
    return NULL;
}

static const struct aarch64_pcie_root_desc *find_ready_root(uint16_t domain, uint8_t bus)
{
    for (uint32_t i = 0U; i < s_ready_root_count; i++) {
        if (s_ready_roots[i].valid &&
            s_ready_roots[i].domain == domain &&
            bus >= s_ready_roots[i].bus_start &&
            bus <= s_ready_roots[i].bus_end) {
            return &s_ready_roots[i];
        }
    }
    return NULL;
}

static int aarch64_pci_read32(uint16_t domain, uint8_t bus, uint8_t slot, uint8_t fn,
                              uint16_t offset, uint32_t *out, enum pci_error_scope *scope)
{
    if (scope) {
        *scope = PCI_ERROR_FUNCTION;
    }
    const struct aarch64_pcie_root_desc *r = find_ready_root(domain, bus);
    if (!r) {
        if (!find_ready_root_domain(domain)) {
            if (scope) {
                *scope = PCI_ERROR_ROOT;
            }
            return -ENODEV;
        }
        return -EINVAL;
    }
    if (!out || slot >= 32U || fn >= 8U || (offset & 3U) != 0U || offset > 4092U) {
        return -EINVAL;
    }
    if (s_pci_allowlist_active && !pci_bdf_in_allowlist(domain, bus, slot, fn)) {
        *out = 0xFFFFFFFFU;
        return 0;
    }

    if (r->kind == AARCH64_PCIE_CTRL_BCM2712) {
        if (!s_rp1_plat || !s_rp1_plat->valid || !s_rp1_cfg_read32) {
            if (scope) {
                *scope = PCI_ERROR_ROOT;
            }
            return -ENODEV;
        }
        if (bus != s_rp1_plat->endpoint.bus ||
            slot != s_rp1_plat->endpoint.device ||
            fn != s_rp1_plat->endpoint.function) {
            *out = 0xFFFFFFFFU;
            return 0;
        }
        return s_rp1_cfg_read32(s_rp1_plat, offset, out);
    }

    uint64_t ecam_off = ((uint64_t)(bus - r->bus_start) << 20)
                      | ((uint64_t)slot << 15)
                      | ((uint64_t)fn << 12)
                      | (uint64_t)offset;
    uintptr_t va = (uintptr_t)(ARCH_PAGE_OFFSET + r->reg_cpu_base + ecam_off);
    *out = aarch64_pcie_mmio_read32(va);
    return 0;
}

static int aarch64_pci_write32(uint16_t domain, uint8_t bus, uint8_t slot, uint8_t fn,
                               uint16_t offset, uint32_t value, enum pci_error_scope *scope)
{
    if (scope) {
        *scope = PCI_ERROR_FUNCTION;
    }
    const struct aarch64_pcie_root_desc *r = find_ready_root(domain, bus);
    if (!r) {
        if (!find_ready_root_domain(domain)) {
            if (scope) {
                *scope = PCI_ERROR_ROOT;
            }
            return -ENODEV;
        }
        return -EINVAL;
    }
    if (slot >= 32U || fn >= 8U || (offset & 3U) != 0U || offset > 4092U) {
        return -EINVAL;
    }
    if (s_pci_allowlist_active && !pci_bdf_in_allowlist(domain, bus, slot, fn)) {
        return 0;
    }

    if (r->kind == AARCH64_PCIE_CTRL_BCM2712) {
        if (!s_rp1_plat || !s_rp1_plat->valid || !s_rp1_cfg_write32) {
            if (scope) {
                *scope = PCI_ERROR_ROOT;
            }
            return -ENODEV;
        }
        if (bus != s_rp1_plat->endpoint.bus ||
            slot != s_rp1_plat->endpoint.device ||
            fn != s_rp1_plat->endpoint.function) {
            return 0;
        }
        return s_rp1_cfg_write32(s_rp1_plat, offset, value);
    }

    uint64_t ecam_off = ((uint64_t)(bus - r->bus_start) << 20)
                      | ((uint64_t)slot << 15)
                      | ((uint64_t)fn << 12)
                      | (uint64_t)offset;
    uintptr_t va = (uintptr_t)(ARCH_PAGE_OFFSET + r->reg_cpu_base + ecam_off);
    aarch64_pcie_mmio_write32(va, value);
    return 0;
}

static int aarch64_pci_route_gsi(const struct pci_device *pdev, uint32_t *out)
{
    if (!pdev || !out) {
        return -EINVAL;
    }
    const struct aarch64_pcie_root_desc *r = find_ready_root(pdev->domain, pdev->bus);
    if (!r) {
        r = find_ready_root_domain(pdev->domain);
    }
    if (!r) {
        return -ENODEV;
    }
    if ((!r->has_int_map || r->int_map_count == 0U) && !acpi_aml_available()) {
        return -ENOTSUP;
    }
    enum pci_error_scope scope = PCI_ERROR_FUNCTION;
    uint32_t reg = 0U;
    int rc = aarch64_pci_read32(pdev->domain, pdev->bus, pdev->slot, pdev->fn,
                                0x3C, &reg, &scope);
    if (rc != 0) {
        return rc;
    }

    uint8_t int_pin = (uint8_t)((reg >> 8) & 0xFFU);
    if (int_pin == 0U || int_pin > 4U) {
        return -ENOTSUP;
    }

    const struct pci_device *cur = pdev;
    uint8_t pin = int_pin;
    uint32_t steps = 0U;
    while (cur->bus != r->bus_start && cur->parent_bridge != NULL) {
        if (++steps > PCI_MAX_BRIDGE_DEPTH) {
            return -ELOOP;
        }
        pin = pci_swizzle_intx_pin(pin, cur->slot);
        if (pin == 0U) {
            return -EINVAL;
        }
        cur = cur->parent_bridge;
    }

    if (!r->has_int_map || r->int_map_count == 0U) {
        return acpi_prt_route_gsi(pdev->domain, cur->bus, cur->slot, pin, out);
    }

    uint32_t phys_hi = ((uint32_t)cur->bus << 16)
                     | ((uint32_t)cur->slot << 11)
                     | ((uint32_t)cur->fn << 8);
    uint32_t masked_hi = phys_hi & r->int_map_mask[0];
    uint32_t masked_pin = (uint32_t)pin & r->int_map_mask[3];

    for (uint8_t i = 0U; i < r->int_map_count; i++) {
        const struct aarch64_pcie_intmap_entry *e = &r->int_map[i];
        if (e->addr_hi == masked_hi && e->int_pin == masked_pin) {
            *out = e->gic_intid;
            return 0;
        }
    }
    return -ENOENT;
}

static bool pcie_range_contains(uint64_t win_base, uint64_t win_size,
                                uint64_t addr, uint64_t length,
                                uint64_t *out_off)
{
    if (win_size == 0ULL || addr < win_base) {
        return false;
    }
    uint64_t off = addr - win_base;
    if (off >= win_size || length > win_size - off) {
        return false;
    }
    if (out_off) {
        *out_off = off;
    }
    return true;
}

static int aarch64_pci_translate_resource(uint16_t domain, uint8_t space,
                                          uint64_t pci_addr, uint64_t size,
                                          uint64_t *out_cpu_addr)
{
    if (!out_cpu_addr) {
        return -EINVAL;
    }
    if (!find_ready_root_domain(domain)) {
        return -ENODEV;
    }
    if (size > 0ULL && pci_addr > UINT64_MAX - size) {
        return -EOVERFLOW;
    }

    for (uint32_t idx = 0U; idx < s_ready_root_count; idx++) {
        const struct aarch64_pcie_root_desc *r = &s_ready_roots[idx];
        if (!r->valid || r->domain != domain) {
            continue;
        }
        for (uint8_t i = 0U; i < r->range_count; i++) {
            const struct aarch64_pcie_range *rng = &r->ranges[i];
            uint64_t off = 0ULL;
            if (rng->space != space ||
                !pcie_range_contains(rng->pci_base, rng->size, pci_addr, size, &off)) {
                continue;
            }
            *out_cpu_addr = rng->cpu_base + off;
            return 0;
        }
    }
    return -ENOENT;
}

static int aarch64_pci_translate_dma(uint16_t domain, uint64_t cpu_phys,
                                     uint64_t size, uint64_t *out_dma_addr)
{
    if (!out_dma_addr || size == 0ULL) {
        return -EINVAL;
    }
    if (cpu_phys > UINT64_MAX - size) {
        return -EOVERFLOW;
    }
    if (!find_ready_root_domain(domain)) {
        return -ENODEV;
    }
    bool any_dma_ranges = false;
    for (uint32_t idx = 0U; idx < s_ready_root_count; idx++) {
        const struct aarch64_pcie_root_desc *r = &s_ready_roots[idx];
        if (!r->valid || r->domain != domain || !r->has_dma_ranges) {
            continue;
        }
        any_dma_ranges = true;
        for (uint8_t i = 0U; i < r->dma_range_count; i++) {
            const struct aarch64_pcie_dma_range *rng = &r->dma_ranges[i];
            uint64_t off = 0ULL;
            if (!pcie_range_contains(rng->cpu_base, rng->size, cpu_phys, size, &off)) {
                continue;
            }
            if (rng->pci_base > UINT64_MAX - off) {
                return -EOVERFLOW;
            }
            uint64_t dma_addr = rng->pci_base + off;
            if (size > UINT64_MAX - dma_addr) {
                return -EOVERFLOW;
            }
            *out_dma_addr = dma_addr;
            return 0;
        }
    }
    if (!any_dma_ranges) {
        *out_dma_addr = cpu_phys;
        return 0;
    }
    return -ERANGE;
}

static int aarch64_pci_translate_dma_to_cpu(uint16_t domain, uint64_t dma_addr,
                                            uint64_t size, uint64_t *out_cpu_phys)
{
    if (!out_cpu_phys || size == 0ULL) {
        return -EINVAL;
    }
    if (dma_addr > UINT64_MAX - size) {
        return -EOVERFLOW;
    }
    if (!find_ready_root_domain(domain)) {
        return -ENODEV;
    }
    bool any_dma_ranges = false;
    for (uint32_t idx = 0U; idx < s_ready_root_count; idx++) {
        const struct aarch64_pcie_root_desc *r = &s_ready_roots[idx];
        if (!r->valid || r->domain != domain || !r->has_dma_ranges) {
            continue;
        }
        any_dma_ranges = true;
        for (uint8_t i = 0U; i < r->dma_range_count; i++) {
            const struct aarch64_pcie_dma_range *rng = &r->dma_ranges[i];
            uint64_t off = 0ULL;
            if (!pcie_range_contains(rng->pci_base, rng->size, dma_addr, size, &off)) {
                continue;
            }
            if (rng->cpu_base > UINT64_MAX - off) {
                return -EOVERFLOW;
            }
            uint64_t cpu_pa = rng->cpu_base + off;
            if (size > UINT64_MAX - cpu_pa) {
                return -EOVERFLOW;
            }
            *out_cpu_phys = cpu_pa;
            return 0;
        }
    }
    if (!any_dma_ranges) {
        *out_cpu_phys = dma_addr;
        return 0;
    }
    return -ERANGE;
}

static int aarch64_pci_map_mmio(uint16_t domain, uint64_t cpu_phys, uint64_t length, void **out_virt)
{
    if (!out_virt || length == 0ULL) {
        return -EINVAL;
    }
    *out_virt = NULL;
    if (cpu_phys > UINT64_MAX - length) {
        return -EINVAL;
    }

    const struct aarch64_pcie_root_desc *r = find_ready_root_domain(domain);
    if (!r) {
        return -ENODEV;
    }

    for (uint32_t idx = 0U; idx < s_ready_root_count; idx++) {
        const struct aarch64_pcie_root_desc *root = &s_ready_roots[idx];
        if (!root->valid || root->domain != domain) {
            continue;
        }
        for (uint8_t i = 0U; i < root->range_count; i++) {
            const struct aarch64_pcie_range *rng = &root->ranges[i];
            if (!rng->mapped) {
                continue;
            }
            if (pcie_range_contains(rng->cpu_base, rng->size, cpu_phys, length, NULL)) {
                *out_virt = (void *)(uintptr_t)(ARCH_PAGE_OFFSET + cpu_phys);
                return 0;
            }
        }
    }
    for (uint32_t i = 0U; i < s_xhci_bar0_count; i++) {
        const struct aarch64_pci_bar_window *win = &s_xhci_bar0_windows[i];
        if (win->valid && win->domain == domain &&
            pcie_range_contains(win->cpu_pa, win->map_size, cpu_phys, length, NULL)) {
            *out_virt = (void *)(uintptr_t)(ARCH_PAGE_OFFSET + cpu_phys);
            return 0;
        }
    }
    if (s_bochs_bar0_window.valid && s_bochs_bar0_window.domain == domain &&
        pcie_range_contains(s_bochs_bar0_window.cpu_pa, s_bochs_bar0_window.map_size,
                            cpu_phys, length, NULL)) {
        *out_virt = (void *)(uintptr_t)(ARCH_PAGE_OFFSET + cpu_phys);
        return 0;
    }
    for (uint32_t i = 0U; i < s_tc956x_bar_count; i++) {
        const struct aarch64_pci_bar_window *win = &s_tc956x_bar_windows[i];
        if (win->valid && win->domain == domain &&
            pcie_range_contains(win->cpu_pa, win->map_size, cpu_phys, length, NULL)) {
            *out_virt = (void *)(uintptr_t)(ARCH_PAGE_OFFSET + cpu_phys);
            return 0;
        }
    }
    for (uint32_t i = 0U; i < s_rtl8126_bar_count; i++) {
        const struct aarch64_pci_bar_window *win = &s_rtl8126_bar_windows[i];
        if (win->valid && win->domain == domain &&
            pcie_range_contains(win->cpu_pa, win->map_size, cpu_phys, length, NULL)) {
            *out_virt = (void *)(uintptr_t)(ARCH_PAGE_OFFSET + cpu_phys);
            return 0;
        }
    }
    for (uint32_t i = 0U; i < s_virtio_pci_bar_count; i++) {
        const struct aarch64_pci_bar_window *win = &s_virtio_pci_bar_windows[i];
        if (win->valid && win->domain == domain &&
            pcie_range_contains(win->cpu_pa, win->map_size, cpu_phys, length, NULL)) {
            *out_virt = (void *)(uintptr_t)(ARCH_PAGE_OFFSET + cpu_phys);
            return 0;
        }
    }
    if (r->kind == AARCH64_PCIE_CTRL_BCM2712 && s_rp1_plat && s_rp1_plat->valid) {
        uint64_t off = 0ULL;
        uint64_t table_pa = s_rp1_plat->endpoint.bar0_cpu + s_rp1_plat->bar0.table_offset;
        if (s_rp1_plat->table_va && s_rp1_plat->table_span > 0U &&
            pcie_range_contains(table_pa, (uint64_t)s_rp1_plat->table_span,
                                cpu_phys, length, &off)) {
            *out_virt = (void *)(uintptr_t)(s_rp1_plat->table_va + off);
            return 0;
        }
        uint64_t pba_pa = s_rp1_plat->endpoint.bar0_cpu + s_rp1_plat->bar0.pba_offset;
        if (s_rp1_plat->pba_va && s_rp1_plat->pba_span > 0U &&
            pcie_range_contains(pba_pa, (uint64_t)s_rp1_plat->pba_span,
                                cpu_phys, length, &off)) {
            *out_virt = (void *)(uintptr_t)(s_rp1_plat->pba_va + off);
            return 0;
        }
        uint64_t apb_pa = s_rp1_plat->endpoint.bar1_cpu + AARCH64_RP1_APB_OFFSET;
        if (s_rp1_plat->apb_va && s_rp1_plat->apb_span > 0U &&
            pcie_range_contains(apb_pa, (uint64_t)s_rp1_plat->apb_span,
                                cpu_phys, length, &off)) {
            *out_virt = (void *)(uintptr_t)(s_rp1_plat->apb_va + off);
            return 0;
        }
    }
    return -ENOENT;
}

static int aarch64_pci_bus_range(uint16_t domain, uint8_t *out_bus_start, uint8_t *out_bus_end)
{
    bool found = false;
    uint8_t min_start = 255U;
    uint8_t max_end = 0U;
    for (uint32_t i = 0U; i < s_ready_root_count; i++) {
        const struct aarch64_pcie_root_desc *r = &s_ready_roots[i];
        if (!r->valid || r->domain != domain) {
            continue;
        }
        if (!found || r->bus_start < min_start) {
            min_start = r->bus_start;
        }
        if (!found || r->bus_end > max_end) {
            max_end = r->bus_end;
        }
        found = true;
    }
    if (!found) {
        return -ENODEV;
    }
    if (out_bus_start) {
        *out_bus_start = min_start;
    }
    if (out_bus_end) {
        *out_bus_end = max_end;
    }
    return 0;
}

static bool aarch64_pci_can_size_bar(struct pci_bdf bdf)
{
    if (!dtb_is_qemu_virt || !dtb_is_qemu_virt()) {
        return false;
    }
    if (s_pci_allowlist_active) {
        return false;
    }
    return find_ready_root(bdf.domain, bdf.bus) != NULL;
}

static uint64_t aarch64_pci_prepared_bar_size(struct pci_bdf bdf, unsigned int index,
                                              uint64_t raw_pci_addr)
{
    const struct aarch64_pci_bar_window *win = pci_bar_window_match(
        s_xhci_bar0_windows, s_xhci_bar0_count,
        bdf.domain, bdf.bus, bdf.slot, bdf.fn, index, raw_pci_addr);
    if (win) {
        return win->bar_size;
    }
    win = pci_bar_window_match(
        s_tc956x_bar_windows, s_tc956x_bar_count,
        bdf.domain, bdf.bus, bdf.slot, bdf.fn, index, raw_pci_addr);
    if (win) {
        return win->bar_size;
    }
    win = pci_bar_window_match(
        s_rtl8126_bar_windows, s_rtl8126_bar_count,
        bdf.domain, bdf.bus, bdf.slot, bdf.fn, index, raw_pci_addr);
    if (win) {
        return win->bar_size;
    }
    win = pci_bar_window_match(
        s_virtio_pci_bar_windows, s_virtio_pci_bar_count,
        bdf.domain, bdf.bus, bdf.slot, bdf.fn, index, raw_pci_addr);
    if (win) {
        return win->bar_size;
    }
    win = pci_bar_window_match(
        &s_bochs_bar0_window, 1U,
        bdf.domain, bdf.bus, bdf.slot, bdf.fn, index, raw_pci_addr);
    if (win) {
        return win->bar_size;
    }
    if (s_rp1_plat && s_rp1_plat->valid &&
        bdf.domain == s_rp1_domain &&
        bdf.bus == s_rp1_plat->endpoint.bus &&
        bdf.slot == s_rp1_plat->endpoint.device &&
        bdf.fn == s_rp1_plat->endpoint.function) {
        if (index == 0U && raw_pci_addr == s_rp1_plat->endpoint.bar0_pci) {
            return s_rp1_plat->bar0.bar0_size;
        }
        if ((index == 1U || index == 2U) && raw_pci_addr == s_rp1_plat->endpoint.bar1_pci) {
            return 0x400000ULL;
        }
    }
    return 0ULL;
}

static struct pci_backend s_aarch64_pci_backend = {
    .roots = s_pci_roots,
    .root_count = 0,
    .read32 = aarch64_pci_read32,
    .write32 = aarch64_pci_write32,
    .route_gsi = aarch64_pci_route_gsi,
    .max_config_offset = 4092U,
    .translate_resource = aarch64_pci_translate_resource,
    .translate_dma = aarch64_pci_translate_dma,
    .translate_dma_to_cpu = aarch64_pci_translate_dma_to_cpu,
    .bus_range = aarch64_pci_bus_range,
    .map_mmio = aarch64_pci_map_mmio,
    .can_size_bar = aarch64_pci_can_size_bar,
    .prepared_bar_size = aarch64_pci_prepared_bar_size,
};

static bool pcie_map_device_window_2m(uint16_t domain, const char *label,
                                      uint64_t base_pa, uint64_t size,
                                      const struct aarch64_boot_mmio_ctx *mmio_ctx)
{
    int rc = aarch64_boot_mmio_map(mmio_ctx, base_pa, size);
    if (rc != 0) {
        log_warn("pcie: root domain=%u %s map failed (%d)\n",
                 (unsigned int)domain, label, rc);
        return false;
    }
    return true;
}

#ifdef AARCH64_PCIE_HOST_TEST
#include <sys/mman.h>
#endif

static void pcie_prepare_xhci_bar0(const struct aarch64_pcie_root_desc *ready,
                                   const struct aarch64_boot_mmio_ctx *mmio_ctx)
{
#ifdef AARCH64_PCIE_HOST_TEST
    if (msync((void *)(uintptr_t)(ARCH_PAGE_OFFSET + ready->reg_cpu_base),
              4096U, MS_ASYNC) != 0) {
        return;
    }
#endif
    uint8_t bus = ready->bus_start;
    for (uint8_t slot = 0U; slot < 32U; slot++) {
        for (uint8_t fn = 0U; fn < 8U; fn++) {
            if (s_xhci_bar0_count >= AARCH64_PCIE_MAX_XHCI) {
                return;
            }
            uint32_t id_reg = 0U;
            if (aarch64_pci_read32(ready->domain, bus, slot, fn, 0x00U, &id_reg, NULL) != 0) {
                continue;
            }
            uint16_t vendor = (uint16_t)(id_reg & 0xFFFFU);
            uint16_t device = (uint16_t)((id_reg >> 16) & 0xFFFFU);
            if (!((vendor == 0x1b36U && device == 0x000dU) ||
                  (vendor == 0x1033U && device == 0x0194U))) {
                continue;
            }

            uint32_t class_reg = 0U;
            if (aarch64_pci_read32(ready->domain, bus, slot, fn, 0x08U, &class_reg, NULL) != 0) {
                continue;
            }
            if (((class_reg >> 8) & 0xFFFFFFU) != 0x0c0330U) {
                continue;
            }

            uint32_t bar0_lo = 0U;
            if (aarch64_pci_read32(ready->domain, bus, slot, fn, 0x10U, &bar0_lo, NULL) != 0) {
                continue;
            }
            if ((bar0_lo & 0x1U) != 0U) {
                continue;
            }

            uint8_t bar_type = (uint8_t)((bar0_lo >> 1) & 0x3U);
            uint64_t pci_addr = 0ULL;
            uint8_t space = PCI_SPACE_MMIO32;
            if (bar_type == 0x2U) {
                uint32_t bar0_hi = 0U;
                if (aarch64_pci_read32(ready->domain, bus, slot, fn, 0x14U, &bar0_hi, NULL) != 0) {
                    continue;
                }
                pci_addr = ((uint64_t)bar0_hi << 32) | (uint64_t)(bar0_lo & ~0xFULL);
                space = PCI_SPACE_MMIO64;
            } else if (bar_type == 0x0U) {
                pci_addr = (uint64_t)(bar0_lo & ~0xFULL);
                space = PCI_SPACE_MMIO32;
            } else {
                continue;
            }

            if (pci_addr == 0ULL || (pci_addr & (AARCH64_XHCI_BAR0_SIZE - 1ULL)) != 0ULL) {
                continue;
            }

            uint64_t cpu_pa = 0ULL;
            if (aarch64_pci_translate_resource(ready->domain, space, pci_addr,
                                               AARCH64_XHCI_BAR0_SIZE, &cpu_pa) != 0) {
                continue;
            }

            if (!pcie_map_device_window_2m(ready->domain, "xHCI-BAR0", cpu_pa,
                                           AARCH64_XHCI_BAR0_SIZE, mmio_ctx)) {
                continue;
            }

            s_xhci_bar0_windows[s_xhci_bar0_count++] = (struct aarch64_pci_bar_window){
                .valid = true,
                .domain = ready->domain,
                .bus = bus,
                .slot = slot,
                .fn = fn,
                .bar_idx = 0U,
                .pci_addr = pci_addr,
                .cpu_pa = cpu_pa,
                .bar_size = AARCH64_XHCI_BAR0_SIZE,
                .map_size = AARCH64_XHCI_BAR0_SIZE,
            };
        }
    }
}

/* Pre-map the bochs-display (0x1234:0x1111) BAR0 framebuffer VRAM before
 * the VMM gate closes, mapped Normal-NC (write-combining) at the
 * direct-map address.  Both MMIO32 and MMIO64 BAR0 widths are handled:
 * an MMIO32 BAR0 lives inside the generic MMIO32 pre-map window, so
 * aarch64_pcie_prepare splits that window around the recorded span —
 * one PA must never carry two live mappings with different attributes.
 * Stage-5 probes consume the record via aarch64_pcie_bochs_bar0_lookup()
 * without any runtime page-table write (smp_starting is already set and
 * the BSP publishes ipi_ready only at arch_boot_runtime()).
 *
 * Requires the root to be published into s_ready_roots[] first: BAR
 * sizing via can_size_bar() and address translation via
 * aarch64_pci_translate_resource() both consult the published copy. */
static __attribute__((noinline)) int
pcie_prepare_bochs_bar0(const struct aarch64_pcie_root_desc *ready,
                        const struct aarch64_boot_mmio_ctx *mmio_ctx)
{
    if (!ready || !mmio_ctx || s_bochs_bar0_window.valid) {
        return 0;
    }
#ifdef AARCH64_PCIE_HOST_TEST
    if (msync((void *)(uintptr_t)(ARCH_PAGE_OFFSET + ready->reg_cpu_base),
              4096U, MS_ASYNC) != 0) {
        return 0;
    }
#endif

    uint8_t bus = ready->bus_start;
    for (uint8_t slot = 0U; slot < 32U; slot++) {
        uint32_t id = 0U;
        if (aarch64_pci_read32(ready->domain, bus, slot, 0U, 0x00U, &id, NULL) != 0 ||
            id == 0xFFFFFFFFU) {
            continue;
        }
        if ((id & 0xFFFFU) != 0x1234U || ((id >> 16) & 0xFFFFU) != 0x1111U) {
            continue;
        }

        uint32_t bar0_lo = 0U;
        if (aarch64_pci_read32(ready->domain, bus, slot, 0U, 0x10U, &bar0_lo, NULL) != 0 ||
            (bar0_lo & 0x1U) != 0U) {
            continue;
        }
        uint64_t pci_addr = 0ULL;
        uint32_t space = PCI_SPACE_MMIO32;
        enum pci_bar_kind bar_kind = PCI_BAR_MMIO32;
        uint8_t bar_type = (uint8_t)((bar0_lo >> 1) & 0x3U);
        if (bar_type == 0x2U) {
            uint32_t bar0_hi = 0U;
            if (aarch64_pci_read32(ready->domain, bus, slot, 0U, 0x14U, &bar0_hi, NULL) != 0) {
                continue;
            }
            pci_addr = ((uint64_t)bar0_hi << 32) | (uint64_t)(bar0_lo & ~0xFULL);
            space = PCI_SPACE_MMIO64;
            bar_kind = PCI_BAR_MMIO64;
        } else if (bar_type == 0x0U) {
            pci_addr = (uint64_t)(bar0_lo & ~0xFULL);
        } else {
            continue;
        }
        if (pci_addr == 0ULL) {
            continue;
        }

        struct pci_bdf bdf = {
            .domain = ready->domain,
            .bus = bus,
            .slot = slot,
            .fn = 0U,
        };
        uint64_t actual_bar_size = 0ULL;
        enum pci_error_scope scope = PCI_ERROR_FUNCTION;
        int sz_rc = pci_probe_bar_size(&s_aarch64_pci_backend, bdf, 0U,
                                       bar_kind, &actual_bar_size, &scope);
        if (sz_rc == DEVICE_UNSAFE) {
            return DEVICE_UNSAFE;
        }
        if (sz_rc != 0 || actual_bar_size == 0ULL) {
            continue;
        }

        uint64_t map_size = actual_bar_size;
        if (map_size > 0x4000000ULL) {
            map_size = 0x4000000ULL;
        }
        /* 2 MiB-aligned base and span: the NC blocks join the direct map
         * and the generic MMIO32 window splits around them. */
        if ((map_size & (PAGE_2M_SIZE - 1ULL)) != 0ULL ||
            (pci_addr & (PAGE_2M_SIZE - 1ULL)) != 0ULL) {
            continue;
        }

        uint64_t cpu_pa = 0ULL;
        int trc = aarch64_pci_translate_resource(ready->domain, space,
                                                 pci_addr, map_size, &cpu_pa);
        if (trc != 0 && space == PCI_SPACE_MMIO64 && pci_addr < 0x100000000ULL) {
            /* Window selection mirrors the generic enumeration rule
             * (bus/pci/core.c): a 64-bit BAR below 4 GiB may be
             * assigned inside the MMIO32 window. */
            space = PCI_SPACE_MMIO32;
            trc = aarch64_pci_translate_resource(ready->domain, space,
                                                 pci_addr, map_size, &cpu_pa);
        }
        if (trc != 0) {
            continue;
        }
        if ((cpu_pa & (PAGE_2M_SIZE - 1ULL)) != 0ULL) {
            continue;
        }
        if (aarch64_boot_mmio_map_nc(mmio_ctx, cpu_pa, map_size) != 0) {
            log_warn("pcie: bochs-BAR0 NC pre-map failed (pa=%llx size=%llx)\n",
                     (unsigned long long)cpu_pa, (unsigned long long)map_size);
            continue;
        }

        s_bochs_bar0_window = (struct aarch64_pci_bar_window){
            .valid = true,
            .domain = ready->domain,
            .bus = bus,
            .slot = slot,
            .fn = 0U,
            .bar_idx = 0U,
            .pci_addr = pci_addr,
            .cpu_pa = cpu_pa,
            .bar_size = actual_bar_size,
            .map_size = map_size,
        };
        log_info("pcie: bochs-BAR0 pre-map NC pa=%llx va=%llx size=%llx\n",
                 (unsigned long long)cpu_pa,
                 (unsigned long long)(ARCH_PAGE_OFFSET + cpu_pa),
                 (unsigned long long)map_size);
        return 0;
    }
    return 0;
}

/* Stage-5 consumer for the bochs-display probe: hand out the recorded
 * Normal-NC direct-map window for the matching BDF and BAR0 address.
 * Matching uses the raw PCI bus address (pdev->bars[0].bus_address) —
 * the translated pdev->bars[0].address is NOT identity-mapped in
 * general.  No page-table work happens here — the mapping was
 * established while the VMM gate was still open. */
bool aarch64_pcie_bochs_bar0_lookup(const struct pci_device *pdev,
                                    void **out_va, uint64_t *out_size)
{
    if (!pdev || !out_va || !out_size || !pdev->bars[0].valid) {
        return false;
    }
    const struct aarch64_pci_bar_window *win = pci_bar_window_match(
        &s_bochs_bar0_window, 1U,
        pdev->domain, pdev->bus, pdev->slot, pdev->fn, 0U,
        pdev->bars[0].bus_address);
    if (!win) {
        return false;
    }
    *out_va = (void *)(uintptr_t)(ARCH_PAGE_OFFSET + win->cpu_pa);
    *out_size = win->map_size;
    return true;
}

/* Map one generic MMIO32 pre-map window as Device, carving out the
 * Bochs BAR0 Normal-NC span when it overlaps (clip at the window edges;
 * both boundaries are 2 MiB-aligned by construction). */
static bool pcie_map_mmio32_window(uint16_t domain, uint64_t base, uint64_t size,
                                   const struct aarch64_boot_mmio_ctx *mmio_ctx)
{
    uint64_t w_start = base;
    uint64_t w_end = base + size;
    if (s_bochs_bar0_window.valid && s_bochs_bar0_window.domain == domain) {
        uint64_t b0 = s_bochs_bar0_window.cpu_pa;
        uint64_t b1 = b0 + s_bochs_bar0_window.map_size;
        uint64_t lo = (b0 > w_start) ? b0 : w_start;
        uint64_t hi = (b1 < w_end) ? b1 : w_end;
        if (lo < hi) {
            bool ok = true;
            if (w_start < lo) {
                ok = pcie_map_device_window_2m(domain, "MMIO32", w_start,
                                               lo - w_start, mmio_ctx);
            }
            if (ok && hi < w_end) {
                ok = pcie_map_device_window_2m(domain, "MMIO32", hi,
                                               w_end - hi, mmio_ctx);
            }
            return ok;
        }
    }
    return pcie_map_device_window_2m(domain, "MMIO32", base, size, mmio_ctx);
}

bool aarch64_pcie_xhci_bar0_ready(const struct pci_device *pdev)
{
    if (!pdev || pdev->vendor != 0x1b36U || pdev->device != 0x000dU ||
        pdev->class_code != 0x0c0330U) {
        return false;
    }
    const struct aarch64_pci_bar_window *win = NULL;
    for (uint32_t i = 0U; i < s_xhci_bar0_count; i++) {
        if (s_xhci_bar0_windows[i].valid &&
            s_xhci_bar0_windows[i].domain == pdev->domain &&
            s_xhci_bar0_windows[i].bus == pdev->bus &&
            s_xhci_bar0_windows[i].slot == pdev->slot &&
            s_xhci_bar0_windows[i].fn == pdev->fn) {
            win = &s_xhci_bar0_windows[i];
            break;
        }
    }
    if (!win) {
        return false;
    }

    uint32_t bar0_lo = 0U;
    if (aarch64_pci_read32(pdev->domain, pdev->bus, pdev->slot, pdev->fn,
                           0x10U, &bar0_lo, NULL) != 0 || (bar0_lo & 0x1U) != 0U) {
        return false;
    }
    uint8_t bar_type = (uint8_t)((bar0_lo >> 1) & 0x3U);
    uint64_t pci_addr = 0ULL;
    uint8_t space = PCI_SPACE_MMIO32;
    if (bar_type == 0x2U) {
        uint32_t bar0_hi = 0U;
        if (aarch64_pci_read32(pdev->domain, pdev->bus, pdev->slot, pdev->fn,
                               0x14U, &bar0_hi, NULL) != 0) {
            return false;
        }
        pci_addr = ((uint64_t)bar0_hi << 32) | (uint64_t)(bar0_lo & ~0xFULL);
        space = PCI_SPACE_MMIO64;
    } else if (bar_type == 0x0U) {
        pci_addr = (uint64_t)(bar0_lo & ~0xFULL);
        space = PCI_SPACE_MMIO32;
    } else {
        return false;
    }

    uint64_t cur_cpu_pa = 0ULL;
    if (aarch64_pci_translate_resource(pdev->domain, space, pci_addr,
                                       win->map_size, &cur_cpu_pa) != 0) {
        return false;
    }
    if (cur_cpu_pa != win->cpu_pa) {
        return false;
    }
    if (!pdev->bars[0].valid || pdev->bars[0].address != win->cpu_pa) {
        return false;
    }
    return true;
}

static __attribute__((noinline)) void
pcie_prepare_tc956x_bars(const struct aarch64_pcie_root_desc *ready,
                         const struct boot_pci_bars_info *bars,
                         const struct aarch64_boot_mmio_ctx *mmio_ctx)
{
    if (!ready || !bars || !mmio_ctx || !s_pci_allowlist_active) {
        return;
    }
#ifdef AARCH64_PCIE_HOST_TEST
    if (msync((void *)(uintptr_t)(ARCH_PAGE_OFFSET + ready->reg_cpu_base),
              4096U, MS_ASYNC) != 0) {
        return;
    }
#endif

    static const uint8_t target_bars[2] = { 0U, 4U };

    for (uint32_t a = 0U; a < s_pci_allowlist_count; a++) {
        const struct boot_pci_bdf *bdf = &s_pci_allowlist[a];
        if (bdf->domain != ready->domain ||
            bdf->bus < ready->bus_start || bdf->bus > ready->bus_end) {
            continue;
        }
        uint32_t id = 0U;
        if (aarch64_pci_read32(bdf->domain, bdf->bus, bdf->slot, bdf->fn,
                               0x00U, &id, NULL) != 0 ||
            id == 0xFFFFFFFFU) {
            continue;
        }
        if ((id & 0xFFFFU) != AARCH64_TC956X_VENDOR_ID ||
            ((id >> 16) & 0xFFFFU) != AARCH64_TC956X_DEVICE_ID) {
            /* Ensure upstream PCIe bridges on this domain have Bus Master
             * Enable (BME) set so inbound DMA from TC956x can reach RAM. */
            uint32_t hdr = 0U, cmd = 0U;
            if (aarch64_pci_read32(bdf->domain, bdf->bus, bdf->slot, bdf->fn,
                                   0x0CU, &hdr, NULL) == 0 &&
                (((hdr >> 16) & 0x7FU) == 1U) &&
                aarch64_pci_read32(bdf->domain, bdf->bus, bdf->slot, bdf->fn,
                                   0x04U, &cmd, NULL) == 0 &&
                (cmd & 0x0002U) != 0U && (cmd & 0x0004U) == 0U) {
                (void)aarch64_pci_write32(bdf->domain, bdf->bus, bdf->slot, bdf->fn,
                                          0x04U, (cmd & 0xFFFFU) | 0x0004U, NULL);
            }
            continue;
        }

        for (uint32_t bi = 0U; bi < 2U; bi++) {
            uint8_t bar_idx = target_bars[bi];
            if (s_tc956x_bar_count >= AARCH64_PCIE_MAX_TC956X_BARS) {
                log_warn("pcie: tc956x BAR window table full\n");
                return;
            }

            uint16_t reg_off = (uint16_t)(0x10U + (uint16_t)bar_idx * 4U);
            uint32_t bar_lo = 0U;
            if (aarch64_pci_read32(bdf->domain, bdf->bus, bdf->slot, bdf->fn,
                                   reg_off, &bar_lo, NULL) != 0 ||
                (bar_lo & 0x1U) != 0U) {
                continue;
            }

            uint64_t pci_addr = 0ULL;
            uint8_t bar_type = (uint8_t)((bar_lo >> 1) & 0x3U);
            if (bar_type == 0x2U) {
                uint32_t bar_hi = 0U;
                if (bar_idx >= 5U ||
                    aarch64_pci_read32(bdf->domain, bdf->bus, bdf->slot, bdf->fn,
                                       (uint16_t)(reg_off + 4U), &bar_hi, NULL) != 0) {
                    continue;
                }
                pci_addr = ((uint64_t)bar_hi << 32) | (uint64_t)(bar_lo & ~0xFULL);
            } else if (bar_type == 0x0U) {
                pci_addr = (uint64_t)(bar_lo & ~0xFULL);
            } else {
                continue;
            }
            if (pci_addr == 0ULL) {
                continue;
            }

            /* EDK2 PciBusDxe GetBarAttributes() may number 64-bit BARs
             * sequentially (0, 1, 2) rather than by config-space BAR index
             * (0, 2, 4), so match by BDF + decoded pci_addr. */
            const struct boot_pci_bar_entry *be = NULL;
            for (uint32_t j = 0U; j < bars->count; j++) {
                if (bars->entries[j].domain == bdf->domain &&
                    bars->entries[j].bus == bdf->bus &&
                    bars->entries[j].slot == bdf->slot &&
                    bars->entries[j].fn == bdf->fn &&
                    bars->entries[j].pci_addr == pci_addr) {
                    be = &bars->entries[j];
                    break;
                }
            }
            if (!be || be->size == 0ULL || be->size > AARCH64_TC956X_BAR_MAX_MAP) {
                log_warn("pcie: tc956x %04x:%02x:%02x.%u BAR%u skip be=%d size=%lx\n",
                         (unsigned int)bdf->domain, (unsigned int)bdf->bus,
                         (unsigned int)bdf->slot, (unsigned int)bdf->fn,
                         (unsigned int)bar_idx, be ? 1 : 0,
                         be ? (unsigned long)be->size : 0UL);
                continue;
            }

            uint8_t space = (pci_addr + be->size <= UINT64_C(0x100000000))
                                ? PCI_SPACE_MMIO32
                                : PCI_SPACE_MMIO64;

            uint64_t cpu_pa = 0ULL;
            int trc = aarch64_pci_translate_resource(ready->domain, space, pci_addr,
                                                     be->size, &cpu_pa);
            if (trc != 0) {
                log_warn("pcie: tc956x %04x:%02x:%02x.%u BAR%u translate failed (%d) sp=%u pci=%lx sz=%lx\n",
                         (unsigned int)bdf->domain, (unsigned int)bdf->bus,
                         (unsigned int)bdf->slot, (unsigned int)bdf->fn,
                         (unsigned int)bar_idx, trc, (unsigned int)space,
                         (unsigned long)pci_addr, (unsigned long)be->size);
                continue;
            }

            if (!pcie_map_device_window_2m(ready->domain,
                                           (bar_idx == 0U) ? "TC956x-BAR0" : "TC956x-BAR4",
                                           cpu_pa, be->size, mmio_ctx)) {
                continue;
            }

            s_tc956x_bar_windows[s_tc956x_bar_count++] = (struct aarch64_pci_bar_window){
                .valid = true,
                .domain = bdf->domain,
                .bus = bdf->bus,
                .slot = bdf->slot,
                .fn = bdf->fn,
                .bar_idx = bar_idx,
                .pci_addr = pci_addr,
                .cpu_pa = cpu_pa,
                .bar_size = be->size,
                .map_size = be->size,
            };
        }
    }
}

static bool aarch64_pcie_tc956x_bars_ready(const struct pci_device *pdev)
{
    if (!pdev || pdev->vendor != AARCH64_TC956X_VENDOR_ID ||
        pdev->device != AARCH64_TC956X_DEVICE_ID) {
        return false;
    }
    bool have_bar0 = false;
    bool have_bar4 = false;
    for (uint32_t i = 0U; i < s_tc956x_bar_count; i++) {
        const struct aarch64_pci_bar_window *win = &s_tc956x_bar_windows[i];
        if (!win->valid ||
            win->domain != pdev->domain ||
            win->bus != pdev->bus ||
            win->slot != pdev->slot ||
            win->fn != pdev->fn) {
            continue;
        }
        if (win->bar_idx == 0U) {
            have_bar0 = true;
        } else if (win->bar_idx == 4U) {
            have_bar4 = true;
        }
    }
    /* PF0 needs BAR0 (TAMAP) + BAR4 (SFR); PF1 only needs BAR4 (or both if mapped). */
    return (pdev->fn == 0U) ? (have_bar0 && have_bar4) : have_bar4;
}

static __attribute__((noinline)) void
pcie_prepare_rtl8126_bars(const struct aarch64_pcie_root_desc *ready,
                          const struct boot_pci_bars_info *bars,
                          const struct aarch64_boot_mmio_ctx *mmio_ctx)
{
    if (!ready || !mmio_ctx || !s_pci_allowlist_active) {
        return;
    }
#ifdef AARCH64_PCIE_HOST_TEST
    if (msync((void *)(uintptr_t)(ARCH_PAGE_OFFSET + ready->reg_cpu_base),
              4096U, MS_ASYNC) != 0) {
        return;
    }
#endif

    static const uint8_t target_bars[2] = { 2U, 4U };

    for (uint32_t a = 0U; a < s_pci_allowlist_count; a++) {
        const struct boot_pci_bdf *bdf = &s_pci_allowlist[a];
        if (bdf->domain != ready->domain ||
            bdf->bus < ready->bus_start || bdf->bus > ready->bus_end) {
            continue;
        }
        uint32_t id = 0U;
        if (aarch64_pci_read32(bdf->domain, bdf->bus, bdf->slot, bdf->fn,
                               0x00U, &id, NULL) != 0 ||
            id == 0xFFFFFFFFU) {
            continue;
        }
        if ((id & 0xFFFFU) != AARCH64_RTL8126_VENDOR_ID ||
            ((id >> 16) & 0xFFFFU) != AARCH64_RTL8126_DEVICE_ID) {
            /* Ensure upstream PCIe bridges have MEM + BME enabled. */
            uint32_t hdr = 0U, cmd = 0U;
            if (aarch64_pci_read32(bdf->domain, bdf->bus, bdf->slot, bdf->fn,
                                   0x0CU, &hdr, NULL) == 0 &&
                (((hdr >> 16) & 0x7FU) == 1U) &&
                aarch64_pci_read32(bdf->domain, bdf->bus, bdf->slot, bdf->fn,
                                   0x04U, &cmd, NULL) == 0 &&
                (cmd & 0x0006U) != 0x0006U) {
                (void)aarch64_pci_write32(bdf->domain, bdf->bus, bdf->slot, bdf->fn,
                                          0x04U, (cmd & 0xFFFFU) | 0x0006U, NULL);
            }
            continue;
        }

        for (uint32_t bi = 0U; bi < 2U; bi++) {
            uint8_t bar_idx = target_bars[bi];
            if (s_rtl8126_bar_count >= AARCH64_PCIE_MAX_RTL8126_BARS) {
                log_warn("pcie: rtl8126 BAR window table full\n");
                return;
            }

            uint16_t reg_off = (uint16_t)(0x10U + (uint16_t)bar_idx * 4U);
            uint32_t bar_lo = 0U;
            if (aarch64_pci_read32(bdf->domain, bdf->bus, bdf->slot, bdf->fn,
                                   reg_off, &bar_lo, NULL) != 0 ||
                (bar_lo & 0x1U) != 0U) {
                continue;
            }

            uint64_t pci_addr = 0ULL;
            uint8_t bar_type = (uint8_t)((bar_lo >> 1) & 0x3U);
            if (bar_type == 0x2U) {
                uint32_t bar_hi = 0U;
                if (bar_idx >= 5U ||
                    aarch64_pci_read32(bdf->domain, bdf->bus, bdf->slot, bdf->fn,
                                       (uint16_t)(reg_off + 4U), &bar_hi, NULL) != 0) {
                    continue;
                }
                pci_addr = ((uint64_t)bar_hi << 32) | (uint64_t)(bar_lo & ~0xFULL);
            } else if (bar_type == 0x0U) {
                pci_addr = (uint64_t)(bar_lo & ~0xFULL);
            } else {
                continue;
            }
            if (pci_addr == 0ULL) {
                continue;
            }

            uint64_t bar_size = (bar_idx == 2U)
                                    ? AARCH64_RTL8126_BAR2_FALLBACK
                                    : AARCH64_RTL8126_BAR4_FALLBACK;
            if (bars) {
                for (uint32_t j = 0U; j < bars->count; j++) {
                    if (bars->entries[j].domain == bdf->domain &&
                        bars->entries[j].bus == bdf->bus &&
                        bars->entries[j].slot == bdf->slot &&
                        bars->entries[j].fn == bdf->fn &&
                        bars->entries[j].pci_addr == pci_addr &&
                        bars->entries[j].size > 0ULL &&
                        bars->entries[j].size <= AARCH64_RTL8126_BAR_MAX_MAP) {
                        bar_size = bars->entries[j].size;
                        break;
                    }
                }
            }

            uint8_t space = (pci_addr + bar_size <= UINT64_C(0x100000000))
                                ? PCI_SPACE_MMIO32
                                : PCI_SPACE_MMIO64;

            uint64_t cpu_pa = 0ULL;
            int trc = aarch64_pci_translate_resource(ready->domain, space, pci_addr,
                                                     bar_size, &cpu_pa);
            if (trc != 0) {
                log_warn("pcie: rtl8126 %04x:%02x:%02x.%u BAR%u translate failed (%d) sp=%u pci=%lx sz=%lx\n",
                         (unsigned int)bdf->domain, (unsigned int)bdf->bus,
                         (unsigned int)bdf->slot, (unsigned int)bdf->fn,
                         (unsigned int)bar_idx, trc, (unsigned int)space,
                         (unsigned long)pci_addr, (unsigned long)bar_size);
                continue;
            }

            if (!pcie_map_device_window_2m(ready->domain,
                                           (bar_idx == 2U) ? "RTL8126-BAR2" : "RTL8126-BAR4",
                                           cpu_pa, bar_size, mmio_ctx)) {
                continue;
            }

            s_rtl8126_bar_windows[s_rtl8126_bar_count++] = (struct aarch64_pci_bar_window){
                .valid = true,
                .domain = bdf->domain,
                .bus = bdf->bus,
                .slot = bdf->slot,
                .fn = bdf->fn,
                .bar_idx = bar_idx,
                .pci_addr = pci_addr,
                .cpu_pa = cpu_pa,
                .bar_size = bar_size,
                .map_size = bar_size,
            };
        }
    }
}

static bool aarch64_pcie_rtl8126_bars_ready(const struct pci_device *pdev)
{
    if (!pdev || pdev->vendor != AARCH64_RTL8126_VENDOR_ID ||
        pdev->device != AARCH64_RTL8126_DEVICE_ID) {
        return false;
    }
    for (uint32_t i = 0U; i < s_rtl8126_bar_count; i++) {
        const struct aarch64_pci_bar_window *win = &s_rtl8126_bar_windows[i];
        if (win->valid &&
            win->domain == pdev->domain &&
            win->bus == pdev->bus &&
            win->slot == pdev->slot &&
            win->fn == pdev->fn &&
            win->bar_idx == 2U) {
            return true;
        }
    }
    return false;
}

static bool pcie_range_is_mapped_mmio32(const struct aarch64_pcie_root_desc *ready,
                                        uint64_t cpu_pa, uint64_t length)
{
    for (uint8_t i = 0U; i < ready->range_count && i < AARCH64_PCIE_MAX_RANGES; i++) {
        const struct aarch64_pcie_range *rng = &ready->ranges[i];
        if (rng->mapped && pcie_range_contains(rng->cpu_base, rng->size, cpu_pa, length, NULL)) {
            return true;
        }
    }
    return false;
}

static __attribute__((noinline)) int pcie_prepare_virtio_pci_dev(
    const struct aarch64_pcie_root_desc *ready,
    uint8_t bus, uint8_t slot, uint8_t fn,
    const struct aarch64_boot_mmio_ctx *mmio_ctx)
{
    struct pci_bdf bdf = {
        .domain = ready->domain,
        .bus = bus,
        .slot = slot,
        .fn = fn,
    };
    if (!aarch64_pci_can_size_bar(bdf)) {
        return 0;
    }

    uint32_t cmd_sts = 0U;
    if (aarch64_pci_read32(ready->domain, bus, slot, fn, 0x04U, &cmd_sts, NULL) != 0) {
        return 0;
    }
    if ((cmd_sts & 0x0004U) != 0U) {
        /* UEFI firmware may leave Bus Master Enable set on VirtIO devices;
         * ExitBootServices() has already run, so clear BME before BAR sizing. */
        (void)aarch64_pci_write32(ready->domain, bus, slot, fn, 0x04U,
                                  (cmd_sts & 0xFFFBU), NULL);
    }
    if ((cmd_sts & (1U << 20)) == 0U) {
        return 0; /* No Capabilities List */
    }
    uint32_t cap_reg = 0U;
    if (aarch64_pci_read32(ready->domain, bus, slot, fn, 0x34U, &cap_reg, NULL) != 0) {
        return 0;
    }

    uint8_t bar_mask = 0U;
    uint64_t cap_visited[4] = { 0ULL, 0ULL, 0ULL, 0ULL };
    uint8_t ptr = (uint8_t)(cap_reg & 0xFCU);
    for (uint32_t steps = 0U; ptr >= 0x40U && steps < 48U; steps++) {
        uint32_t idx = (uint32_t)(ptr >> 6);
        uint64_t bit = 1ULL << (ptr & 63U);
        if ((cap_visited[idx] & bit) != 0ULL) {
            break;
        }
        cap_visited[idx] |= bit;

        uint32_t dw0 = 0U;
        if (aarch64_pci_read32(ready->domain, bus, slot, fn, ptr, &dw0, NULL) != 0) {
            break;
        }
        uint8_t cap_id = (uint8_t)(dw0 & 0xFFU);
        uint8_t next = (uint8_t)((dw0 >> 8) & 0xFCU);

        if (cap_id == 0x09U) {
            uint8_t cfg_type = (uint8_t)((dw0 >> 24) & 0xFFU);
            if (cfg_type >= 1U && cfg_type <= 4U && (uint32_t)ptr + 4U <= 0xFCU) {
                uint32_t dw1 = 0U;
                if (aarch64_pci_read32(ready->domain, bus, slot, fn,
                                       (uint16_t)(ptr + 4U), &dw1, NULL) == 0) {
                    uint8_t bir = (uint8_t)(dw1 & 0xFFU);
                    if (bir < 6U) {
                        bar_mask |= (uint8_t)(1U << bir);
                    }
                }
            }
        } else if (cap_id == 0x11U) {
            if ((uint32_t)ptr + 4U <= 0xFCU) {
                uint32_t dw1 = 0U;
                if (aarch64_pci_read32(ready->domain, bus, slot, fn,
                                       (uint16_t)(ptr + 4U), &dw1, NULL) == 0) {
                    uint8_t bir = (uint8_t)(dw1 & 0x07U);
                    if (bir < 6U) {
                        bar_mask |= (uint8_t)(1U << bir);
                    }
                }
            }
        }
        ptr = next;
    }

    for (unsigned int bar = 0U; bar < 6U; bar++) {
        if ((bar_mask & (1U << bar)) == 0U) {
            continue;
        }
        uint16_t bar_off = (uint16_t)(0x10U + bar * 4U);
        uint32_t bar_lo = 0U;
        if (aarch64_pci_read32(ready->domain, bus, slot, fn, bar_off, &bar_lo, NULL) != 0) {
            continue;
        }
        if ((bar_lo & 0x1U) != 0U) {
            continue; /* I/O BAR */
        }

        uint8_t bar_type = (uint8_t)((bar_lo >> 1) & 0x3U);
        uint64_t pci_addr = 0ULL;
        uint8_t space = PCI_SPACE_MMIO32;
        enum pci_bar_kind bar_kind = PCI_BAR_MMIO32;

        if (bar_type == 0x2U) {
            if (bar >= 5U) {
                continue;
            }
            uint32_t bar_hi = 0U;
            if (aarch64_pci_read32(ready->domain, bus, slot, fn,
                                   (uint16_t)(bar_off + 4U), &bar_hi, NULL) != 0) {
                continue;
            }
            pci_addr = ((uint64_t)bar_hi << 32) | (uint64_t)(bar_lo & ~0xFULL);
            space = PCI_SPACE_MMIO64;
            bar_kind = PCI_BAR_MMIO64;
        } else if (bar_type == 0x0U) {
            pci_addr = (uint64_t)(bar_lo & ~0xFULL);
        } else {
            continue;
        }
        if (pci_addr == 0ULL) {
            continue;
        }

        uint64_t bar_size = 0ULL;
        enum pci_error_scope scope = PCI_ERROR_FUNCTION;
        int sz_rc = pci_probe_bar_size(&s_aarch64_pci_backend, bdf, bar,
                                       bar_kind, &bar_size, &scope);
        if (sz_rc == DEVICE_UNSAFE) {
            return DEVICE_UNSAFE;
        }
        if (sz_rc != 0 || bar_size == 0ULL || bar_size > AARCH64_VIRTIO_BAR_MAX_MAP) {
            continue;
        }

        uint64_t cpu_pa = 0ULL;
        int trc = aarch64_pci_translate_resource(ready->domain, space,
                                                 pci_addr, bar_size, &cpu_pa);
        if (trc != 0 && space == PCI_SPACE_MMIO64 && pci_addr < 0x100000000ULL) {
            trc = aarch64_pci_translate_resource(ready->domain, PCI_SPACE_MMIO32,
                                                 pci_addr, bar_size, &cpu_pa);
        }
        if (trc != 0) {
            continue;
        }

        if (pcie_range_is_mapped_mmio32(ready, cpu_pa, bar_size)) {
            continue;
        }
        if (s_virtio_pci_bar_count >= AARCH64_PCIE_MAX_VIRTIO_BARS) {
            log_warn("pcie: virtio BAR window table full (max=%u)\n",
                     (unsigned int)AARCH64_PCIE_MAX_VIRTIO_BARS);
            break;
        }
        if (!pcie_map_device_window_2m(ready->domain, "VirtIO-BAR", cpu_pa,
                                       bar_size, mmio_ctx)) {
            continue;
        }
        s_virtio_pci_bar_windows[s_virtio_pci_bar_count++] = (struct aarch64_pci_bar_window){
            .valid = true,
            .domain = ready->domain,
            .bus = bus,
            .slot = slot,
            .fn = fn,
            .bar_idx = (uint8_t)bar,
            .pci_addr = pci_addr,
            .cpu_pa = cpu_pa,
            .bar_size = bar_size,
            .map_size = bar_size,
        };
    }

    return 0;
}

static __attribute__((noinline)) int pcie_prepare_virtio_pci_bars(
    const struct aarch64_pcie_root_desc *ready,
    const struct aarch64_boot_mmio_ctx *mmio_ctx)
{
#ifdef AARCH64_PCIE_HOST_TEST
    if (msync((void *)(uintptr_t)(ARCH_PAGE_OFFSET + ready->reg_cpu_base),
              4096U, MS_ASYNC) != 0) {
        return 0;
    }
#endif
    uint8_t bus_queue[32];
    uint8_t visited[32];
    for (uint32_t i = 0U; i < 32U; i++) {
        visited[i] = 0U;
    }

    uint32_t q_head = 0U;
    uint32_t q_tail = 0U;
    bus_queue[q_tail++] = ready->bus_start;
    visited[ready->bus_start >> 3] |= (uint8_t)(1U << (ready->bus_start & 7U));

    while (q_head < q_tail) {
        uint8_t bus = bus_queue[q_head++];
        for (uint8_t slot = 0U; slot < 32U; slot++) {
            uint32_t id0 = 0U;
            if (aarch64_pci_read32(ready->domain, bus, slot, 0U, 0x00U, &id0, NULL) != 0 ||
                (id0 & 0xFFFFU) == 0xFFFFU) {
                continue;
            }
            uint32_t hdr0 = 0U;
            if (aarch64_pci_read32(ready->domain, bus, slot, 0U, 0x0CU, &hdr0, NULL) != 0) {
                continue;
            }
            uint8_t fn_limit = ((hdr0 & 0x00800000U) != 0U) ? 8U : 1U;
            for (uint8_t fn = 0U; fn < fn_limit; fn++) {
                uint32_t id = id0;
                uint32_t hdr = hdr0;
                if (fn > 0U) {
                    if (aarch64_pci_read32(ready->domain, bus, slot, fn, 0x00U, &id, NULL) != 0 ||
                        (id & 0xFFFFU) == 0xFFFFU) {
                        continue;
                    }
                    if (aarch64_pci_read32(ready->domain, bus, slot, fn, 0x0CU, &hdr, NULL) != 0) {
                        continue;
                    }
                }
                uint8_t hdr_type = (uint8_t)((hdr >> 16) & 0x7FU);
                if (hdr_type == 0x01U) {
                    uint32_t bus_reg = 0U;
                    if (aarch64_pci_read32(ready->domain, bus, slot, fn, 0x18U, &bus_reg, NULL) == 0) {
                        uint8_t sec = (uint8_t)((bus_reg >> 8) & 0xFFU);
                        if (sec >= ready->bus_start && sec <= ready->bus_end &&
                            sec != bus &&
                            (visited[sec >> 3] & (uint8_t)(1U << (sec & 7U))) == 0U &&
                            q_tail < 32U) {
                            visited[sec >> 3] |= (uint8_t)(1U << (sec & 7U));
                            bus_queue[q_tail++] = sec;
                        }
                    }
                } else if (hdr_type == 0x00U) {
                    uint16_t vid = (uint16_t)(id & 0xFFFFU);
                    uint16_t did = (uint16_t)((id >> 16) & 0xFFFFU);
                    if (vid == AARCH64_VIRTIO_VENDOR_ID &&
                        did >= AARCH64_VIRTIO_DEV_MIN &&
                        did <= AARCH64_VIRTIO_DEV_MAX) {
                        int vrc = pcie_prepare_virtio_pci_dev(ready, bus, slot, fn, mmio_ctx);
                        if (vrc == DEVICE_UNSAFE) {
                            return DEVICE_UNSAFE;
                        }
                    }
                }
            }
        }
    }
    return 0;
}

int aarch64_pcie_prepare(const struct boot_context *ctx)
{
    s_ready_root_count = 0U;
    s_rp1_plat = NULL;
    s_rp1_cfg_read32 = NULL;
    s_rp1_cfg_write32 = NULL;
    s_rp1_domain = 0U;
    s_pci_allowlist_active = false;
    s_pci_allowlist_count = 0U;
    s_xhci_bar0_count = 0U;
    s_bochs_bar0_window = (struct aarch64_pci_bar_window){0};
    s_tc956x_bar_count = 0U;
    for (uint32_t i = 0U; i < AARCH64_PCIE_MAX_TC956X_BARS; i++) {
        s_tc956x_bar_windows[i] = (struct aarch64_pci_bar_window){0};
    }
    s_rtl8126_bar_count = 0U;
    for (uint32_t i = 0U; i < AARCH64_PCIE_MAX_RTL8126_BARS; i++) {
        s_rtl8126_bar_windows[i] = (struct aarch64_pci_bar_window){0};
    }
    s_virtio_pci_bar_count = 0U;
    for (uint32_t i = 0U; i < AARCH64_PCIE_MAX_VIRTIO_BARS; i++) {
        s_virtio_pci_bar_windows[i] = (struct aarch64_pci_bar_window){0};
    }
    for (uint32_t i = 0U; i < AARCH64_PCIE_MAX_XHCI; i++) {
        s_xhci_bar0_windows[i] = (struct aarch64_pci_bar_window){0};
    }
    s_aarch64_pci_backend.root_count = 0U;
    s_v2m_ready = false;
    s_v2m_base = 0ULL;
    s_v2m_phandle = 0U;
    s_v2m_base_spi = 0U;
    s_v2m_num_spis = 0U;
    for (uint32_t i = 0U; i < AARCH64_PCIE_MAX_ROOTS; i++) {
        s_ready_roots[i] = (struct aarch64_pcie_root_desc){0};
        s_pci_roots[i] = (struct pci_root){0};
    }

    const struct aarch64_pcie_topology *topo = aarch64_pcie_topology_get();
    if (!topo || topo->root_count == 0U) {
        return 0;
    }

    const struct boot_pci_bars_info *pci_bars = NULL;
    if (ctx) {
        const struct boot_pci_allowlist_info *allowlist = NULL;
        const void *ext_base = ((ctx->flags & BOOT_CONTEXT_HAS_EXT) != 0U)
            ? (const void *)(uintptr_t)ctx->ext.phys : NULL;
        int al_rc = aarch64_pci_allowlist_get(ctx, ext_base, &allowlist);
        if (al_rc != BOOT_EXT_OK) {
            log_warn("pcie: invalid PCI allowlist boot_ext (rc=%d), disabling PCIe\n", al_rc);
            return 0;
        }
        if (allowlist) {
            for (uint32_t i = 0U; i < allowlist->count && i < BOOT_PCI_ALLOWLIST_MAX; i++) {
                if (allowlist->entries[i].slot >= 32U || allowlist->entries[i].fn >= 8U) {
                    continue;
                }
                s_pci_allowlist[s_pci_allowlist_count++] = allowlist->entries[i];
            }
            s_pci_allowlist_active = true;
            log_info("pcie: UEFI BDF allowlist active (%u device(s))\n",
                     (unsigned int)s_pci_allowlist_count);
        }
        int bars_rc = aarch64_pci_bars_get(ctx, ext_base, &pci_bars);
        if (bars_rc != BOOT_EXT_OK) {
            log_warn("pcie: invalid PCI bars boot_ext (rc=%d), ignoring\n", bars_rc);
            pci_bars = NULL;
        }
    }

    struct aarch64_boot_mmio_ctx mmio_ctx;
    if (aarch64_boot_mmio_ctx_init(ctx, &mmio_ctx) != 0) {
        log_warn("pcie: invalid UEFI memory map in boot_context, disabling PCIe\n");
        return 0;
    }

    uint32_t limit = topo->root_count;
    if (limit > AARCH64_PCIE_MAX_ROOTS) {
        limit = AARCH64_PCIE_MAX_ROOTS;
    }

    /* The 704 B root-descriptor copy must not live on the stack (512 B
     * stack-frame budget, qemutests/stack_frame_audit.py).  One heap
     * buffer serves the whole loop: every iteration publishes its
     * result into s_ready_roots[] before the next one overwrites it. */
    struct aarch64_pcie_root_desc *ready = kmalloc(sizeof(*ready));
    if (!ready) {
        log_warn("pcie: root descriptor allocation failed, disabling PCIe\n");
        return -ENOMEM;
    }

    for (uint32_t i = 0U; i < limit; i++) {
        const struct aarch64_pcie_root_desc *r = &topo->roots[i];
        if (!r->valid || r->kind != AARCH64_PCIE_CTRL_ECAM_GENERIC) {
            continue;
        }
        if (r->bus_start > r->bus_end || (r->reg_cpu_base & 0xFFFULL) != 0ULL) {
            log_warn("pcie: skipping invalid root domain=%u\n", (unsigned int)r->domain);
            continue;
        }

        uint64_t active_size = ((uint64_t)(r->bus_end - r->bus_start + 1U)) << 20;
        if (active_size > r->reg_size || r->reg_cpu_base > UINT64_MAX - active_size) {
            log_warn("pcie: root domain=%u active_size overflow\n", (unsigned int)r->domain);
            continue;
        }

        if (!pcie_map_device_window_2m(r->domain, "ECAM", r->reg_cpu_base, active_size,
                                       &mmio_ctx)) {
            continue;
        }

        *ready = *r;
        for (uint8_t j = 0U; j < AARCH64_PCIE_MAX_RANGES; j++) {
            ready->ranges[j].mapped = false;
        }

        /* Publish the root before the per-device pre-maps: BAR sizing
         * (can_size_bar) and address translation both consult the
         * published copy.  The mapped-range flags are refreshed into the
         * stored copy after the MMIO32 loop below. */
        s_ready_roots[s_ready_root_count] = *ready;
        s_pci_roots[s_ready_root_count].domain = ready->domain;
        s_pci_roots[s_ready_root_count].bus = ready->bus_start;
        s_ready_root_count++;

        /* Bochs BAR0 (Normal-NC) must be pre-mapped BEFORE the generic
         * MMIO32 window so the window can be split around it. */
        if (pcie_prepare_bochs_bar0(ready, &mmio_ctx) == DEVICE_UNSAFE) {
            s_ready_root_count--;
            kfree(ready);
            return DEVICE_UNSAFE;
        }

        /* Pre-map bounded MMIO32 BAR windows before VMM gate closes;
         * skipped or failed windows keep mapped=false so probe rejects them.
         * The Bochs BAR0 Normal-NC span is carved out of the Device window. */
        for (uint8_t j = 0U; j < ready->range_count && j < AARCH64_PCIE_MAX_RANGES; j++) {
            struct aarch64_pcie_range *rng = &ready->ranges[j];
            if (rng->space != PCI_SPACE_MMIO32 || rng->size == 0ULL) {
                continue;
            }
            if (rng->size > (1ULL << 30)) {
                continue;
            }
            if (pcie_map_mmio32_window(ready->domain, rng->cpu_base, rng->size,
                                       &mmio_ctx)) {
                rng->mapped = true;
            }
        }
        s_ready_roots[s_ready_root_count - 1U] = *ready;

        pcie_prepare_xhci_bar0(ready, &mmio_ctx);
        pcie_prepare_tc956x_bars(ready, pci_bars, &mmio_ctx);
        pcie_prepare_rtl8126_bars(ready, pci_bars, &mmio_ctx);
        if (pcie_prepare_virtio_pci_bars(ready, &mmio_ctx) == DEVICE_UNSAFE) {
            s_ready_root_count--;
            kfree(ready);
            return DEVICE_UNSAFE;
        }
    }

    if (s_ready_root_count > 0U) {
        aarch64_pcie_dsb_sy_isb();
        s_aarch64_pci_backend.root_count = s_ready_root_count;
        log_info("pcie: ready %u ECAM root(s)\n", (unsigned int)s_ready_root_count);

        if (topo->v2m.valid && topo->v2m.reg_cpu_base <= 0xFFFFFFFFULL - GICV2M_MSI_SETSPI_NS) {
            if (pcie_map_device_window_2m(0U, "GICv2m", topo->v2m.reg_cpu_base,
                                           topo->v2m.reg_size, &mmio_ctx)) {
                aarch64_pcie_dsb_sy_isb();
                uint32_t typer = aarch64_pcie_mmio_read32(
                    (uintptr_t)(ARCH_PAGE_OFFSET + topo->v2m.reg_cpu_base + GICV2M_MSI_TYPER));
                uint32_t base_spi = topo->v2m.msi_base_spi ? topo->v2m.msi_base_spi
                                                           : ((typer >> 16) & 0x3FFU);
                uint32_t num_spis = topo->v2m.msi_num_spis ? topo->v2m.msi_num_spis
                                                           : (typer & 0x3FFU);
                if (num_spis > 0U && base_spi >= 32U && base_spi + num_spis <= 1020U) {
                    s_v2m_ready = true;
                    s_v2m_base = topo->v2m.reg_cpu_base;
                    s_v2m_phandle = topo->v2m.phandle;
                    s_v2m_base_spi = base_spi;
                    s_v2m_num_spis = num_spis;
                    log_info("pcie: GICv2m @ %lx base_spi=%u num_spis=%u\n",
                             (unsigned long)s_v2m_base,
                             (unsigned int)s_v2m_base_spi,
                             (unsigned int)s_v2m_num_spis);
                }
            }
        }
    }

    kfree(ready);
    return 0;
}

static bool aarch64_v2m_matches_dev(const struct pci_device *pdev)
{
    if (!s_v2m_ready || !pdev) {
        return false;
    }
    const struct aarch64_pcie_root_desc *r = find_ready_root(pdev->domain, pdev->bus);
    if (!r) {
        return false;
    }
    if (r->msi_phandle != 0U && s_v2m_phandle != 0U && r->msi_phandle != s_v2m_phandle) {
        return false;
    }
    return true;
}

bool arch_pci_device_ready(const struct pci_device *pdev)
{
    return aarch64_pcie_xhci_bar0_ready(pdev) ||
           aarch64_pcie_tc956x_bars_ready(pdev) ||
           aarch64_pcie_rtl8126_bars_ready(pdev);
}

bool aarch64_v2m_query(const struct pci_device *pdev,
                       uint64_t *out_doorbell_phys,
                       uint32_t *out_base_spi,
                       uint32_t *out_num_spis)
{
    if (!aarch64_v2m_matches_dev(pdev)) {
        return false;
    }
    if (out_doorbell_phys) {
        *out_doorbell_phys = s_v2m_base + GICV2M_MSI_SETSPI_NS;
    }
    if (out_base_spi) {
        *out_base_spi = s_v2m_base_spi;
    }
    if (out_num_spis) {
        *out_num_spis = s_v2m_num_spis;
    }
    return true;
}

int aarch64_pci_map_mmio_dev(const struct pci_device *pdev,
                             uint64_t cpu_phys,
                             uint64_t length,
                             void **out_virt)
{
    if (!pdev || !out_virt || length == 0) {
        return -EINVAL;
    }
    *out_virt = NULL;
    return aarch64_pci_map_mmio(pdev->domain, cpu_phys, length, out_virt);
}

int aarch64_pcie_register_rp1_root(const struct aarch64_rp1_irq_platform *p,
                                   aarch64_rp1_cfg_read32_fn cfg_read32,
                                   aarch64_rp1_cfg_write32_fn cfg_write32)
{
    if (!p || !p->valid || !cfg_read32 || !cfg_write32 ||
        p->endpoint.outbound_size == 0ULL) {
        return -EINVAL;
    }
    if (s_rp1_plat != NULL) {
        return -EEXIST;
    }
    if (s_ready_root_count >= AARCH64_PCIE_MAX_ROOTS) {
        return -ENOSPC;
    }

    uint16_t domain = 0U;
    while (find_ready_root_domain(domain) != NULL) {
        if (domain == UINT16_MAX) {
            return -ENOSPC;
        }
        domain++;
    }

    uint32_t idx = s_ready_root_count;
    struct aarch64_pcie_root_desc *r = &s_ready_roots[idx];
    *r = (struct aarch64_pcie_root_desc){0};
    r->valid = true;
    r->kind = AARCH64_PCIE_CTRL_BCM2712;
    r->domain = domain;
    r->bus_start = p->endpoint.bus;
    r->bus_end = p->endpoint.bus;
    r->reg_cpu_base = p->desc.rc_reg_base;
    r->reg_size = p->desc.rc_reg_size;
    r->range_count = 2U;
    r->ranges[0] = (struct aarch64_pcie_range){
        .space = PCI_SPACE_MMIO32,
        .prefetchable = false,
        .mapped = false,
        .pci_base = p->endpoint.outbound_pci_base,
        .cpu_base = p->endpoint.outbound_cpu_base,
        .size = p->endpoint.outbound_size,
    };
    r->ranges[1] = (struct aarch64_pcie_range){
        .space = PCI_SPACE_MMIO64,
        .prefetchable = false,
        .mapped = false,
        .pci_base = p->endpoint.outbound_pci_base,
        .cpu_base = p->endpoint.outbound_cpu_base,
        .size = p->endpoint.outbound_size,
    };

    s_pci_roots[idx].domain = domain;
    s_pci_roots[idx].bus = p->endpoint.bus;
    s_ready_root_count++;
    s_aarch64_pci_backend.root_count = s_ready_root_count;

    s_rp1_plat = p;
    s_rp1_cfg_read32 = cfg_read32;
    s_rp1_cfg_write32 = cfg_write32;
    s_rp1_domain = domain;

    log_info("pcie: ready BCM2712 RP1 root domain=%u bus=%u bdf=%02x:%02x.%u\n",
             (unsigned int)domain,
             (unsigned int)p->endpoint.bus,
             (unsigned int)p->endpoint.bus,
             (unsigned int)p->endpoint.device,
             (unsigned int)p->endpoint.function);
    return 0;
}

const struct pci_backend *arch_pci_backend(void)
{
    return (s_ready_root_count > 0U) ? &s_aarch64_pci_backend : NULL;
}
