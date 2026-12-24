#include <acpi/acpi_core.h>
#include <acpi/acpi_iova.h>
#include <arch/aarch64/mmu.h>
#include <arch/aarch64/ram.h>
#include <arch/aarch64/vmm_backend.h>
#include <errno.h>

#include <uacpi/kernel_api.h>

/*
 * Dedicated 64 MiB VA window outside AARCH64_PAGE_OFFSET direct map, following
 * AARCH64_FB_VIRT_BASE (0xffff900000000000) and AARCH64_CMD_DB_VIRT_BASE
 * (0xffff910000000000).
 */
#define AARCH64_ACPI_IOVA_BASE       UINT64_C(0xffff920000000000)
#define AARCH64_ACPI_HANDOFF_MAX_LEN UINT64_C(0x400000) /* 4 MiB */

static uint64_t s_aarch64_boot_rsdp;
static bool     s_a64_iova_ready;

static void a64_acpi_ensure_iova_init(void)
{
    if (!s_a64_iova_ready) {
        acpi_iova_init(AARCH64_ACPI_IOVA_BASE);
        s_a64_iova_ready = true;
    }
}

/*
 * Return true when [phys_base, phys_base + span) lies in normal RAM or the
 * UEFI-relocated ACPI table buffer (mapped Normal WB so unaligned table/AML
 * loads never fault), and false for MMIO ranges (mapped Device-nGnRnE).
 */
static bool a64_phys_is_normal_memory(uint64_t phys_base, size_t num_pages)
{
    uint64_t span = (uint64_t)num_pages * ACPI_IOVA_PAGE_SIZE;
    if (phys_base > UINT64_MAX - span)
        return false;
    uint64_t phys_end = phys_base + span;

    if (s_aarch64_boot_rsdp != 0u) {
        uint64_t hbase = s_aarch64_boot_rsdp & ~(ACPI_IOVA_PAGE_SIZE - 1u);
        uint64_t hend = (hbase <= UINT64_MAX - AARCH64_ACPI_HANDOFF_MAX_LEN)
                            ? (hbase + AARCH64_ACPI_HANDOFF_MAX_LEN)
                            : UINT64_MAX;
        if (phys_base >= hbase && phys_end <= hend)
            return true;
    }

    const struct aarch64_ram_map *rm = aarch64_ram_map_get();
    if (rm) {
        for (uint32_t i = 0u; i < rm->count && i < AARCH64_RAM_MAX_RANGES; i++) {
            if (phys_base >= rm->ranges[i].start &&
                phys_end <= rm->ranges[i].end)
                return true;
        }
    }

    return false;
}

void aarch64_acpi_set_rsdp(uint64_t rsdp_phys)
{
    s_aarch64_boot_rsdp = rsdp_phys;
}

uint64_t arch_acpi_get_rsdp(void)
{
    return s_aarch64_boot_rsdp;
}

/*
 * arch_vmm_map_4k_new() / arch_vmm_unmap_4k() on kernel_map acquire their own
 * page-table lock and issue SMP TLB shootdowns that require IRQs enabled, so
 * do not hold an irqsave spinlock across them; acpi_iova_* already serializes
 * disjoint VA range allocation.
 */
void *arch_acpi_map(uint64_t phys_addr, size_t len)
{
    uint64_t phys_base = 0;
    size_t off = 0;
    size_t num_pages = 0;

    if (!kernel_map)
        return UACPI_MAP_FAILED;

    if (!acpi_iova_align_range(phys_addr, len, &phys_base, &off, &num_pages))
        return UACPI_MAP_FAILED;

    a64_acpi_ensure_iova_init();

    uint64_t va_base = acpi_iova_alloc_pages(num_pages);
    if (va_base == 0u)
        return UACPI_MAP_FAILED;

    uint32_t vm_flags = a64_phys_is_normal_memory(phys_base, num_pages)
                            ? (VM_KERNEL_RW | VM_NO_EXEC)
                            : VM_DEVICE;

    for (size_t i = 0; i < num_pages; i++) {
        uint64_t pa = phys_base + (uint64_t)i * ACPI_IOVA_PAGE_SIZE;
        uint64_t va = va_base + (uint64_t)i * ACPI_IOVA_PAGE_SIZE;
        if (arch_vmm_map_4k_new(kernel_map, pa, va, vm_flags) != 0) {
            for (size_t j = 0; j < i; j++) {
                uint64_t undo_va = va_base + (uint64_t)j * ACPI_IOVA_PAGE_SIZE;
                (void)arch_vmm_unmap_4k(kernel_map, undo_va, NULL, NULL);
            }
            (void)acpi_iova_free_pages(va_base, num_pages);
            return UACPI_MAP_FAILED;
        }
    }

    return (void *)(uintptr_t)(va_base + (uint64_t)off);
}

void arch_acpi_unmap(void *virt_addr, size_t len)
{
    if (!virt_addr || virt_addr == UACPI_MAP_FAILED || len == 0 || !kernel_map)
        return;

    uint64_t va_base = 0;
    size_t off = 0;
    size_t num_pages = 0;

    if (!acpi_iova_align_range((uint64_t)(uintptr_t)virt_addr, len,
                               &va_base, &off, &num_pages))
        return;

    if (!acpi_iova_contains(va_base, num_pages))
        return;

    for (size_t i = 0; i < num_pages; i++) {
        uint64_t va = va_base + (uint64_t)i * ACPI_IOVA_PAGE_SIZE;
        (void)arch_vmm_unmap_4k(kernel_map, va, NULL, NULL);
    }

    (void)acpi_iova_free_pages(va_base, num_pages);
}

int arch_acpi_io_read8(uint16_t port, uint8_t *out)
{
    (void)port;
    (void)out;
    return -ENOTSUP;
}

int arch_acpi_io_read16(uint16_t port, uint16_t *out)
{
    (void)port;
    (void)out;
    return -ENOTSUP;
}

int arch_acpi_io_read32(uint16_t port, uint32_t *out)
{
    (void)port;
    (void)out;
    return -ENOTSUP;
}

int arch_acpi_io_write8(uint16_t port, uint8_t value)
{
    (void)port;
    (void)value;
    return -ENOTSUP;
}

int arch_acpi_io_write16(uint16_t port, uint16_t value)
{
    (void)port;
    (void)value;
    return -ENOTSUP;
}

int arch_acpi_io_write32(uint16_t port, uint32_t value)
{
    (void)port;
    (void)value;
    return -ENOTSUP;
}

int arch_acpi_irq_install(uint32_t gsi, arch_acpi_irq_trampoline_t trampoline,
                          void *slot, void **out_handle)
{
    (void)gsi;
    (void)trampoline;
    (void)slot;
    if (out_handle)
        *out_handle = NULL;
    return -ENOTSUP;
}

int arch_acpi_irq_uninstall(uint32_t gsi, void *handle)
{
    (void)gsi;
    (void)handle;
    return -ENOTSUP;
}
