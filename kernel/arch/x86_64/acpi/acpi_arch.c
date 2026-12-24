#include <acpi/acpi_core.h>
#include <acpi/acpi_iova.h>
#include <arch/x86_64/boot.h>
#include <arch/x86_64/mmu.h>
#include <arch/x86_64/pte.h>
#include <arch/x86_64/vmm.h>

#include <uacpi/kernel_api.h>

/*
 * Dedicated 64 MiB VA window outside HHDM (PGD[256]) and well below KASAN
 * shadow (PML4[476+]), so ACPI mappings never split 2 MiB HHDM huge pages.
 */
#define X86_ACPI_IOVA_BASE UINT64_C(0xffff920000000000)

static bool s_x86_iova_ready;

static void x86_acpi_ensure_iova_init(void)
{
    if (!s_x86_iova_ready) {
        acpi_iova_init(X86_ACPI_IOVA_BASE);
        s_x86_iova_ready = true;
    }
}

uint64_t arch_acpi_get_rsdp(void)
{
    return arch_boot_rsdp;
}

void *arch_acpi_map(uint64_t phys_addr, size_t len)
{
    uint64_t phys_base = 0;
    size_t off = 0;
    size_t num_pages = 0;

    if (!kernel_map)
        return UACPI_MAP_FAILED;

    if (!acpi_iova_align_range(phys_addr, len, &phys_base, &off, &num_pages))
        return UACPI_MAP_FAILED;

    x86_acpi_ensure_iova_init();

    uint64_t va_base = acpi_iova_alloc_pages(num_pages);
    if (va_base == 0u)
        return UACPI_MAP_FAILED;

    uint64_t pte_flags = PAGE_KERNEL_PTE | PAGE_CACHE_DISABLE | PAGE_WRITE_THROUGH;
    for (size_t i = 0; i < num_pages; i++) {
        uint64_t pa = phys_base + (uint64_t)i * ACPI_IOVA_PAGE_SIZE;
        uint64_t va = va_base + (uint64_t)i * ACPI_IOVA_PAGE_SIZE;
        if (x86_vmm_map_4k(kernel_map, pa, va, pte_flags) != 0) {
            for (size_t j = 0; j < i; j++) {
                uint64_t undo_va = va_base + (uint64_t)j * ACPI_IOVA_PAGE_SIZE;
                (void)x86_vmm_take_4k(kernel_map, undo_va);
                arch_flush_tlb_page((uintptr_t)undo_va);
            }
            (void)acpi_iova_free_pages(va_base, num_pages);
            return UACPI_MAP_FAILED;
        }
        arch_flush_tlb_page((uintptr_t)va);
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
        (void)x86_vmm_take_4k(kernel_map, va);
        arch_flush_tlb_page((uintptr_t)va);
    }

    (void)acpi_iova_free_pages(va_base, num_pages);
}
