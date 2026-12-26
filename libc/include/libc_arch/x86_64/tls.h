#ifndef _LIBC_ARCH_X86_64_TLS_H
#define _LIBC_ARCH_X86_64_TLS_H

#include <stddef.h>
#include <stdint.h>
#include <pthread/tcb.h>
#include <sys/syscall.h>

#define OS01_ARCH_SET_FS 0x1002ULL
#define OS01_ARCH_GET_FS 0x1003ULL

/* Fast-path read of the current thread's TP via %fs:0.
 * Caller must ensure FS base has already been installed (e.g. multithreaded). */
static inline void *libc_arch_tls_get(void)
{
    void *tp = NULL;
    __asm__ __volatile__("movq %%fs:0, %0" : "=r"(tp));
    return tp;
}

/* Safe query of the raw FS base address, even before TLS is initialized. */
static inline void *libc_arch_tls_get_base(void)
{
    uint64_t cur_fs = 0;
    if (syscall2(SYS_arch_prctl, OS01_ARCH_GET_FS,
                 (uint64_t)(uintptr_t)&cur_fs) == 0)
        return (void *)(uintptr_t)cur_fs;
    return NULL;
}

static inline void libc_arch_tls_set(void *tp)
{
    (void)syscall2(SYS_arch_prctl, OS01_ARCH_SET_FS,
                   (uint64_t)(uintptr_t)tp);
}

/* x86_64 Variant II: TP == tcb. */
static inline os01_tcb_t *libc_arch_tp_to_tcb(void *tp)
{
    return (os01_tcb_t *)tp;
}

static inline void *libc_arch_tcb_to_tp(os01_tcb_t *tcb)
{
    return (void *)tcb;
}

#endif /* _LIBC_ARCH_X86_64_TLS_H */
