/* kernel/memory/pmm.c — physical memory manager.
 *
 * Arch-neutral pmm_init body (RAM-relative indexing + clamp). Public
 * surface (alloc_pages, free_pages, alloc_4k_page, free_4k_page,
 * page_cow_*) is preserved byte-for-byte; only pmm_init changes form.
 * Two private-helper color_printk calls in get_page_attribute and
 * set_page_attribute are replaced with log_err.
 */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <errno.h>
#include <string.h>
#include <list.h>
#include <core/bootinfo.h>
#include <log/log.h>
#include <arch/cpu.h>     /* arch_cpu_halt — required for fatal paths */
#include <memory/memory_map.h>
#include <memory/pmm.h>
#include <memory/pmm_boot.h>      /* checked PMM metadata layout (Task 1) */
#include <memory/pmm_arch.h>      /* range-based boot reservation + claim
                                   * (Task 2): pmm_arch_boot_reservations,
                                   * pmm_reserve_boot_ranges,
                                   * pmm_claim_free_frame,
                                   * pmm_arch_normalize, pmm_arch_zone_split */
#include <memory/slab.h>
#include <memory/memory.h>       /* Virt_To_Phy, Phy_To_Virt */
#include <core/printk.h>       /* color_printk (public surface) */
#include <core/debug.h>        /* debug_mm (existing call sites) */
#include <arch/spinlock.h>
#include <kernel.h>              /* container_of */

uint64_t page_init(struct Page * page, uint64_t flags)
{
    page->attribute |= flags;

    if (!page->reference_count || (page->attribute & PG_Shared))
    {
        page->reference_count++;
        page->zone_struct->total_pages_link++;
    }
    return 1;
}

uint64_t page_clean(struct Page * page)
{
    page->reference_count--;
    page->zone_struct->total_pages_link--;

    if (!page->reference_count)
    {
        page->attribute &= PG_PTable_Mapped;
    }
    return 1;
}

uint64_t get_page_attribute(struct Page *page)
{
    if (page == NULL)
    {
        log_err("get_page_attribute() ERROR: page == NULL\n");
        return 0;
    }
    else
    {
        return page->attribute;
    }
}

uint64_t set_page_attribute(struct Page * page, uint64_t flags)
{
    if (page == NULL)
    {
        log_err("set_page_attribute() ERROR: page == NULL\n");
        return 0;
    }
    else
    {
        page->attribute = flags;
        return 1;
    }
}

struct Physical_Memory_Manager PMMngr = {0};

uint32_t ZONE_DMA_INDEX;
uint32_t ZONE_NORMAL_INDEX;
uint32_t ZONE_UNMAPPED_INDEX;

#define SUBPAGE_4K_COUNT (PAGE_2M_SIZE / PAGE_4K_SIZE)  // 512

struct subpage_pool {
    list_t      list;
    uint64_t    base_phys;
    uint64_t    bitmap[SUBPAGE_4K_COUNT / 64];
    uint32_t    alloc_count;
    uint16_t    cow_count[SUBPAGE_4K_COUNT];  // COW refcount: how many COW PTEs map each 4KB slot
    uint32_t    page_meta[SUBPAGE_4K_COUNT];  // Per-4K-page atomic metadata word (accessed via __atomic_*)
};

_Static_assert(sizeof(struct subpage_pool) <= PAGE_4K_SIZE,
               "subpage_pool must fit within slot 0 (4 KiB)");

static list_t      subpage_pools = { .prev = &subpage_pools, .next = &subpage_pools };
static spinlock_T  subpage_lock = SPINLOCK_INIT;
static spinlock_T  pmm_lock     = SPINLOCK_INIT;

// Initialized explicitly in pmm_init() after slab_init().
// Do NOT use lazy init — SMP race on first concurrent alloc_4k_page().

