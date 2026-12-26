#ifndef _LIBC_ARCH_AARCH64_TLS_H
#define _LIBC_ARCH_AARCH64_TLS_H

#include <stddef.h>
#include <stdint.h>
#include <pthread/tcb.h>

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

/* AArch64 Variant I: TP = (uintptr_t)tcb + sizeof(os01_tcb_t). */
static inline os01_tcb_t *libc_arch_tp_to_tcb(void *tp)
{
    if (!tp)
        return NULL;
    return (os01_tcb_t *)((uintptr_t)tp - sizeof(os01_tcb_t));
}

static inline void *libc_arch_tcb_to_tp(os01_tcb_t *tcb)
{
    if (!tcb)
        return NULL;
    return (void *)((uintptr_t)tcb + sizeof(os01_tcb_t));
}

#endif /* _LIBC_ARCH_AARCH64_TLS_H */
