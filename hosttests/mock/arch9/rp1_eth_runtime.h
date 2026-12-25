/* hosttests/mock/arch9/rp1_eth_runtime.h — Host test runtime for rp1_eth glue */
#ifndef ARCH9_RP1_ETH_RUNTIME_H
#define ARCH9_RP1_ETH_RUNTIME_H

#include "cadence_gem_runtime.h"

/* Intercept <arch/irq.h>, <arch/mmu.h>, <memory/memory.h>, <memory/pmm.h> */
#ifndef _ARCH_IRQ_H
#define _ARCH_IRQ_H 1
#endif

#ifndef _ARCH_MMU_H
#define _ARCH_MMU_H 1
#endif

#ifndef ARCH_PAGE_OFFSET
#define ARCH_PAGE_OFFSET 0ULL
#endif

#ifndef _KERNEL_MEMORY_H
#define _KERNEL_MEMORY_H 1
#endif

#ifndef _KERNEL_PMM_H
#define _KERNEL_PMM_H 1
#endif

typedef uint64_t arch_irq_state_t;
typedef void (*arch_gsi_handler_fn)(uint32_t gsi, void *ctx);

extern arch_irq_state_t fake_arch_local_irq_save(void);
extern void fake_arch_local_irq_restore(arch_irq_state_t state);
extern uint64_t fake_alloc_4k_page_in_range(uint64_t min_pa, uint64_t limit_pa);
extern void fake_free_4k_page(uint64_t pa);
extern void *fake_phy_to_virt(uint64_t pa);

static inline arch_irq_state_t arch_local_irq_save(void)
{
    return fake_arch_local_irq_save();
}

static inline void arch_local_irq_restore(arch_irq_state_t state)
{
    fake_arch_local_irq_restore(state);
}

static inline uint64_t alloc_4k_page_in_range(uint64_t min_pa, uint64_t limit_pa)
{
    return fake_alloc_4k_page_in_range(min_pa, limit_pa);
}

static inline void free_4k_page(uint64_t pa)
{
    fake_free_4k_page(pa);
}

#ifdef Phy_To_Virt
#undef Phy_To_Virt
#endif
#define Phy_To_Virt(pa) fake_phy_to_virt((uint64_t)(pa))

#endif /* ARCH9_RP1_ETH_RUNTIME_H */