void pmm_init(const struct boot_context *ctx)
{
    /* Real guard. Prior implementations used an NDEBUG'd assert which
     * left pmm_init re-entrant in release builds. */
    static int pmm_initialized = 0;
    if (pmm_initialized) {
        log_err("[smp] FATAL: pmm_init called twice\n");
        arch_cpu_halt();
    }
    if (!ctx) {
        log_err("[smp] FATAL: pmm_init null ctx\n");
        arch_cpu_halt();
    }
    if (!boot_context_valid(ctx)) {
        log_err("[smp] FATAL: pmm_init invalid handoff\n");
        arch_cpu_halt();
    }
    if ((ctx->flags & BOOT_CONTEXT_HAS_MEMORY_MAP) == 0) {
        log_err("[smp] FATAL: pmm_init invalid handoff\n");
        arch_cpu_halt();
    }
    /* Per-format entry_size / format validation lives in each arch's
     * pmm_arch_normalize: x86_64 checks `format == E820 && entry_size
     * >= sizeof(struct E820_ENTRY)`; aarch64 checks `format == UEFI_RAW
     * && entry_size >= AARCH64_UEFI_DESCRIPTOR_PREFIX_SIZE`. Both return
     * 0 on mismatch, which the caller below translates to FATAL. */

    /* Step 1: adapter -> MEMORY_RANGE[] */
    struct MEMORY_RANGE scratch[MEMORY_RANGE_MAX];
    size_t n = pmm_arch_normalize(ctx, scratch);
    if (n == 0) {
        log_err("[smp] FATAL: pmm_arch_normalize returned no ranges\n");
        arch_cpu_halt();
    }

    /* Step 2: compute TotalMem, lowest_ram, highest_ram. */
    uint64_t TotalMem = 0;
    uint64_t lowest_ram  = UINT64_MAX;
    uint64_t highest_ram = 0;
    for (size_t i = 0; i < n; i++) {
        if (scratch[i].type != MEMORY_TYPE_RAM) continue;
        uint64_t s = scratch[i].phys_start;
        uint64_t e = scratch[i].phys_end;
        TotalMem += (e - s);
        uint64_t s_aligned = s & ~(MEMORY_RANGE_GRANULE - 1);
        if (s_aligned < lowest_ram)  lowest_ram  = s_aligned;
        uint64_t e_aligned = (e + MEMORY_RANGE_GRANULE - 1) & ~(MEMORY_RANGE_GRANULE - 1);
        if (e_aligned > highest_ram) highest_ram = e_aligned;
    }
    if (TotalMem == 0) {
        log_err("[smp] FATAL: no usable RAM after exclusions\n");
        arch_cpu_halt();
    }
    PMMngr.lowest_ram = lowest_ram;
    uint64_t ram_span_pages = (highest_ram - lowest_ram) / MEMORY_RANGE_GRANULE;
    if (ram_span_pages == 0) ram_span_pages = 1;   /* floor 1 */

    /* Step 3: allocate bits_map, pages_struct, zones_struct from start_brk.
     * Use the shared checked calculator (kernel/memory/pmm_boot.c) for
     * every offset, length and trailing tail. The calculator's offsets
     * are relative to the caller-aligned base_va; production pmm.c
     * aligns start_brk up to 4 KiB before assigning bits_map. */
    uint64_t brk = (PMMngr.start_brk + 0xFFFUL) & ~0xFFFUL;
    struct pmm_layout layout;
    int rc = pmm_layout_calculate(brk, ram_span_pages, &layout);
    if (rc != 0) {
        log_err("[smp] FATAL: pmm_layout_calculate failed (rc=%d)\n", rc);
        arch_cpu_halt();
    }
    if (layout.total_bytes == 0) {
        log_err("[smp] FATAL: pmm_layout_calculate returned zero total_bytes\n");
        arch_cpu_halt();
    }
    PMMngr.bits_map      = (uint64_t *)(brk + layout.bits_map_off);
    PMMngr.bits_size     = ram_span_pages;
    PMMngr.bits_length   = layout.bits_length;
    memset(PMMngr.bits_map, 0xff, PMMngr.bits_length);
    PMMngr.pages_struct  = (struct Page *)(brk + layout.pages_struct_off);
    PMMngr.pages_size    = ram_span_pages;
    PMMngr.pages_length  = layout.pages_length;
    memset(PMMngr.pages_struct, 0, PMMngr.pages_length);
    PMMngr.zones_struct  = (struct Zone *)(brk + layout.zones_struct_off);
    PMMngr.zones_size    = 0;
    PMMngr.zones_length  = layout.zones_length;
    memset(PMMngr.zones_struct, 0, PMMngr.zones_length);

    /* Step 4: walk RAM ranges, create zones. RAM-relative indexing:
     * pages_group = pages_struct + ((start - lowest_ram) >> 21), and the
     * bits_map bit is at ((start - lowest_ram) >> 21) + j. On x86_64
     * lowest_ram = 0 so this collapses to the legacy p->phy_address >> 21
     * indexing. */
    for (size_t i = 0; i < n; i++) {
        if (scratch[i].type != MEMORY_TYPE_RAM) continue;
        uint64_t start = (scratch[i].phys_start + MEMORY_RANGE_GRANULE - 1) & ~(MEMORY_RANGE_GRANULE - 1);
        uint64_t end   = scratch[i].phys_end & ~(MEMORY_RANGE_GRANULE - 1);
        if (end <= start) continue;
        if (PMMngr.zones_size >= MAX_NR_ZONES) continue;
        struct Zone *z = PMMngr.zones_struct + PMMngr.zones_size;
        PMMngr.zones_size++;
        z->zone_start_address = start;
        z->zone_end_address   = end;
        z->zone_length        = end - start;
        z->page_using_count = 0;
        z->page_free_count  = (end - start) >> 21;   /* PAGE_2M_SHIFT */
        z->total_pages_link = 0;
        z->attribute = 0;
        z->manager_struct = &PMMngr;
        z->pages_length = (end - start) >> 21;
        z->pages_group  = (struct Page *)(PMMngr.pages_struct + ((start - lowest_ram) >> 21));
        uint64_t zone_bit_base = (start - lowest_ram) >> 21;
        struct Page *p = z->pages_group;
        for (uint64_t j = 0; j < z->pages_length; j++, p++) {
            p->zone_struct = z;
            p->phy_address = start + ((uint64_t)j << 21);
            p->attribute = 0;
            p->reference_count = 0;
            p->age = 0;
            /* RAM-relative bit index: zone base + local j. */
            uint64_t rel_idx = zone_bit_base + j;
            *(PMMngr.bits_map + (rel_idx >> 6)) ^= 1UL << (rel_idx % 64);
        }
    }

    /* end_of_struct must be assigned BEFORE Step 7, because Step 7
     * computes the kernel-image walk bound from it. The shared
     * calculator already produced end_of_struct_off (the relative
     * offset from aligned brk); convert to an absolute pointer. */
    PMMngr.end_of_struct = brk + layout.end_of_struct_off;

    /* Compute the absolute PA of end_of_struct for the boot-reservation
     * strategy. pmm_layout_calculate does not populate this field
     * (Virt_To_Phy is arch-specific) — the default pmm_arch_boot_reservations
     * reads it to build the legacy prefix [0, ceil2M(metadata_end_pa)). */
    layout.metadata_end_pa = Virt_To_Phy(PMMngr.end_of_struct);

    /* Reserve every represented RAM frame the boot strategy requests.
     * Default strategy returns the legacy prefix [0, ceil2M(metadata_end_pa));
     * aarch64's strong override (Task 3) will append arena ranges
     * inside its representative zone. The helper walks pages_struct
     * once, skipping holes (NULL zone_struct), and idempotently flips
     * bitmap + counters + page_init flags only on free→reserved
     * transitions — second-call identical input is a no-op. */
    struct pmm_phys_range boot_ranges[4];
    size_t range_count = 0;
    int brc = pmm_arch_boot_reservations(&layout, boot_ranges,
                                         sizeof(boot_ranges) / sizeof(boot_ranges[0]),
                                         &range_count);
    if (brc != 0) {
        log_err("[smp] FATAL: pmm_arch_boot_reservations failed (rc=%d)\n", brc);
        arch_cpu_halt();
    }
    brc = pmm_reserve_boot_ranges(&PMMngr, boot_ranges, range_count);
    if (brc != 0) {
        log_err("[smp] FATAL: pmm_reserve_boot_ranges failed (rc=%d)\n", brc);
        arch_cpu_halt();
    }

    /* Step 7: zone index computation. */
    ZONE_DMA_INDEX = 0;
    ZONE_NORMAL_INDEX = (PMMngr.zones_size > 0) ? (PMMngr.zones_size - 1) : 0;
    ZONE_UNMAPPED_INDEX = 0;
    uint64_t threshold = pmm_arch_zone_split();
    for (uint32_t zi = 0; zi < PMMngr.zones_size; zi++) {
        struct Zone *z = PMMngr.zones_struct + zi;
        if (z->zone_start_address >= threshold && ZONE_UNMAPPED_INDEX == 0) {
            ZONE_UNMAPPED_INDEX = zi;
            ZONE_NORMAL_INDEX = (zi > 0) ? (zi - 1) : 0;
        }
    }

    /* Step 8: slab + subpage pools. */
    slab_init();
    list_init(&subpage_pools);

    pmm_initialized = 1;
}

