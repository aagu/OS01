#ifndef _KERNEL_PMM_H
#define _KERNEL_PMM_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <memory/memory_map.h>

#define PAGE_1G_SHIFT  30
#define PAGE_2M_SHIFT  21
#define PAGE_4K_SHIFT  12

#define PAGE_2M_SIZE (1UL << PAGE_2M_SHIFT)
#define PAGE_4K_SIZE (1UL << PAGE_4K_SHIFT)

#define PAGE_2M_MASK	(~ (PAGE_2M_SIZE - 1))
#define PAGE_4K_MASK	(~ (PAGE_4K_SIZE - 1))

#define PAGE_2M_ALIGN(addr) (((unsigned long)(addr) + PAGE_2M_SIZE - 1) & PAGE_2M_MASK)
#define PAGE_4K_ALIGN(addr)	(((unsigned long)(addr) + PAGE_4K_SIZE - 1) & PAGE_4K_MASK)
#define ZONE_DMA      (1 << 0)
#define ZONE_NORMAL   (1 << 1)
#define ZONE_UNMAPPED (1 << 2)

// mapped=1, un-mapped=0
#define PG_PTable_Mapped (1 << 0)
// init-code=1, normal-code/data=0
#define PG_Kernel_Init   (1 << 1)
// device=1, memory=0
#define PG_Device        (1 << 2)
// kernel=1, user=0
#define PG_Kernel        (1 << 3)
// shared=1, single-sue=0
#define PG_Shared        (1 << 4)
// 2 MiB frame backing a 4 KiB subpage_pool (O(1) lookup via PMMngr.pages_struct)
#define PG_SubpagePool   (1UL << 5)

struct Physical_Memory_Manager{
    uint64_t * bits_map;
    uint64_t   bits_size;
    uint64_t   bits_length;

    struct Page * pages_struct;
    uint64_t pages_size;
    uint64_t pages_length;
    uint64_t lowest_ram;

    struct Zone * zones_struct;
    uint64_t zones_size;
    uint64_t zones_length;

    uint64_t start_code, end_code, end_data, end_rodata, start_brk;
    
    uint64_t end_of_struct;
};

struct Page
{
    struct Zone * zone_struct;
    uint64_t phy_address;
    uint64_t attribute;
    uint64_t reference_count;
    uint64_t age;
};

extern uint32_t ZONE_DMA_INDEX;
extern uint32_t ZONE_NORMAL_INDEX;   //low 1GB RAM, mapped in pagetable
extern uint32_t ZONE_UNMAPPED_INDEX; //above 1GB RAM, unmapped in pagetable

#define MAX_NR_ZONES 10 //max zone

struct Zone
{
    struct Page * pages_group;
    uint64_t pages_length;

    uint64_t zone_start_address;
    uint64_t zone_end_address;
    uint64_t zone_length;
    uint64_t attribute;

    struct Physical_Memory_Manager * manager_struct;

    uint64_t page_using_count;
    uint64_t page_free_count;

    uint64_t total_pages_link;
};

uint64_t page_init(struct Page * page, uint64_t flags);
struct Page * alloc_pages(int32_t zone_select, uint64_t number, uint64_t page_flags);
struct Page * alloc_pages_in_range(int32_t zone_select, uint64_t number, uint64_t page_flags,
                                   uint64_t min_pa, uint64_t limit_pa);
void free_pages(struct Page * page,int32_t number);
uint64_t page_clean(struct Page * page);

// 4KB subpage allocator — 2MB pool split into 512 4KB slots with bitmap
uint64_t alloc_4k_page(void);
uint64_t alloc_4k_page_in_range(uint64_t min_pa, uint64_t limit_pa);
void     free_4k_page(uint64_t phys);

// COW refcount helpers — acquire subpage_lock internally
void     page_cow_get(uint64_t phys);
bool     page_cow_put(uint64_t phys);   // returns true when count reaches 0
uint16_t page_cow_refs(uint64_t phys);

// Checked COW reference contract used by the AArch64 M4 sharing paths.
// Both reject a zero/misaligned/out-of-pool address, the reserved pool
// metadata slot and an unallocated slot with -EINVAL; the count is
// maintained under subpage_lock.  acquire(first_share=true) requires a
// private page (count 0) and establishes the two references in one
// step; acquire(false) adds one reference to an already-shared page.
// A count at UINT16_MAX is -EOVERFLOW and is left unchanged.  release
// decrements and reports through *last whether the count reached zero;
// a zero count is -EINVAL.  The caller's policy decides whether a
// last-reference page is freed or returned to exclusive ownership.
int      pmm_cow_acquire(uint64_t phys, bool first_share);
int      pmm_cow_release(uint64_t phys, bool *last);

bool pmm_4k_page_allocated(uint64_t phys);
/* O(1) lock-free pointer to the 32-bit per-4K-page metadata word in slot 0 of
 * the owning subpage_pool. Returns NULL for non-pool, misaligned, slot 0, or
 * unallocated pages. Caller must hold ownership/lifetime of `phys`. */
uint32_t *pmm_4k_meta_ptr(uint64_t phys);
#if AARCH64_EL0_TEST || defined(AARCH64_USER_RUNTIME_TEST)
uint64_t pmm_probe_4k_allocated_count(void);
#endif

/* Locked PMM usage snapshot (monitor design spec §4.1).  pmm_get_stats
 * sums the Zone counters once under the allocator-internal pmm_lock —
 * the lock is NOT exported.  All fields are bytes (64-bit); the first
 * version deliberately does NOT export subpage-pool metrics
 * (pool_reserved/allocated/reusable).  managed_bytes == 0 means the
 * snapshot is unavailable; judging that is the caller's job. */
struct pmm_stats {
    uint64_t managed_bytes;
    uint64_t reserved_bytes;  /* PMM 已占用，含池保留页 */
    uint64_t free_bytes;
};

void pmm_get_stats(struct pmm_stats *out);

#endif