#ifndef _ARCH_CACHE_H
#define _ARCH_CACHE_H

#include <arch/barrier.h>
#include <stddef.h>
#include <stdint.h>

/* Range cache maintenance to the point of coherency, shared by the DMA
 * ownership protocol:
 *   - arch_flush_dcache()       clean        (TO_DEVICE)
 *   - arch_flush_inval_dcache() clean+inval  (PREPARE_FROM_DEVICE)
 *   - arch_inval_dcache()       invalidate   (COMPLETE_FROM_DEVICE)
 *
 * Partial first/last lines are maintained like full lines: the caller must
 * hold DMA ownership of every cache line the range touches and perform the
 * synchronisation around the device handoff.  A NULL pointer, zero size or
 * an overflowing range performs no cache instruction at all.  Each valid
 * call ends with exactly one arch_dma_mb().
 */
#ifdef __x86_64__

/* Coherent architecture: maintenance is a no-op, ordering stays in the
 * barrier that callers pair with the handoff. */
static inline uintptr_t arch_dcache_line_bytes(void) { return 64U; }
static inline void arch_flush_dcache(void *addr, size_t len) { (void)addr; (void)len; }
static inline void arch_flush_inval_dcache(void *addr, size_t len) { (void)addr; (void)len; }
static inline void arch_inval_dcache(void *addr, size_t len) { (void)addr; (void)len; }

#elif defined(__aarch64__)

/* CTR_EL0.DminLine, bits [19:16]: log2 of the inner-shareable dcache line
 * in words; bytes = 4 << DminLine. */
static inline uintptr_t arch_dcache_line_bytes(void)
{
    uint64_t ctr = 0ULL;
    __asm__ __volatile__("mrs %0, ctr_el0" : "=r"(ctr));
    return (uintptr_t)(4U << ((ctr >> 16) & 0xFU));
}

/* Shared range walk: floor-align both the start and the last touched byte's
 * line, operate on the current line, stop when it equals the (closed) last
 * line, otherwise step one line forward.  This avoids round-up arithmetic
 * that could wrap on the final iteration.  dc_op is the full instruction
 * template, e.g. "dc cvac, %0". */
#define ARCH_DCACHE_RANGE(va, size, dc_op)                               \
    do {                                                                 \
        uintptr_t _start = (uintptr_t)(va);                              \
        size_t _size = (size);                                           \
        if (_start == 0U || _size == 0U ||                               \
            _size - 1U > UINTPTR_MAX - _start)                           \
            break;                                                       \
        uintptr_t _line = arch_dcache_line_bytes();                      \
        uintptr_t _cur = _start & ~(_line - 1U);                         \
        uintptr_t _last = (_start + _size - 1U) & ~(_line - 1U);         \
        for (;;) {                                                       \
            __asm__ __volatile__(dc_op : : "r"(_cur) : "memory");        \
            if (_cur == _last)                                           \
                break;                                                   \
            _cur += _line;                                               \
        }                                                                \
        arch_dma_mb();                                                   \
    } while (0)

// Clean data cache by virtual address to point of coherency
static inline void arch_flush_dcache(void *va, size_t size)
{
    ARCH_DCACHE_RANGE(va, size, "dc cvac, %0");
}

// Clean and invalidate data cache by virtual address to point of coherency
static inline void arch_flush_inval_dcache(void *va, size_t size)
{
    ARCH_DCACHE_RANGE(va, size, "dc civac, %0");
}

// Invalidate data cache by virtual address to point of coherency
static inline void arch_inval_dcache(void *va, size_t size)
{
    ARCH_DCACHE_RANGE(va, size, "dc ivac, %0");
}

#else
#error "Unknown architecture"
#endif

#endif
