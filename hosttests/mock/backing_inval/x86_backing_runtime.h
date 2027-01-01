#ifndef OS01_X86_BACKING_RUNTIME_H
#define OS01_X86_BACKING_RUNTIME_H

#include "test_platform.h"

/* Real pthread-safe spinlock for concurrent fault vs truncate tests. */
typedef struct { unsigned long lock; } spinlock_T;

#ifndef SPINLOCK_INIT
#define SPINLOCK_INIT { .lock = 1UL }
#endif
static inline void raw_spin_init(spinlock_T *l) { l->lock = 1UL; }
static inline _Bool raw_spin_is_locked(const spinlock_T *l) { return __atomic_load_n(&l->lock, __ATOMIC_ACQUIRE) != 1UL; }
static inline _Bool spin_is_locked(const spinlock_T *l) { return raw_spin_is_locked(l); }
static inline void spin_init(spinlock_T *l)
{
    __atomic_store_n(&l->lock, 1UL, __ATOMIC_RELAXED);
}

static inline void spin_lock(spinlock_T *l)
{
    unsigned long expected;
    for (;;) {
        expected = __atomic_load_n(&l->lock, __ATOMIC_RELAXED);
        if (expected == 1 &&
            __atomic_compare_exchange_n(&l->lock, &expected, 0UL,
                                        false,
                                        __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
            return;
    }
}

static inline void spin_unlock(spinlock_T *l)
{
    __atomic_store_n(&l->lock, 1UL, __ATOMIC_RELEASE);
}

static inline uint64_t spin_lock_irqsave(spinlock_T *l)
{
    spin_lock(l);
    return 0;
}

static inline void spin_unlock_irqrestore(spinlock_T *l, uint64_t flags)
{
    (void)flags;
    spin_unlock(l);
}

#ifndef KERNEL_TASK_H
#define KERNEL_TASK_H
#endif
#ifndef _ARCH_CPU_H
#define _ARCH_CPU_H
#endif
#ifndef _ARCH_SPINLOCK_H
#define _ARCH_SPINLOCK_H
#endif
#ifndef _ARCH_IRQ_H
#define _ARCH_IRQ_H
#endif
#ifndef _KERNEL_PERCPU_H
#define _KERNEL_PERCPU_H
#endif
#ifndef _KERNEL_H
#define _KERNEL_H
#endif
#ifndef _KERNEL_SLAB_H
#define _KERNEL_SLAB_H
#endif
#ifndef _MEMORY_SLAB_H
#define _MEMORY_SLAB_H
#endif
#ifndef _MEMORY_PMM_H
#define _MEMORY_PMM_H
#endif
#ifndef _KERNEL_MEMORY_H
#define _KERNEL_MEMORY_H
#endif
#ifndef _FS_FILE_H
#define _FS_FILE_H
#endif
#ifndef _ARCH_MMU_H
#define _ARCH_MMU_H
#endif
#define _ARCH_X86_64_MMU_H

#include <list.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#ifndef PAGE_4K_SHIFT
#define PAGE_4K_SHIFT 12
#define PAGE_4K_SIZE  0x1000UL
#define PAGE_4K_MASK  (~0xFFFUL)
#define PAGE_2M_SHIFT 21
#define PAGE_2M_SIZE  0x200000UL
#define PAGE_2M_MASK  (~0x1FFFFFUL)
#endif
#ifndef PAGE_4K_ALIGN
#define PAGE_4K_ALIGN(addr) (((uint64_t)(addr) + PAGE_4K_SIZE - 1) & PAGE_4K_MASK)
#endif

#ifndef Phy_To_Virt
#define Phy_To_Virt(addr) ((void *)(uintptr_t)(addr))
#endif
#ifndef Virt_To_Phy
#define Virt_To_Phy(addr) ((uintptr_t)(addr))
#endif

typedef struct mm_struct {
    uint64_t *pgdir;
    uint64_t start_code, end_code;
    uint64_t start_data, end_data;
    uint64_t start_rodata, end_rodata;
    uint64_t start_brk, end_brk;
    uint64_t start_stack;
    list_t   vma_list;
    uint64_t mmap_base;
    spinlock_T lock;
    int      refcount;
    uint64_t resident_bytes;
} mm_t;

extern mm_t init_mm;

struct files_struct;
typedef struct files_struct files_t;

typedef struct task_struct {
    mm_t    *mm;
    files_t *files;
    uint64_t addr_limit;
    list_t   list;
    int      pid;
    void   **fault_jmp;
    void   (*fault_cleanup)(void *);
    void    *fault_cleanup_arg;
} task_t;

union task_union {
    task_t task;
};

extern union task_union init_task_union;
extern spinlock_T task_list_lock;
extern task_t *x86_backing_current_task(void);
#define current x86_backing_current_task()

static inline list_t *task_list_next(list_t *p)
{
    return p ? p->next : NULL;
}

static inline uint64_t *arch_get_page_table(void) { return NULL; }
extern void x86_backing_flush_tlb_hook(void);
static inline void arch_flush_tlb_all(void) { x86_backing_flush_tlb_hook(); }
static inline void arch_flush_tlb_page(uintptr_t v) { (void)v; x86_backing_flush_tlb_hook(); }
static inline void arch_switch_mm(uint64_t *pgdir) { (void)pgdir; }

extern void x86_backing_fault_after_page_hook(void);
extern void x86_backing_inval_before_lock_hook(mm_t *mm);
static inline uintptr_t arch_virt_to_phys(void *pgtbl, uintptr_t va) { (void)pgtbl; (void)va; return 0; }
extern bool x86_backing_range_accessible(void *pgtbl, uint64_t addr, uint64_t len, bool writable);
static inline bool arch_user_range_accessible(void *pgtbl, uint64_t addr, uint64_t len, bool writable)
{
    return x86_backing_range_accessible(pgtbl, addr, len, writable);
}

void *kmalloc(size_t size);
size_t kfree(void *ptr);
uint64_t alloc_4k_page(void);
void free_4k_page(uint64_t phys);
void page_cow_get(uint64_t phys);
bool page_cow_put(uint64_t phys);
uint16_t page_cow_refs(uint64_t phys);
int pmm_cow_release(uint64_t phys, bool *last);

#endif /* OS01_X86_BACKING_RUNTIME_H */
