/* hosttests/mock/arch9/virtio_runtime.h — mock environment for virtio-net instance tests */
#ifndef ARCH9_VIRTIO_RUNTIME_H
#define ARCH9_VIRTIO_RUNTIME_H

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
#include <sys/mman.h>

#ifndef _KERNEL_DEBUG_H
#define _KERNEL_DEBUG_H
#endif
#ifndef _KERNEL_LOG_H
#define _KERNEL_LOG_H
#endif

#ifndef debug_block
#define debug_block(...) do {} while (0)
#endif
#ifndef debug_net
#define debug_net(...) do {} while (0)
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

#include "net_runtime.h"

/* Atomic spinlock for host tests */
static inline uint64_t virtio_test_spin_lock_irqsave(spinlock_T *l)
{
    unsigned long expected = 1;
    while (!__atomic_compare_exchange_n(&l->lock, &expected, 0, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        expected = 1;
    }
    return 0;
}

static inline void virtio_test_spin_unlock_irqrestore(spinlock_T *l, uint64_t flags)
{
    (void)flags;
    __atomic_store_n(&l->lock, 1, __ATOMIC_RELEASE);
}

#undef spin_lock_irqsave
#undef spin_unlock_irqrestore
#define spin_lock_irqsave(l) virtio_test_spin_lock_irqsave(l)
#define spin_unlock_irqrestore(l, f) virtio_test_spin_unlock_irqrestore(l, f)

#ifndef spin_lock_init
#define spin_lock_init(l) do { (l)->lock = 1; } while (0)
#endif
#ifndef spin_init
#define spin_init(l) do { (l)->lock = 1; } while (0)
#endif

#ifndef _ARCH_SPINLOCK_H
#define _ARCH_SPINLOCK_H 1
#endif
#ifndef _ARCH_X86_64_SPINLOCK_H
#define _ARCH_X86_64_SPINLOCK_H 1
#endif

#ifndef _ARCH_IO_H
#define _ARCH_IO_H 1
#endif
#ifndef _ARCH_CPU_H
#define _ARCH_CPU_H 1
#endif
#ifndef _KERNEL_ARCH_X86_64_CPU_H
#define _KERNEL_ARCH_X86_64_CPU_H 1
#endif

#ifndef _KERNEL_PMM_H
#define _KERNEL_PMM_H
#endif
#ifndef _KERNEL_VMM_H
#define _KERNEL_VMM_H
#endif
#ifndef _KERNEL_MEMORY_H
#define _KERNEL_MEMORY_H
#endif

#undef arch_wmb
#define arch_wmb() __atomic_thread_fence(__ATOMIC_SEQ_CST)

#define ZONE_NORMAL 0
#define PAGE_KERNEL_PMD_NOCACHE 0
#define PAGE_2M_MASK (~(0x200000ULL - 1))
/* Claim the x86 private VMM/MMU header guards: this host mock owns
 * the mocked primitives (x86_vmm_map_2m / flush_tlb / kernel_map), so
 * the production private headers must stay no-ops. */
#define _ARCH_X86_64_MMU_H
#define _ARCH_X86_64_VMM_H
#define kernel_map NULL

static inline void x86_vmm_map_2m(void *map, uint64_t paddr, uintptr_t vaddr, uint64_t flags)
{
    (void)map; (void)paddr; (void)vaddr; (void)flags;
}

static inline void flush_tlb(void) {}

/* ── Fake physical address space ───────────────────────────────────────
 *
 * The driver must be able to tell a real physical address from a host
 * virtual address, so the fixture owns a reserved contiguous region and
 * hands out fake physical addresses from it.  The fake PA is low and
 * independent of the host VA: the legacy PFN register check (4 KiB
 * alignment plus a frame number that fits in 32 bits) is therefore a
 * real check and not a tautology.
 */
#define VIRTIO_FAKE_PA_BASE   0x0000000010000000ULL
#define VIRTIO_FAKE_PA_SPAN   (192ULL << 20)
#define VIRTIO_FAKE_PA_CHUNK  (2ULL << 20)   /* the PMM unit the driver uses */

/* The fake PA pool lives in ONE translation unit (the fixture): every
 * host TU that maps a fake address has to see the same region. */
extern uint8_t *s_fake_pa_map;
extern uint64_t s_fake_pa_next;
extern bool    s_fake_pa_ready;
void virtio_fake_pa_init(void);

static inline void *virtio_fake_phy_to_virt(uint64_t pa)
{
    if (!s_fake_pa_map)
        return NULL;
    if (pa < VIRTIO_FAKE_PA_BASE ||
        pa >= VIRTIO_FAKE_PA_BASE + VIRTIO_FAKE_PA_SPAN)
        return NULL;
    return s_fake_pa_map + (pa - VIRTIO_FAKE_PA_BASE);
}

#undef Phy_To_Virt
#define Phy_To_Virt(x) virtio_fake_phy_to_virt((uint64_t)(uintptr_t)(x))

/* Page structs and simulated DMA allocation */
struct Page {
    uint64_t phy_address;
    void *virt_address;
};

extern uint32_t fake_free_pages_count;
extern uint32_t fake_free_4k_count;
extern uint32_t fake_alloc_pages_count;
extern uint32_t fake_alloc_4k_count;
extern bool s_inject_alloc_pages_fail;
extern int s_inject_alloc_4k_fail_after;
extern bool s_inject_net_register_fail;
/* Non-zero: alloc_pages() hands out this physical address instead of a
 * fresh one (used to inject an unrepresentable or unaligned frame). */
extern uint64_t s_inject_alloc_pages_pa;
/* Counts a free_pages() call whose count does not match the allocation. */
extern uint32_t fake_free_pages_count_mismatch;

struct Page *alloc_pages(int zone, int count, int flags);
void free_pages(struct Page *page, int count);
uint64_t alloc_4k_page(void);
void free_4k_page(uint64_t phys);

/* lwIP helpers */
#ifndef pbuf_alloc
#define pbuf_alloc(layer, len, type) fake_pbuf_alloc(len)
#endif

/* Injected copy failure: lets the fixture cover the RX drop path. */
extern bool s_inject_pbuf_take_fail;

#ifndef pbuf_take
static inline err_t pbuf_take(struct pbuf *p, const void *dataptr, uint16_t len)
{
    if (s_inject_pbuf_take_fail) return ERR_MEM;
    if (!p || !dataptr || len > p->len) return ERR_ARG;
    memcpy(p->payload, dataptr, len);
    return ERR_OK;
}
#endif

/* Copy across a pbuf chain: the driver hands a whole chain to the
 * device, so the fixture copy must follow the chain too. */
static inline uint16_t virtio_pbuf_copy_partial(const struct pbuf *p,
                                                 void *dataptr,
                                                 uint16_t len,
                                                 uint16_t offset)
{
    if (!p || !dataptr) return 0;
    uint8_t *dst = (uint8_t *)dataptr;
    uint16_t copied = 0;
    uint16_t skip = offset;
    for (const struct pbuf *node = p; node && copied < len; node = node->next) {
        if (skip >= node->len) {
            skip = (uint16_t)(skip - node->len);
            continue;
        }
        uint16_t chunk = (uint16_t)(node->len - skip);
        if (chunk > (uint16_t)(len - copied))
            chunk = (uint16_t)(len - copied);
        memcpy(dst + copied, (const char *)node->payload + skip, chunk);
        copied = (uint16_t)(copied + chunk);
        skip = 0;
    }
    return copied;
}

#ifndef pbuf_copy_partial
#define pbuf_copy_partial virtio_pbuf_copy_partial
#endif

#define PBUF_RAW 0
#define PBUF_POOL 0

/* Simulated I/O ports and assertions */
extern uint32_t fake_modern_device_io_writes;
extern uint32_t fake_other_instance_queue_mutations;
extern uint32_t fake_sys_mbox_wake_count;
/* sys_mbox_wake prototype now lives in kernel/include/ipc/mbox.h —
 * the host test pulls it in via the kernel include path below. */
#include <ipc/mbox.h>

uint32_t vio_in32(uint16_t port);
void vio_out32(uint16_t port, uint32_t v);
uint16_t vio_in16(uint16_t port);
void vio_out16(uint16_t port, uint16_t v);
uint8_t  vio_in8(uint16_t port);
void vio_out8(uint16_t port, uint8_t v);

#endif /* ARCH9_VIRTIO_RUNTIME_H */