/*
    number: pages to alloc, must < 64
    zone_select: zone select from DMA, Mapped in Pagetable, Unmapped in Pagetable
    page_flags: struct Page flags
*/
static struct Page * alloc_pages_bounded(int32_t zone_select, uint64_t number,
                                         uint64_t min_pa, uint64_t limit_pa)
{
    if (number == 0 || number > 64 || min_pa >= limit_pa)
    {
        log_err("alloc_pages() ERROR: number or range is invalid\n");
        return NULL;
    }

    int32_t zone_start = 0;
    int32_t zone_end = 0;
    uint64_t attribute = 0;
    uint64_t page = 0;
    uint64_t flags = spin_lock_irqsave(&pmm_lock);

    switch (zone_select)
    {
    case ZONE_DMA:
        zone_start = 0;
        zone_end = ZONE_DMA_INDEX;
        attribute = PG_PTable_Mapped;
        break;
    case ZONE_NORMAL:
        zone_start = ZONE_DMA_INDEX;
        zone_end = ZONE_NORMAL_INDEX;
        attribute = PG_PTable_Mapped;
        break;
    case ZONE_UNMAPPED:
        zone_start = ZONE_UNMAPPED_INDEX;
        zone_end = PMMngr.zones_size - 1;
        attribute = 0;
        break;
    default:
        spin_unlock_irqrestore(&pmm_lock, flags);
        log_err("alloc_pages() ERROR: zone_select index is invalid\n");
        return NULL;
    }

    uint64_t span_bytes = number * PAGE_2M_SIZE;
    int32_t i;
    for (i = zone_start; i <= zone_end; i++)
    {
        struct Zone * z;
        uint64_t j;
        uint64_t start, end;
        uint64_t tmp;

        if ((PMMngr.zones_struct + i)->page_free_count < number)
            continue;
        z = PMMngr.zones_struct + i;
        if (z->zone_end_address <= min_pa || z->zone_start_address >= limit_pa)
            continue;

        start = (uint64_t)(z->pages_group - PMMngr.pages_struct);
        end = start + (z->zone_end_address >> PAGE_2M_SHIFT)
                    - (z->zone_start_address >> PAGE_2M_SHIFT);

        tmp = 64 - start % 64;

        for (j = start; j < end; j += j % 64 ? tmp: 64)
        {
            uint64_t * p = PMMngr.bits_map + (j >> 6);
            uint64_t k = 0;
            uint64_t shift = j % 64;

            uint64_t num = (1UL << number) - 1;

            for (k = shift; k < 64; k++)
            {
                if (!((k ? ((*p >> k) | (*(p + 1) << (64 - k))) : *p) & (num)))
                {
                    uint64_t cand = j + k - shift;
                    if (cand + number > end)
                        continue;
                    uint64_t first_pa = (PMMngr.pages_struct + cand)->phy_address;
                    if (first_pa < min_pa || first_pa >= limit_pa ||
                        span_bytes > limit_pa - first_pa)
                        continue;

                    uint32_t l;
                    page = cand;
                    for (l = 0; l < number; l++)
                    {
                        struct Page * pageptr = PMMngr.pages_struct + page + l;
                        uint64_t rel_idx = (uint64_t)(pageptr - PMMngr.pages_struct);
                        *(PMMngr.bits_map + (rel_idx >> 6)) |= 1UL << (rel_idx % 64);
                        z->page_using_count++;
                        z->page_free_count--;
                        pageptr->attribute = attribute;
                    }
                    goto find_free_pages;
                }
            }
        }
    }

    spin_unlock_irqrestore(&pmm_lock, flags);
    log_err("alloc_pages() ERROR: no page can alloc\n");
    return NULL;

find_free_pages:
    spin_unlock_irqrestore(&pmm_lock, flags);
    return (struct Page *)(PMMngr.pages_struct + page);
}

