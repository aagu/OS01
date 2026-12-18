#include <memory/slab.h>
#include <memory/memory.h>
#include <kasan/kasan.h>
#include <core/debug.h>
#include <core/printk.h>
#include <log/log.h>
#include <kernel.h>
#include <string.h>

#include <arch/spinlock.h>
#include <arch/irq.h>
#include <arch/cpu.h>
#include <percpu/percpu.h>

/* x86 weak fallback for the slab boot assertion bound (v4 fix for v3
 * review item 8: a UINT64_MAX + meta_bytes computation here would wrap
 * into a small address and fail the assert, so the fallback simply
 * reports "no bound" and never participates in an addition). The
 * aarch64 strong implementation lives in
 * kernel/arch/aarch64/memory/early_arena.c and returns the absolute VA
 * one past the slab metadata segment. */
__attribute__((weak)) uint64_t PMMngr_end_of_struct_upper_bound(void)
{
    return (uint64_t)-1;  /* x86 skips this aarch64-specific assertion */
}

struct Slab_Cache kmalloc_cache_size[16] = 
{
    {32     , 0, 0, NULL, NULL, NULL, NULL},
    {64     , 0, 0, NULL, NULL, NULL, NULL},
    {128    , 0, 0, NULL, NULL, NULL, NULL},
    {256    , 0, 0, NULL, NULL, NULL, NULL},
    {512    , 0, 0, NULL, NULL, NULL, NULL},
    {1024   , 0, 0, NULL, NULL, NULL, NULL},    //1KB
    {2048   , 0, 0, NULL, NULL, NULL, NULL},
    {4096   , 0, 0, NULL, NULL, NULL, NULL},    //4KB
    {8192   , 0, 0, NULL, NULL, NULL, NULL},
    {16384  , 0, 0, NULL, NULL, NULL, NULL},
    {32768  , 0, 0, NULL, NULL, NULL, NULL},
    {65536  , 0, 0, NULL, NULL, NULL, NULL},    //64KB
    {131072 , 0, 0, NULL, NULL, NULL, NULL},
    {262144 , 0, 0, NULL, NULL, NULL, NULL},
    {524288 , 0, 0, NULL, NULL, NULL, NULL},
    {1048576, 0, 0, NULL, NULL, NULL, NULL},    //1MB
};

static bool kmalloc_creating = false;

static spinlock_T slab_lock = { .lock = 1L };

static inline arch_irq_state_t slab_lock_acquire(void) {
    arch_irq_state_t flags = arch_local_irq_save();
    // Early boot: GS not installed yet, single-CPU, skip locking.
    if (percpu_data[0].online) {
        /* P3 §3.3.1: the recursive depth lives in percpu_t now, so the
         * nesting counter scales with the dynamic per-CPU table.
         * Indexed through cpu_id() so the slab host shadow (which has
         * no this_cpu()) still compiles the REAL lock path. */
        uint32_t *depth = &percpu_data[cpu_id()].slab_lock_depth;
        if ((*depth)++ == 0)
            spin_lock(&slab_lock);
    }
    return flags;
}
static inline void slab_lock_release(arch_irq_state_t flags) {
    if (percpu_data[0].online) {
        uint32_t *depth = &percpu_data[cpu_id()].slab_lock_depth;
        if (--(*depth) == 0)
            spin_unlock(&slab_lock);
    }
    arch_local_irq_restore(flags);
}

struct Slab * kmalloc_create(uint64_t size)
{
    if (kmalloc_creating) {
        log_err("kmalloc_create: recursive call, size=%lu\n", size);
        return NULL;
    }
    kmalloc_creating = true;

    uint32_t i;
    struct Slab * slab = NULL;
    struct Page * page = NULL;
    // uint64_t * vaddress = NULL;
    int64_t structsize = 0;

    page = alloc_pages(ZONE_NORMAL,1,0);

    if (page == NULL)
    {
        log_err("kmalloc_create()->alloc_pages()=>page == NULL\n");
		kmalloc_creating = false;
		return NULL;
    }
    
