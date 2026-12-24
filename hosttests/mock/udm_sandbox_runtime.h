#ifndef _HOSTTESTS_UDM_SANDBOX_RUNTIME_H
#define _HOSTTESTS_UDM_SANDBOX_RUNTIME_H

/* Clean host runtime for UDM devres & Mock PCI/IRQ/DMA Driver Sandbox.
 *
 * Unlike legacy boot_runtime.h / test_platform.h, this header does NOT
 * suppress _ARCH_SPINLOCK_H or _ARCH_IRQ_H: production UDM core, devres,
 * and drivers compile against the REAL kernel/include/arch/x86_64/spinlock.h,
 * kernel/include/arch/irq.h, and kernel/include/sync/lockdep_spin.h under:
 *   -DOS01_HOST_TEST -DCONFIG_KERNEL_LOCKDEP=1 -DOS01_UDM_SANDBOX_IRQ=1
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE 1
#endif

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>

#include <arch/spinlock.h>
#include <arch/irq.h>
#include <sync/lockdep.h>

/* Suppress kernel-only headers that pull in hardware/assembly definitions */
#ifndef _KERNEL_DEBUG_H
#define _KERNEL_DEBUG_H
#endif
#ifndef _KERNEL_LOG_H
#define _KERNEL_LOG_H
#endif
#ifndef _KERNEL_ARCH_CPU_H
#define _KERNEL_ARCH_CPU_H
#endif
#ifndef __KERNEL_ARCH_CPU_H__
#define __KERNEL_ARCH_CPU_H__
#endif
#ifndef _KERNEL_MEMORY_H
#define _KERNEL_MEMORY_H
#endif
#ifndef _KERNEL_MEMORY_MEMORY_H
#define _KERNEL_MEMORY_MEMORY_H
#endif
#ifndef _MEMORY_H
#define _MEMORY_H
#endif
#ifndef _ARCH_MMU_H
#define _ARCH_MMU_H
#endif
#ifndef _KERNEL_PERCPU_H
#define _KERNEL_PERCPU_H
#endif
#ifndef _PERCPU_H
#define _PERCPU_H
#endif
#ifndef _KERNEL_TASK_H
#define _KERNEL_TASK_H
#endif

#ifndef PAGE_SIZE
#define PAGE_SIZE 4096UL
#endif
#ifndef PAGE_SHIFT
#define PAGE_SHIFT 12
#endif
#ifndef ARCH_PAGE_OFFSET
#define ARCH_PAGE_OFFSET 0UL
#endif

#ifndef Phy_To_Virt
#define Phy_To_Virt(paddr) ((void *)(uintptr_t)(paddr))
#endif
#ifndef Virt_To_Phy
#define Virt_To_Phy(vaddr) ((uint64_t)(uintptr_t)(vaddr))
#endif

#ifndef container_of
#define container_of(ptr, type, member) \
    ((type *)((char *)(ptr) - offsetof(type, member)))
#endif

#ifndef mb
#define mb()  __sync_synchronize()
#endif
#ifndef rmb
#define rmb() __sync_synchronize()
#endif
#ifndef wmb
#define wmb() __sync_synchronize()
#endif
#ifndef dma_wmb
#define dma_wmb() __sync_synchronize()
#endif
#ifndef dma_rmb
#define dma_rmb() __sync_synchronize()
#endif
#ifndef cpu_relax
#define cpu_relax() __asm__ __volatile__("" ::: "memory")
#endif

#ifndef debug_block
#define debug_block(...) do {} while (0)
#endif
#ifndef debug_pci
#define debug_pci(...) do {} while (0)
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
#ifndef serial_printk
#define serial_printk(...) do {} while (0)
#endif
#ifndef color_printk
#define color_printk(...) do {} while (0)
#endif
#ifndef KASSERT
#define KASSERT(cond) do { (void)(cond); } while (0)
#endif

/* Minimal mutex stub for xhci_controller->io_lock in single-threaded host sandbox */
#ifndef _KERNEL_MUTEX_H
#define _KERNEL_MUTEX_H
typedef struct mutex {
    int locked;
} mutex_t;
static inline void mutex_init(mutex_t *m) { if (m) m->locked = 0; }
static inline void mutex_lock(mutex_t *m) { if (m) m->locked = 1; }
static inline void mutex_unlock(mutex_t *m) { if (m) m->locked = 0; }
#endif

/* Slab allocator declarations satisfied by udm_sandbox.c */
#ifndef _KERNEL_SLAB_H
#define _KERNEL_SLAB_H
#ifndef _MEMORY_SLAB_H
#define _MEMORY_SLAB_H
#endif
void *kmalloc(size_t size);
void *kzalloc(size_t size);
size_t kfree(void *ptr);
#endif

/* PMM page allocator declarations satisfied by udm_sandbox.c */
void *pmm_alloc_pages(size_t count);
void  pmm_free_pages(void *addr, size_t count);
uint64_t pmm_alloc_page(void);
void  pmm_free_page(uint64_t pa);
void *kheap_alloc_pages(size_t count);
void  kheap_free_pages(void *addr, size_t count);

/* Clock / delay stubs satisfied by udm_sandbox.c */
uint64_t arch_clocksource_read_ns(void);
static inline uint64_t rdtsc(void) { return 0; }
static inline bool vfs_sched_ready(void) { return false; }

/* Kernel panic stub satisfied by udm_sandbox.c */
void kpanic(const char *fmt, ...);

/* devfs registration stubs for device_class_bind_node */
struct devfs_ops;
int devfs_register_chrdev(const char *name, void *private_data, const struct devfs_ops *ops);
int devfs_unregister_chrdev(const char *name);

#endif /* _HOSTTESTS_UDM_SANDBOX_RUNTIME_H */