struct Page * alloc_pages(int32_t zone_select, uint64_t number, uint64_t page_flags __attribute__((unused)))
{
    return alloc_pages_bounded(zone_select, number, 0ULL, UINT64_MAX);
}

struct Page * alloc_pages_in_range(int32_t zone_select, uint64_t number,
                                   uint64_t page_flags __attribute__((unused)),
                                   uint64_t min_pa, uint64_t limit_pa)
{
    return alloc_pages_bounded(zone_select, number, min_pa, limit_pa);
}

/*
	page: free page start from this pointer
	number: number < 64
*/

void free_pages(struct Page * page,int32_t number)
{
	int i = 0;
	uint64_t flags = spin_lock_irqsave(&pmm_lock);

	if(page == NULL)
	{
		spin_unlock_irqrestore(&pmm_lock, flags);
		log_err("free_pages() ERROR: page is invalid\n");
		return ;
	}

	if(number >= 64 || number <= 0)
	{
		spin_unlock_irqrestore(&pmm_lock, flags);
		log_err("free_pages() ERROR: number is invalid\n");
		return ;
	}

	for(i = 0;i<number;i++,page++)
	{
		/* bits_map is RAM-relative (see alloc_pages and pmm_init
		 * Step 4); pages_struct is densely packed in the same
		 * order, so (page - pages_struct) is the right index. */
		uint64_t rel_idx = (uint64_t)(page - PMMngr.pages_struct);
		*(PMMngr.bits_map + (rel_idx >> 6)) &= ~(1UL << (rel_idx % 64));
		page->zone_struct->page_using_count--;
		page->zone_struct->page_free_count++;
		page->attribute = 0;
	}
	spin_unlock_irqrestore(&pmm_lock, flags);
}