    page_init(page, PG_Kernel);

    switch (size)
    {
    case 32:
    case 64:
    case 128:
    case 256:
    case 512:
        structsize = sizeof(struct Slab) + PAGE_2M_SIZE / size / 8;

        slab = (struct Slab *)Phy_To_Virt((uint8_t *)page->phy_address + PAGE_2M_SIZE - structsize);
        slab->color_map = (uint64_t *)((uint8_t *)slab + sizeof(struct Slab));

        slab->free_count = (PAGE_2M_SIZE - (PAGE_2M_SIZE / size / 8) - sizeof(struct Slab)) / size;
        slab->using_count = 0;
        slab->color_count = slab->free_count;
        slab->address = (void *)Phy_To_Virt(page->phy_address);
        slab->page = page;
        list_init(&slab->list);

        slab->color_length = ((slab->color_count + sizeof(uint64_t) * 8 - 1) >> 6) << 3;
        memset(slab->color_map, 0xff, slab->color_length);

        for (i = 0; i < slab->color_count; i++)
            *(slab->color_map + (i >> 6)) ^= 1UL << i % 64;
        
        break;

    // kmalloc slab and map, not in 2M page anymore
    case 1024:
    case 2048:
    case 4096:
    case 8192:
    case 16384:
    // color_map is a very short buffer
    case 32768:
    case 65536:
    case 131072:
    case 262144:
    case 524288:
    case 1048576:

        slab = (struct Slab *)kmalloc(sizeof(struct Slab));

        slab->free_count = PAGE_2M_SIZE / size;
        slab->using_count = 0;
        slab->color_count = slab->free_count;

        slab->color_length = ((slab->color_count + sizeof(uint64_t) * 8 - 1) >> 6) << 3;

        slab->color_map = (uint64_t *)kmalloc(slab->color_length);
        memset(slab->color_map, 0xff, slab->color_length);

        slab->address = (void *)Phy_To_Virt(page->phy_address);
        slab->page = page;
        list_init(&slab->list);

        for (i = 0;i < slab->color_count; i++)
            *(slab->color_map + (i >> 6)) ^= 1UL << i % 64;
        
        break;

    default:
        log_err("kmalloc_create() ERROR: wrong size:%08d\n",size);
		free_pages(page,1);
        kmalloc_creating = false;
        return NULL;
    }

    kmalloc_creating = false;
    return slab;
}

void * kmalloc(size_t size)
{
    uint32_t i, j;
    struct Slab * slab = NULL;
    uint64_t _slab_flags = slab_lock_acquire();
    if (size > 1048576)
    {
        log_err("kmalloc() ERROR: kmalloc size too long:%08d\n",size);
		slab_lock_release(_slab_flags);
		return NULL;
    }
    for (i = 0; i < 16; i++)
    {
        if (kmalloc_cache_size[i].size >= size)
            break;
    }
    slab = kmalloc_cache_size[i].cache_pool;

    if (kmalloc_cache_size[i].total_free != 0)
    {
        do
        {
            if (slab->free_count == 0)
                slab = container_of(list_next(&slab->list), struct Slab, list);
            else
                break;
        } while (slab != kmalloc_cache_size[i].cache_pool);
        
    }
    else
    {
        slab = kmalloc_create(kmalloc_cache_size[i].size);
        if (slab == NULL)
        {
            log_err("kmalloc()->kmalloc_create()=>slab == NULL\n");
            slab_lock_release(_slab_flags);
            return NULL;
        }
        
        kmalloc_cache_size[i].total_free += slab->color_count;
        debug_mm("kmalloc()->kmalloc_create()<=size:%#010x\n",kmalloc_cache_size[i].size);
		list_add_to_before(&kmalloc_cache_size[i].cache_pool->list,&slab->list);
	}
    
    for (j = 0; j < slab->color_count; j++)
    {
        if (*(slab->color_map + (j >> 6)) == 0xffffffffffffffffUL)
        {
            j += 63;
            continue;
        }
        
        if ((*(slab->color_map + (j >> 6)) & (1UL << (j % 64))) == 0)
        {
            *(slab->color_map + (j >> 6)) |= 1UL << (j % 64);
            slab->using_count++;
            slab->free_count--;

            kmalloc_cache_size[i].total_free--;
            kmalloc_cache_size[i].total_using++;

            slab_lock_release(_slab_flags);
            void *result = (void *)((char *)slab->address + kmalloc_cache_size[i].size * j);
            kasan_kmalloc(result, size, kmalloc_cache_size[i].size);
            return result;
        }
    }

	log_err("kmalloc() ERROR: no memory can alloc\n");
	slab_lock_release(_slab_flags);
	return NULL;
}

