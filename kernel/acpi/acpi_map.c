/*
 * DUP-23: arch-neutral ACPI IOVA map/unmap orchestration (roadmap P2). The
 * kernel/arch/<arch>/acpi/acpi_arch.c implementations repeated the same
 * align -> lazy window init -> VA allocation -> per-page map with failure
 * rollback -> release sequence line for line; it now lives here exactly
 * once, with the architectures plugging in single-page callbacks via
 * acpi_map_ops_t.
 */
#include <acpi/acpi_iova.h>
#include <acpi/acpi_map.h>

#include <uacpi/kernel_api.h>

/*
 * Unlocked once-flag, matching the pre-refactor arch implementations: the
 * first map runs from single-threaded early table access on both
 * architectures, and acpi_iova_alloc_pages()/free_pages() carry their own
 * spinlock, so the only race is a redundant identical re-init before the
 * first allocation.
 */
static bool s_acpi_iova_ready;

static void acpi_map_ensure_iova_init(const acpi_map_ops_t *ops)
{
    if (!s_acpi_iova_ready) {
        if (ops->arch_init)
            ops->arch_init();
        acpi_iova_init(ops->iova_base);
        s_acpi_iova_ready = true;
    }
}

void *acpi_map_range(const acpi_map_ops_t *ops, uint64_t phys_addr, size_t len)
{
    uint64_t phys_base = 0;
    size_t   off = 0;
    size_t   num_pages = 0;

    if (!ops)
        return UACPI_MAP_FAILED;

    if (!acpi_iova_align_range(phys_addr, len, &phys_base, &off, &num_pages))
        return UACPI_MAP_FAILED;

    acpi_map_ensure_iova_init(ops);

    uint64_t va_base = acpi_iova_alloc_pages(num_pages);
    if (va_base == 0u)
        return UACPI_MAP_FAILED;

    uint64_t flags = ops->pte_flags_for_range(phys_base, num_pages);
    for (size_t i = 0; i < num_pages; i++) {
        uint64_t pa = phys_base + (uint64_t)i * ACPI_IOVA_PAGE_SIZE;
        uint64_t va = va_base + (uint64_t)i * ACPI_IOVA_PAGE_SIZE;
        if (ops->map_page(pa, va, flags) != 0) {
            for (size_t j = 0; j < i; j++)
                ops->unmap_page(va_base + (uint64_t)j * ACPI_IOVA_PAGE_SIZE);
            (void)acpi_iova_free_pages(va_base, num_pages);
            return UACPI_MAP_FAILED;
        }
    }

    return (void *)(uintptr_t)(va_base + (uint64_t)off);
}

void acpi_unmap_range(const acpi_map_ops_t *ops, void *virt_addr, size_t len)
{
    if (!ops || !virt_addr || virt_addr == UACPI_MAP_FAILED || len == 0)
        return;

    uint64_t va_base = 0;
    size_t   off = 0;
    size_t   num_pages = 0;

    if (!acpi_iova_align_range((uint64_t)(uintptr_t)virt_addr, len,
                               &va_base, &off, &num_pages))
        return;

    if (!acpi_iova_contains(va_base, num_pages))
        return;

    for (size_t i = 0; i < num_pages; i++)
        ops->unmap_page(va_base + (uint64_t)i * ACPI_IOVA_PAGE_SIZE);

    if (ops->post_unmap_sync)
        ops->post_unmap_sync();

    (void)acpi_iova_free_pages(va_base, num_pages);
}