/* ── Locked usage snapshot (monitor design spec §4.1) ─────────
 *
 * One pmm_lock acquisition; the Zone counters are summed into a
 * local and copied out AFTER the unlock, so the caller can format
 * the bytes without holding (or even seeing) the allocator lock.
 * Lock discipline:
 *   - no allocation and no formatting inside the lock (any stats
 *     path must never allocate a temporary buffer under a lock);
 *   - subpage_lock is NOT taken here, and never in reverse order —
 *     a future joint-consistency snapshot must follow the existing
 *     allocation-path order subpage_lock -> pmm_lock;
 *   - subpage-pool metrics are deliberately NOT exported in this
 *     first version.
 * T == U + F holds for a consistent snapshot; T == 0 means the
 * snapshot is unavailable (the caller judges that). */
void pmm_get_stats(struct pmm_stats *out)
{
    if (!out)
        return;

    struct pmm_stats acc = { 0, 0, 0 };
    uint64_t flags = spin_lock_irqsave(&pmm_lock);

    for (uint64_t i = 0; i < PMMngr.zones_size; i++)
    {
        const struct Zone *z = PMMngr.zones_struct + i;
        acc.managed_bytes  += (uint64_t)z->pages_length     * PAGE_2M_SIZE;
        acc.reserved_bytes += (uint64_t)z->page_using_count * PAGE_2M_SIZE;
        acc.free_bytes     += (uint64_t)z->page_free_count  * PAGE_2M_SIZE;
    }

    spin_unlock_irqrestore(&pmm_lock, flags);

    out->managed_bytes  = acc.managed_bytes;
    out->reserved_bytes = acc.reserved_bytes;
    out->free_bytes     = acc.free_bytes;
}

/* O(1) RAM-hole-safe lookup of the 2 MiB subpage_pool containing `phys`.
 * Safe to call lock-free once pmm_init() has populated PMMngr.pages_struct. */
static struct subpage_pool *pmm_subpage_pool_lookup(uint64_t phys)
{
    if (!PMMngr.pages_struct || PMMngr.pages_size == 0)
        return NULL;
    uint64_t lowest = PMMngr.lowest_ram ? PMMngr.lowest_ram
                                        : PMMngr.pages_struct[0].phy_address;
    uint64_t base_pa = phys & PAGE_2M_MASK;
    if (base_pa < lowest)
        return NULL;
    uint64_t idx = (base_pa - lowest) >> PAGE_2M_SHIFT;
    if (idx >= PMMngr.pages_size)
        return NULL;
    struct Page *pg = &PMMngr.pages_struct[idx];
    if (pg->zone_struct == NULL || pg->phy_address != base_pa)
        return NULL;
    if ((__atomic_load_n(&pg->attribute, __ATOMIC_ACQUIRE) & PG_SubpagePool) == 0)
        return NULL;
    return (struct subpage_pool *)Phy_To_Virt(base_pa);
}

// Find the subpage_pool containing phys, or NULL.  Must be called with
// subpage_lock held.  Uses O(1) pages_struct lookup in production and falls
// back to the subpage_pools list only when pages_struct is absent (early/host).
static struct subpage_pool *find_pool_locked(uint64_t phys)
{
    struct subpage_pool *fast = pmm_subpage_pool_lookup(phys);
    if (fast)
        return fast;
    list_t *pos = subpage_pools.next;
    while (pos != &subpage_pools) {
        struct subpage_pool *pool =
            container_of(pos, struct subpage_pool, list);
        if (phys >= pool->base_phys &&
            phys < pool->base_phys + PAGE_2M_SIZE)
            return pool;
        pos = pos->next;
    }
    return NULL;
}

// COW refcount helpers
// All acquire subpage_lock internally.  Caller must hold no locks.

void page_cow_get(uint64_t phys)
{
    uint64_t flags = spin_lock_irqsave(&subpage_lock);
    struct subpage_pool *pool = find_pool_locked(phys);
    if (pool) {
        int slot = (int)((phys - pool->base_phys) >> PAGE_4K_SHIFT);
        pool->cow_count[slot]++;
    }
    spin_unlock_irqrestore(&subpage_lock, flags);
}

bool page_cow_put(uint64_t phys)
{
    bool reached_zero = false;
    uint64_t flags = spin_lock_irqsave(&subpage_lock);
    struct subpage_pool *pool = find_pool_locked(phys);
    if (pool) {
        int slot = (int)((phys - pool->base_phys) >> PAGE_4K_SHIFT);
        if (pool->cow_count[slot] > 0) {
            pool->cow_count[slot]--;
            if (pool->cow_count[slot] == 0)
                reached_zero = true;
        }
    }
    spin_unlock_irqrestore(&subpage_lock, flags);
    return reached_zero;
}

uint16_t page_cow_refs(uint64_t phys)
{
    uint16_t refs = 0;
    uint64_t flags = spin_lock_irqsave(&subpage_lock);
    struct subpage_pool *pool = find_pool_locked(phys);
    if (pool) {
        int slot = (int)((phys - pool->base_phys) >> PAGE_4K_SHIFT);
        refs = pool->cow_count[slot];
    }
    spin_unlock_irqrestore(&subpage_lock, flags);
    return refs;
}

