#ifndef _LIBC_ARCH_AARCH64_TLS_H
#define _LIBC_ARCH_AARCH64_TLS_H

#include <stddef.h>
#include <stdint.h>

static inline void *libc_arch_tls_get(void)
{
    uint64_t tp = 0;
    __asm__ __volatile__("mrs %0, tpidr_el0" : "=r"(tp));
    return (void *)(uintptr_t)tp;
}

static inline void *libc_arch_tls_get_base(void)
{
    return libc_arch_tls_get();
}

static inline void libc_arch_tls_set(void *tp)
{
    __asm__ __volatile__("msr tpidr_el0, %0"
                         :: "r"((uint64_t)(uintptr_t)tp)
                         : "memory");
}

#endif /* _LIBC_ARCH_AARCH64_TLS_H */
