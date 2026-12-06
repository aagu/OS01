#ifndef _ARCH_IO_H
#define _ARCH_IO_H

/* Architecture-neutral MMIO register accessors.
 * x86_64 I/O port helpers live in <arch/x86_64/port_io.h>. */

#include <stdint.h>

static inline uint8_t  arch_readb(volatile void *a) { return *(volatile uint8_t  *)a; }
static inline uint16_t arch_readw(volatile void *a) { return *(volatile uint16_t *)a; }
static inline uint32_t arch_readl(volatile void *a) { return *(volatile uint32_t *)a; }
static inline uint64_t arch_readq(volatile void *a) { return *(volatile uint64_t *)a; }
static inline void     arch_writeb(volatile void *a, uint8_t  v) { *(volatile uint8_t  *)a = v; }
static inline void     arch_writew(volatile void *a, uint16_t v) { *(volatile uint16_t *)a = v; }
static inline void     arch_writel(volatile void *a, uint32_t v) { *(volatile uint32_t *)a = v; }
static inline void     arch_writeq(volatile void *a, uint64_t v) { *(volatile uint64_t *)a = v; }

#endif /* _ARCH_IO_H */