/* Resolve phys to an allocated, non-metadata subpage slot.  Called with
 * subpage_lock held; returns -EINVAL for a zero/misaligned address, an
 * address outside every managed pool, the reserved slot 0 or a slot
 * whose allocation bit is clear.  Pool membership is the physical-range
 * bound — the host fixture maps host memory into the pool the same way
 * the real allocator records Phy_To_Virt-able pages. */
static int cow_slot_locked(uint64_t phys, struct subpage_pool **pool_out,
                           uint32_t *slot_out)
{
    if (!phys || (phys & (PAGE_4K_SIZE - 1)))
        return -EINVAL;

    struct subpage_pool *pool = find_pool_locked(phys);
    if (!pool)
        return -EINVAL;

    uint32_t slot = (uint32_t)((phys - pool->base_phys) >> PAGE_4K_SHIFT);
    /* Slot 0 stores the pool metadata and is never a user page. */
    if (slot == 0 || slot >= SUBPAGE_4K_COUNT)
        return -EINVAL;
    if ((pool->bitmap[slot / 64] & (UINT64_C(1) << (slot % 64))) == 0)
        return -EINVAL;

    *pool_out = pool;
    *slot_out = slot;
    return 0;
}

int pmm_cow_acquire(uint64_t phys, bool first_share)
{
    uint64_t flags = spin_lock_irqsave(&subpage_lock);

    struct subpage_pool *pool;
    uint32_t slot;
    int rc = cow_slot_locked(phys, &pool, &slot);
    if (rc) {
        spin_unlock_irqrestore(&subpage_lock, flags);
        return rc;
    }

    uint16_t count = pool->cow_count[slot];
    if (first_share) {
        /* A first share must start from exclusive ownership. */
        if (count != 0) {
            spin_unlock_irqrestore(&subpage_lock, flags);
            return -EINVAL;
        }
        pool->cow_count[slot] = 2;
    } else {
        /* An already-shared page (even down to one reference) gains
         * exactly one reference; a private page must use first_share. */
        if (count == 0) {
            spin_unlock_irqrestore(&subpage_lock, flags);
            return -EINVAL;
        }
        if (count == UINT16_MAX) {
            spin_unlock_irqrestore(&subpage_lock, flags);
            return -EOVERFLOW;
        }
        pool->cow_count[slot] = (uint16_t)(count + 1);
    }

    spin_unlock_irqrestore(&subpage_lock, flags);
    return 0;
}

int pmm_cow_release(uint64_t phys, bool *last)
{
    if (last)
        *last = false;

    uint64_t flags = spin_lock_irqsave(&subpage_lock);

    struct subpage_pool *pool;
    uint32_t slot;
    int rc = cow_slot_locked(phys, &pool, &slot);
    if (rc) {
        spin_unlock_irqrestore(&subpage_lock, flags);
        return rc;
    }

    uint16_t count = pool->cow_count[slot];
    if (count == 0) {
        spin_unlock_irqrestore(&subpage_lock, flags);
        return -EINVAL;
    }

    count--;
    pool->cow_count[slot] = count;
    if (last)
        *last = (count == 0);

    spin_unlock_irqrestore(&subpage_lock, flags);
    return 0;
}

bool pmm_4k_page_allocated(uint64_t phys)
{
    if (!phys || (phys & (PAGE_4K_SIZE-1))) return false;
    uint64_t flags=spin_lock_irqsave(&subpage_lock);
    struct subpage_pool *pool=find_pool_locked(phys);
    bool allocated=false;
    if (pool) {
        uint32_t slot=(uint32_t)((phys-pool->base_phys)/PAGE_4K_SIZE);
        allocated=slot>0 && slot<SUBPAGE_4K_COUNT &&
            (pool->bitmap[slot/64] & (UINT64_C(1)<<(slot%64)));
    }
    spin_unlock_irqrestore(&subpage_lock,flags);
    return allocated;
}

uint32_t *pmm_4k_meta_ptr(uint64_t phys)
{
    if (!phys || (phys & (PAGE_4K_SIZE - 1)) != 0)
        return NULL;
    struct subpage_pool *pool = pmm_subpage_pool_lookup(phys);
    if (!pool)
        return NULL;
    uint32_t slot = (uint32_t)((phys - pool->base_phys) >> PAGE_4K_SHIFT);
    if (slot == 0 || slot >= SUBPAGE_4K_COUNT)
        return NULL;
    uint64_t word = __atomic_load_n(&pool->bitmap[slot / 64], __ATOMIC_ACQUIRE);
    if ((word & (UINT64_C(1) << (slot % 64))) == 0)
        return NULL;
    return &pool->page_meta[slot];
}

