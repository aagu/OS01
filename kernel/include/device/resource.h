/* kernel/include/device/resource.h — Unified hardware resource descriptor (UDM-1)
 *
 * Architecture-neutral representation of MMIO, PIO, IRQ, and DMA windows
 * attached to a struct device.  Zero arch-specific headers or inline I/O.
 */
#ifndef _DEVICE_RESOURCE_H
#define _DEVICE_RESOURCE_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

enum resource_type {
    RESOURCE_NONE = 0,
    RESOURCE_MMIO,
    RESOURCE_PIO,
    RESOURCE_IRQ,
    RESOURCE_DMA,
};

/* Resource attribute flags (bitmask) */
#define RESOURCE_F_PREFETCHABLE  (1u << 0)
#define RESOURCE_F_64BIT         (1u << 1)
#define RESOURCE_F_IRQ_EDGE      (1u << 2)
#define RESOURCE_F_IRQ_LEVEL     (1u << 3)
#define RESOURCE_F_IRQ_SHARED    (1u << 4)
#define RESOURCE_F_DMA_COHERENT  (1u << 5)

struct resource {
    enum resource_type type;
    uint64_t           start;  /* Inclusive start (PA, IO port, IRQ/INTID, DMA base) */
    uint64_t           end;    /* Inclusive end (size = end - start + 1) */
    uint32_t           flags;
    const char        *name;
};

static inline bool resource_valid(const struct resource *r)
{
    return r != NULL && r->type != RESOURCE_NONE && r->end >= r->start;
}

static inline uint64_t resource_size(const struct resource *r)
{
    if (!resource_valid(r))
        return 0;
    return (r->end - r->start) + 1ULL;
}

static inline struct resource resource_mmio(uint64_t phys_start, uint64_t size,
                                            uint32_t flags, const char *name)
{
    struct resource r;
    r.type  = (size > 0) ? RESOURCE_MMIO : RESOURCE_NONE;
    r.start = phys_start;
    r.end   = (size > 0) ? (phys_start + size - 1ULL) : 0;
    r.flags = flags;
    r.name  = name;
    return r;
}

static inline struct resource resource_pio(uint64_t port_start, uint64_t size,
                                           uint32_t flags, const char *name)
{
    struct resource r;
    r.type  = (size > 0) ? RESOURCE_PIO : RESOURCE_NONE;
    r.start = port_start;
    r.end   = (size > 0) ? (port_start + size - 1ULL) : 0;
    r.flags = flags;
    r.name  = name;
    return r;
}

static inline struct resource resource_irq(uint64_t irq_num, uint32_t flags,
                                           const char *name)
{
    struct resource r;
    r.type  = RESOURCE_IRQ;
    r.start = irq_num;
    r.end   = irq_num;
    r.flags = flags;
    r.name  = name;
    return r;
}

static inline struct resource resource_dma(uint64_t dma_start, uint64_t size,
                                           uint32_t flags, const char *name)
{
    struct resource r;
    r.type  = (size > 0) ? RESOURCE_DMA : RESOURCE_NONE;
    r.start = dma_start;
    r.end   = (size > 0) ? (dma_start + size - 1ULL) : 0;
    r.flags = flags;
    r.name  = name;
    return r;
}

#endif /* _DEVICE_RESOURCE_H */