size_t ksize(void * address)
{
    if (!address) return 0;

    uint32_t i;
    struct Slab * slab = NULL;
    void * page_base_address = (void *)((uint64_t)address & PAGE_2M_MASK);

    /* Read-only size query: find which cache owns the object and return
     * the cache's object size (an upper bound on the requested size).
     * Same iteration as kfree(), minus the free.  Used by libk realloc. */
    for (i = 0;i < 16; i++)
    {
        slab = kmalloc_cache_size[i].cache_pool;
        if (!slab) continue;
        do
        {
            if (slab->address == page_base_address)
                return kmalloc_cache_size[i].size;
            slab = container_of(list_next(&slab->list), struct Slab, list);
        } while (slab != kmalloc_cache_size[i].cache_pool);
    }
    return 0;
}

size_t kfree(void * address)
{
    if (!address) return 0;

    uint32_t i, index;
    struct Slab * slab = NULL;
    uint64_t _slab_flags = slab_lock_acquire();
    void * page_base_address = (void *)((uint64_t)address & PAGE_2M_MASK);

    for (i = 0;i < 16; i++)
    {
        slab = kmalloc_cache_size[i].cache_pool;
        if (!slab) continue;
        do
        {
            if (slab->address == page_base_address)
            {
                index = (address - slab->address) / kmalloc_cache_size[i].size;

                uint64_t *word = slab->color_map + (index >> 6);
                uint64_t bit = 1UL << (index % 64);
                if (!(*word & bit)) {
                    log_err("kfree: double free %p\n", address);
                    slab_lock_release(_slab_flags);
                    return 1;
                }
                *word &= ~bit;

                slab->free_count++;
                slab->using_count--;

                kmalloc_cache_size[i].total_free++;
                kmalloc_cache_size[i].total_using--;

                kasan_kfree(address, kmalloc_cache_size[i].size);

                // free current slab when it was expanded and here have enough space in slab pool (1.5 of current slab size)
                if ((slab->using_count==0) && (kmalloc_cache_size[i].total_free >= slab->color_count * 3 / 2) && kmalloc_cache_size[i].cache_pool != slab)
                {
                    // The 2 MiB frame returns to the PMM: sweep the shadow
                    // clean so the frame's next owner never trips on stale
                    // use-after-free poison (only meaningful under
                    // OS01_KASAN; the no-op collapses otherwise).
                    kasan_kunpoison_page(slab->address);
                    switch (kmalloc_cache_size[i].size)
                    {
                    case 32:
                    case 64:
                    case 128:
                    case 256:
                    case 512:
                        list_del(&slab->list);
                        kmalloc_cache_size[i].total_free -= slab->color_count;

                        page_clean(slab->page);
                        free_pages(slab->page, 1);
                        break;

                    default:
                        list_del(&slab->list);
                        kmalloc_cache_size[i].total_free -= slab->color_count;

                        kfree(slab->color_map);
                        page_clean(slab->page);
                        free_pages(slab->page, 1);
                        kfree(slab);
                        break;
                    }
                }
                
                slab_lock_release(_slab_flags);
                return 1;
            }
            else
                slab = container_of(list_next(&slab->list), struct Slab, list);
            
        } while (slab != kmalloc_cache_size[i].cache_pool);
    }

    log_err("kfree() ERROR: can not free memory %p\n", address);

    slab_lock_release(_slab_flags);
    return 0;
}