#if AARCH64_EL0_TEST || defined(AARCH64_USER_RUNTIME_TEST)
uint64_t pmm_probe_4k_allocated_count(void)
{
    uint64_t count = 0;
    uint64_t flags = spin_lock_irqsave(&subpage_lock);
    for (list_t *pos = subpage_pools.next; pos != &subpage_pools; pos = pos->next) {
        struct subpage_pool *pool = container_of(pos, struct subpage_pool, list);
        count += pool->alloc_count - 1; /* exclude the pool's metadata slot */
    }
    spin_unlock_irqrestore(&subpage_lock, flags);
    return count;
}
#endif

uint64_t alloc_4k_page_in_range(uint64_t min_pa, uint64_t limit_pa)
{
    if (min_pa >= limit_pa)
        return 0;

    uint64_t flags = spin_lock_irqsave(&subpage_lock);

    list_t *pos = subpage_pools.next;
    while (pos != &subpage_pools) {
        struct subpage_pool *pool =
            container_of(pos, struct subpage_pool, list);
        if (pool->alloc_count < SUBPAGE_4K_COUNT &&
            pool->base_phys + PAGE_2M_SIZE > min_pa &&
            pool->base_phys < limit_pa) {
            for (int i = 0; i < (int)(SUBPAGE_4K_COUNT / 64); i++) {
                if (pool->bitmap[i] == (uint64_t)-1) continue;
                uint64_t free_mask = ~pool->bitmap[i];
                while (free_mask) {
                    int bit = __builtin_ctzll(free_mask);
                    int slot = i * 64 + bit;
                    uint64_t phys = pool->base_phys + (uint64_t)slot * PAGE_4K_SIZE;
                    if (phys >= min_pa && phys < limit_pa &&
                        PAGE_4K_SIZE <= limit_pa - phys) {
                        pool->cow_count[slot] = 0;
                        __atomic_store_n(&pool->page_meta[slot], 0u, __ATOMIC_RELAXED);
                        __atomic_store_n(&pool->bitmap[i],
                                         pool->bitmap[i] | (1ULL << bit),
                                         __ATOMIC_RELEASE);
                        pool->alloc_count++;
                        spin_unlock_irqrestore(&subpage_lock, flags);
                        return phys;
                    }
                    free_mask &= ~(1ULL << bit);
                }
            }
        }
        pos = pos->next;
    }

    struct Page *pg = alloc_pages_in_range(ZONE_NORMAL, 1, 0, min_pa, limit_pa);
    if (!pg) {
        spin_unlock_irqrestore(&subpage_lock, flags);
        return 0;
    }
    struct subpage_pool *pool =
        (struct subpage_pool *)Phy_To_Virt(pg->phy_address);
    list_init(&pool->list);
    pool->base_phys = pg->phy_address;
    memset(pool->bitmap, 0, sizeof(pool->bitmap));
    memset(pool->cow_count, 0, sizeof(pool->cow_count));
    memset(pool->page_meta, 0, sizeof(pool->page_meta));
    __atomic_store_n(&pool->bitmap[0], (1ULL << 0) | (1ULL << 1), __ATOMIC_RELEASE);
    pool->alloc_count = 2;
    list_add_to_behind(&subpage_pools, &pool->list);
    __atomic_store_n(&pg->attribute, pg->attribute | PG_SubpagePool, __ATOMIC_RELEASE);

    uint64_t phys = pool->base_phys + PAGE_4K_SIZE;
    spin_unlock_irqrestore(&subpage_lock, flags);
    return phys;
}

uint64_t alloc_4k_page(void)
{
    return alloc_4k_page_in_range(0ULL, UINT64_MAX);
}

void free_4k_page(uint64_t phys)
{
    if (!phys) return;

    uint64_t flags = spin_lock_irqsave(&subpage_lock);

    struct subpage_pool *pool = find_pool_locked(phys);
    if (pool) {
        uint64_t offset = phys - pool->base_phys;
        uint32_t slot = (uint32_t)(offset / PAGE_4K_SIZE);
        if (slot < SUBPAGE_4K_COUNT) {
            int word = slot / 64;
            int bit  = slot % 64;
            if (pool->bitmap[word] & (1ULL << bit)) {
                pool->cow_count[slot] = 0;
                __atomic_store_n(&pool->page_meta[slot], 0u, __ATOMIC_RELAXED);
                __atomic_store_n(&pool->bitmap[word],
                                 pool->bitmap[word] & ~(1ULL << bit),
                                 __ATOMIC_RELEASE);
                pool->alloc_count--;
            }
        }
    }

    spin_unlock_irqrestore(&subpage_lock, flags);
}

