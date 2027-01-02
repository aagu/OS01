#ifndef _KERNEL_ACPI_MAP_H
#define _KERNEL_ACPI_MAP_H

#include <acpi/acpi_iova.h>

#include <stddef.h>
#include <stdint.h>

/*
 * DUP-23: arch-neutral ACPI IOVA mapping orchestration shared by both
 * kernel/arch/<arch>/acpi/acpi_arch.c implementations. The neutral layer
 * owns range alignment, lazy window initialization, VA allocation, the
 * per-page map loop with failure rollback, and the release path; each
 * architecture only supplies minimal single-page callbacks plus the
 * per-range memory attributes through acpi_map_ops_t.
 */

typedef struct acpi_map_ops {
    /* Arch-chosen 64 MiB ACPI IOVA window base; the first lazy map passes
     * it to acpi_iova_init(). */
    uint64_t iova_base;

    /* Optional one-time arch callback (x86_64 initializes its page-table
     * walker lock here), invoked inside the lazy-init region before the
     * first allocation. */
    void (*arch_init)(void);

    /* Memory attributes for [phys_base, phys_base + num_pages *
     * ACPI_IOVA_PAGE_SIZE), consumed by map_page() as page-table flags. */
    uint64_t (*pte_flags_for_range)(uint64_t phys_base, size_t num_pages);

    /* Map one 4 KiB page; 0 on success, negative errno on failure. */
    int (*map_page)(uint64_t phys, uint64_t virt, uint64_t flags);

    /* Unmap one 4 KiB page previously established by map_page(). */
    void (*unmap_page)(uint64_t virt);

    /* Optional full-system TLB sync after an unmap batch whose unmap_page
     * does not broadcast on its own (x86_64). NULL when unmap_page already
     * guarantees cross-CPU visibility (aarch64 arch_vmm_unmap_4k). */
    void (*post_unmap_sync)(void);
} acpi_map_ops_t;

/*
 * Map [phys_addr, phys_addr + len) into the arch ACPI IOVA window. Returns
 * the window base plus the page offset of phys_addr, or UACPI_MAP_FAILED.
 */
void *acpi_map_range(const acpi_map_ops_t *ops, uint64_t phys_addr, size_t len);

/* Release a mapping previously returned by acpi_map_range(). */
void acpi_unmap_range(const acpi_map_ops_t *ops, void *virt_addr, size_t len);

#endif /* _KERNEL_ACPI_MAP_H */