void *kzalloc(size_t size) {
    void *ptr = kmalloc(size);
    if (ptr) memset(ptr, 0, size);
    return ptr;
}

size_t slab_init()
{
    struct Page * page = NULL;
    uint64_t * virtual = NULL;
    uint64_t i, j;

    uint64_t tmp_address = PMMngr.end_of_struct;

    for (i = 0; i < 16; i++)
    {
        kmalloc_cache_size[i].cache_pool = (struct Slab *)PMMngr.end_of_struct;
        PMMngr.end_of_struct = PMMngr.end_of_struct + sizeof(struct Slab) + sizeof(long) * 10;

        list_init(&kmalloc_cache_size[i].cache_pool->list);

        kmalloc_cache_size[i].cache_pool->using_count = 0;
        kmalloc_cache_size[i].cache_pool->free_count = PAGE_2M_SIZE / kmalloc_cache_size[i].size;
        kmalloc_cache_size[i].cache_pool->color_length = ((PAGE_2M_SIZE / kmalloc_cache_size[i].size + sizeof(uint64_t) * 8 - 1) >> 6) << 3;
        kmalloc_cache_size[i].cache_pool->color_count = kmalloc_cache_size[i].cache_pool->free_count;
        kmalloc_cache_size[i].cache_pool->color_map = (uint64_t *)PMMngr.end_of_struct;
        PMMngr.end_of_struct = (uint64_t)(PMMngr.end_of_struct + kmalloc_cache_size[i].cache_pool->color_length + sizeof(long) * 10) & ( ~ (sizeof(long) - 1));
        memset(kmalloc_cache_size[i].cache_pool->color_map, 0xff, kmalloc_cache_size[i].cache_pool->color_length);

        for (j = 0; j < kmalloc_cache_size[i].cache_pool->color_count; j++)
            *(kmalloc_cache_size[i].cache_pool->color_map + (j >> 6)) ^= 1UL << j % 64;
        
        // Only pre-allocate pages for small caches (0-8 = 32..4096 bytes).
        // Caches 9-15 get pages on first use via kmalloc_create -> alloc_pages.
        if (i < 8) {
            kmalloc_cache_size[i].total_free = kmalloc_cache_size[i].cache_pool->color_count;
        } else {
            kmalloc_cache_size[i].total_free = 0;
            kmalloc_cache_size[i].cache_pool->free_count = 0;
        }
        kmalloc_cache_size[i].total_using = 0;
    }

    i = Virt_To_Phy(PMMngr.end_of_struct) >> PAGE_2M_SHIFT;
    for (j = PAGE_2M_ALIGN(Virt_To_Phy(tmp_address)) >> PAGE_2M_SHIFT; j <= i; j++)
    {
        uint64_t pa = j << PAGE_2M_SHIFT;
        if (PMMngr.pages_size == 0 || pa < PMMngr.pages_struct[0].phy_address) {
            continue;
        }
        page = Phy_to_2M_Page(pa);
        /* Reserve the descriptor's RAM-relative bit, not its physical PFN. */
        uint64_t page_index = (uint64_t)(page - PMMngr.pages_struct);
        if (page_index >= PMMngr.pages_size || page->zone_struct == NULL) {
            continue;
        }
        uint64_t bm_word = page_index >> 6;
        uint64_t bm_bit  = 1UL << (page_index & 63);
        if (PMMngr.bits_map[bm_word] & bm_bit) {
            /* Already reserved by boot (aarch64 arena / range
             * reservation pre-marks these frames): skip ++/-- and
             * page_init to avoid double-counting. */
            continue;
        }
        PMMngr.bits_map[bm_word] |= bm_bit;
        page->zone_struct->page_using_count++;
        page->zone_struct->page_free_count--;
        page_init(page, PG_PTable_Mapped | PG_Kernel_Init | PG_Kernel);
    }

    debug_mm("2.PMMngr.bits_map:%#018lx\tzone_struct->page_using_count:%d\tzone_struct->page_free_count:%d\n",*PMMngr.bits_map,PMMngr.zones_struct->page_using_count,PMMngr.zones_struct->page_free_count);

	uint64_t slab_page_start = (PMMngr.end_of_struct + PAGE_2M_SIZE - 1) & PAGE_2M_MASK;
	if (PMMngr.pages_size > 0 &&
	    Virt_To_Phy(slab_page_start) < PMMngr.pages_struct[0].phy_address) {
		slab_page_start = (uint64_t)Phy_To_Virt(PMMngr.pages_struct[0].phy_address);
	}
	uint64_t page_offset = 0;
    // Pre-allocate 2MB pages only for caches 0-7 (32..4096 bytes).
    // Caches 8-15 allocate pages on first malloc via kmalloc_create.
    for(i = 0; i < 8; i++)
	{
		uint64_t page_index = 0;
		for (;;) {
			uint64_t page_addr = slab_page_start + page_offset;
			virtual = (uint64_t *)page_addr;
			page_offset += PAGE_2M_SIZE;
			uint64_t pa = Virt_To_Phy(virtual);
			if (PMMngr.pages_size > 0 && pa < PMMngr.pages_struct[0].phy_address) {
				continue;
			}
			page = Phy_to_2M_Page(pa);
			page_index = (uint64_t)(page - PMMngr.pages_struct);
			if (page_index >= PMMngr.pages_size) {
				log_err("slab_init() FATAL: out of PMM pages while preallocating slab caches\n");
				arch_cpu_halt();
			}
			if (page->zone_struct != NULL) {
				break;
			}
		}

		/* Reserve the descriptor's RAM-relative bit, not its physical PFN. */
        uint64_t bm_word = page_index >> 6;
        uint64_t bm_bit  = 1UL << (page_index & 63);
        if (PMMngr.bits_map[bm_word] & bm_bit) {
            /* Already boot-reserved (see j-loop above): keep the page,
             * populate cache_pool->{page,address}, skip ++/--. */
            kmalloc_cache_size[i].cache_pool->page = page;
            kmalloc_cache_size[i].cache_pool->address = virtual;
            continue;
        }
        PMMngr.bits_map[bm_word] |= bm_bit;
		page->zone_struct->page_using_count++;
		page->zone_struct->page_free_count--;

		page_init(page,PG_PTable_Mapped | PG_Kernel_Init | PG_Kernel);

		kmalloc_cache_size[i].cache_pool->page = page;
		kmalloc_cache_size[i].cache_pool->address = virtual;
	}

	debug_mm("3.PMMngr.bits_map:%#018lx\tzone_struct->page_using_count:%d\tzone_struct->page_free_count:%d\n",*PMMngr.bits_map,PMMngr.zones_struct->page_using_count,PMMngr.zones_struct->page_free_count);

	debug_mm("start_code:%#018lx,end_code:%#018lx,end_data:%#018lx,end_brk:%#018lx,end_of_struct:%#018lx\n",PMMngr.start_code,PMMngr.end_code,PMMngr.end_data,PMMngr.start_brk, PMMngr.end_of_struct);

	/* Boot-time invariant (M2 Task 6): the slab metadata written above
	 * must fit inside the segment the arena planner reserved for it.
	 * PMMngr_end_of_struct_upper_bound() is a strong aarch64 override
	 * (early_arena.c) returning slab_meta_start_va + meta_bytes; the
	 * x86 weak fallback returns (uint64_t)-1 so the assert self-skips
	 * there. (uint64_t)-1 also means "no bound" on aarch64 pre-prepare
	 * or checked-overflow, so the comparison can never false-fail. */
	if (PMMngr.end_of_struct > PMMngr_end_of_struct_upper_bound()) {
		log_err("slab_init() FATAL: end_of_struct=%#018lx exceeds slab_meta upper bound=%#018lx\n",
		        PMMngr.end_of_struct,
		        PMMngr_end_of_struct_upper_bound());
		/* kpanic is not in the aarch64 kernel source whitelist; the
		 * pmm.c fatal-path convention (color_printk + arch_cpu_halt)
		 * is used instead. */
		arch_cpu_halt();
	}

	return 1;
}