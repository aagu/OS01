#ifndef _ARCH_MMU_H
#define _ARCH_MMU_H

/*
 * Arch MMU facade (mm-architecture-boundaries Task 2).
 *
 * Only two things are shared across architectures through this header:
 *   - ARCH_PAGE_OFFSET: the direct physical-map base of each port;
 *   - arch_flush_tlb_all(): each port's local full-TLB reload.
 *
 * Root/single-page primitives (arch_get_page_table, arch_switch_mm,
 * arch_flush_tlb_page) and the permission walkers live in the per-arch
 * <arch/<arch>/mmu.h>; direct callers include those.  This facade must
 * not leak descriptor codecs, raw roots or page-table implementation
 * details.
 */

#include <stdint.h>

#ifdef __x86_64__

// Higher-half base address for direct physical memory mapping.
// All physical RAM is mapped at this offset (256th PGD entry).
// Host backends compile the real walker with -DARCH_PAGE_OFFSET=0
// (identity mapping), so the default only applies when not provided.
#ifndef ARCH_PAGE_OFFSET
#define ARCH_PAGE_OFFSET 0xffff800000000000ULL
#endif

// Reload CR3 to flush entire TLB
static inline void arch_flush_tlb_all(void) {
#ifndef OS01_HOST_TEST
    uint64_t cr3;
    __asm__ __volatile__("movq %%cr3, %0; movq %0, %%cr3" : "=r"(cr3) :: "memory");
#endif
}

#elif defined(__aarch64__)

/* The page offset is defined exactly once, as the bare build-time
 * constant AARCH64_PAGE_OFFSET in boot_layout.h (shared with the
 * preprocessed assembly and linker script); the C facade casts it. */
#include <arch/aarch64/boot_layout.h>

#ifndef ARCH_PAGE_OFFSET
#define ARCH_PAGE_OFFSET ((uint64_t)AARCH64_PAGE_OFFSET)
#endif

static inline void arch_flush_tlb_all(void)
{
    __asm__ __volatile__("tlbi vmalle1 \n\t dsb sy \n\t isb" ::: "memory");
}

#else
#error "Unsupported architecture"
#endif

struct mm_struct;
/* Translate a page-aligned user virtual address in `mm` to its physical
 * page address.  Returns 0 if unmapped or invalid. */
uint64_t arch_user_va_to_phys(struct mm_struct *mm, uint64_t page_va);

#endif /* _ARCH_MMU_H */
