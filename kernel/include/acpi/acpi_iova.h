#ifndef _KERNEL_ACPI_IOVA_H
#define _KERNEL_ACPI_IOVA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Static-metadata 64 MiB 4 KiB-granularity VA window allocator for ACPI
 * mappings outside the HHDM (spec §4.1). Zero heap allocation so map/unmap
 * work identically pre-slab/pre-scheduler and post-init.
 */
#define ACPI_IOVA_PAGE_SIZE   UINT64_C(4096)
#define ACPI_IOVA_NUM_PAGES   16384u                    /* 64 MiB */
#define ACPI_IOVA_WINDOW_SIZE (ACPI_IOVA_NUM_PAGES * ACPI_IOVA_PAGE_SIZE)

/* Pure alignment + overflow helper shared by map and unmap. */
bool acpi_iova_align_range(uint64_t addr, size_t len,
                           uint64_t *aligned_base_out,
                           size_t *offset_out,
                           size_t *num_pages_out);

void     acpi_iova_init(uint64_t window_base);
uint64_t acpi_iova_alloc_pages(size_t num_pages);
bool     acpi_iova_free_pages(uint64_t va_base, size_t num_pages);
bool     acpi_iova_contains(uint64_t va_base, size_t num_pages);

#endif /* _KERNEL_ACPI_IOVA_H */
