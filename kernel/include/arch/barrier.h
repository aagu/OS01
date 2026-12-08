#ifndef _ARCH_BARRIER_H
#define _ARCH_BARRIER_H

#if defined(OS01_HOST_TEST)
#define arch_mb()     __sync_synchronize()
#define arch_rmb()    __sync_synchronize()
#define arch_wmb()    __sync_synchronize()
#define arch_dma_mb() __sync_synchronize()
#define arch_io_wmb() do {} while (0)
#elif defined(__x86_64__)
#define arch_mb()     __asm__ __volatile__("mfence" ::: "memory")
#define arch_rmb()    __asm__ __volatile__("lfence" ::: "memory")
#define arch_wmb()    __asm__ __volatile__("sfence" ::: "memory")
#define arch_dma_mb() __sync_synchronize()
#define arch_io_wmb() do {} while (0)
#elif defined(__aarch64__)
#define arch_mb()     __asm__ __volatile__("dmb sy" ::: "memory")
#define arch_rmb()    __asm__ __volatile__("dmb ld" ::: "memory")
#define arch_wmb()    __asm__ __volatile__("dmb st" ::: "memory")
#define arch_dma_mb() __asm__ __volatile__("dsb sy" ::: "memory")
#define arch_io_wmb() __asm__ __volatile__("dsb st" ::: "memory")
#else
#error "Unsupported architecture"
#endif

#endif