/* ── Range-based boot reservation + single-frame claim ──────────────
 *
 * Both helpers share the convention that frames are indexed RAM-
 * relatively (pages_struct + (PA - lowest_ram)/2M, and the bitmap
 * follows the same order). See pmm_init Step 4 and alloc_pages for
 * the full derivation.
 *
 * pmm_reserve_boot_ranges is called from pmm_init (single-threaded)
 * with the strategy's range list. We do NOT acquire pmm_lock — the
 * PMM has no other readers during init, and the legacy prefix loop
 * was lock-free too.
 *
 * pmm_claim_free_frame DOES acquire pmm_lock — it is the canonical
 * "give me one free frame in this window" allocator that runtime
 * code (aarch64 preflight, etc.) calls once init is over. */

/* Returns the absolute PA covered by a Zone's free frames. The legacy
 * loop computed `end_phys - lowest_ram`; we keep the same math but
 * express it via pages_struct so the reservation logic doesn't have
 * to know lowest_ram. */
static int pa_in_ranges(uint64_t pa, const struct pmm_phys_range *ranges,
                        size_t count)
{
    for (size_t i = 0; i < count; i++) {
        if (pa >= ranges[i].start && pa < ranges[i].end) return 1;
    }
    return 0;
}

int pmm_reserve_boot_ranges(struct Physical_Memory_Manager *pm,
                            const struct pmm_phys_range *ranges,
                            size_t count)
{
    if (!pm) return -EINVAL;
    if (count > 0 && !ranges) return -EINVAL;
    if (count == 0) return 0;

    /* First pass: validate input shapes. Endpoints must be strictly
     * increasing and 2 MiB-aligned (we flip bits in a 2 MiB-indexed
     * bitmap — partial frames are not representable). */
    for (size_t i = 0; i < count; i++) {
        if (ranges[i].end <= ranges[i].start) return -EINVAL;
        if ((ranges[i].start & (PAGE_2M_SIZE - 1)) != 0) return -EINVAL;
        if ((ranges[i].end   & (PAGE_2M_SIZE - 1)) != 0) return -EINVAL;
    }

    /* Second pass: walk pages_struct once. For each represented frame
     * whose PA falls in any range, mark it reserved. Frames already
     * reserved (bit set) are skipped — this is what makes the helper
     * idempotent. Frames outside represented RAM (NULL zone_struct,
     * i.e. holes between sparse zones) are naturally skipped because
     * pages_struct has no entries for them. */
    for (uint64_t i = 0; i < pm->pages_size; i++) {
        struct Page *p = pm->pages_struct + i;
        if (!p->zone_struct) continue;       /* hole */
        if (!pa_in_ranges(p->phy_address, ranges, count)) continue;
        uint64_t rel_idx = i;                /* pages_struct is RAM-relative */
        uint64_t word = rel_idx >> 6;
        uint64_t mask = 1UL << (rel_idx % 64);
        if (pm->bits_map[word] & mask) continue;  /* already reserved */
        page_init(p, PG_PTable_Mapped | PG_Kernel_Init | PG_Kernel);
        pm->bits_map[word] |= mask;
        p->zone_struct->page_using_count++;
        p->zone_struct->page_free_count--;
    }
    return 0;
}

struct Page *pmm_claim_free_frame(uint64_t start_pa, uint64_t end_pa,
                                  bool from_end)
{
    if (end_pa <= start_pa) return NULL;

    uint64_t flags = spin_lock_irqsave(&pmm_lock);
    struct Page *result = NULL;

    /* Match alloc_pages' bitmap convention: rel_idx = (page - pages_struct),
     * word = rel_idx >> 6, mask = 1UL << (rel_idx % 64). Skip frames whose
     * zone_struct is NULL — those are holes, NOT free RAM — so we never
     * hand out a Page whose PA falls outside represented RAM.
     *
     * One scan serves both directions: the step index runs 0..pages_size
     * and rel_idx is derived per step (from_end maps step 0 onto the
     * LAST frame), computed only inside the loop so a zero pages_size
     * can never produce an underflowed index. */
    for (uint64_t step = 0; step < PMMngr.pages_size; step++) {
        uint64_t rel_idx = from_end ? PMMngr.pages_size - 1 - step : step;
        struct Page *p = PMMngr.pages_struct + rel_idx;
        if (!p->zone_struct) continue;
        uint64_t pa = p->phy_address;
        if (pa < start_pa || pa >= end_pa) continue;
        uint64_t word = rel_idx >> 6;
        uint64_t mask = 1UL << (rel_idx % 64);
        if (PMMngr.bits_map[word] & mask) continue;  /* in use */
        PMMngr.bits_map[word] |= mask;
        p->zone_struct->page_using_count++;
        p->zone_struct->page_free_count--;
        p->attribute = PG_PTable_Mapped;
        result = p;
        break;
    }

    spin_unlock_irqrestore(&pmm_lock, flags);
    return result;
}