/* hosttests/mock/arch9/xhci_runtime.h — mock environment for xHCI host tests */
#ifndef ARCH9_XHCI_RUNTIME_H
#define ARCH9_XHCI_RUNTIME_H

#ifndef _GNU_SOURCE
#define _GNU_SOURCE 1
#endif

#include "test_platform.h"
#include <errno.h>
#include <string.h>
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdlib.h>

#ifndef _KERNEL_LOG_H
#define _KERNEL_LOG_H
#endif

#ifndef log_info
#define log_info(...) do {} while (0)
#endif
#ifndef log_warn
#define log_warn(...) do {} while (0)
#endif
#ifndef log_err
#define log_err(...) do {} while (0)
#endif
#ifndef log_debug
#define log_debug(...) do {} while (0)
#endif

#ifndef _KERNEL_PMM_H
#define _KERNEL_PMM_H 1
#endif
#ifndef _KERNEL_VMM_H
#define _KERNEL_VMM_H 1
#endif
#ifndef _KERNEL_MEMORY_H
#define _KERNEL_MEMORY_H 1
#endif
#ifndef _KERNEL_MUTEX_H
#define _KERNEL_MUTEX_H 1
typedef struct {
    volatile int64_t owner;
} mutex_t;
static inline void mutex_init(mutex_t *m) { if (m) m->owner = 0; }
static inline void mutex_lock(mutex_t *m) { if (m) m->owner = 1; }
static inline void mutex_unlock(mutex_t *m) { if (m) m->owner = 0; }
#define OS01_HOST_MUTEX_TRYLOCK_INLINE 1
static inline int mutex_trylock(mutex_t *m) { if (!m || m->owner) return 0; m->owner = 1; return 1; }
#endif

__attribute__((weak)) bool vfs_sched_ready(void) { return false; }

#undef Phy_To_Virt
#define Phy_To_Virt(x) ((void*)(uintptr_t)(x))

void mock_xhci_write32(volatile void *addr, uint32_t val);
#define xhci_write32(addr, val) mock_xhci_write32(addr, val)

/* Read spy for kernel/driver/xhci_platform.o: count xhci_read32 calls so
 * short-aperture rejection can assert "no MMIO read happened".  The fixture
 * provides the definition; production driver/xhci.h keeps its inline under
 * the same #ifndef guard. */
#ifdef OS01_XHCI_PLATFORM_READ_SPY
#ifndef xhci_read32
#define xhci_read32 xhci_test_platform_read32
#endif
uint32_t xhci_test_platform_read32(volatile const void *addr);
#endif

uint64_t alloc_4k_page(void);
void free_4k_page(uint64_t phys);
#ifndef ZONE_NORMAL
#define ZONE_NORMAL 0
#endif
#ifndef PG_Kernel
#define PG_Kernel 0
#endif
struct Page {
    uint64_t phy_address;
    void *virt_address;
};
uint64_t alloc_4k_page_in_range(uint64_t min_pa, uint64_t limit_pa);
struct Page *alloc_pages_in_range(int zone, int order, uint64_t flags,
                                  uint64_t min_pa, uint64_t limit_pa);
void free_pages(struct Page *page, int order);
void *kmalloc(size_t size);
size_t kfree(void *ptr);
void *aligned_alloc(size_t alignment, size_t size);

#ifndef _ARCH_CPU_H
#define _ARCH_CPU_H
static inline void arch_cpu_pause(void) {}
#endif

uint64_t arch_clocksource_read_ns(void);

#endif /* ARCH9_XHCI_RUNTIME_H */
