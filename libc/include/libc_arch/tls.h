#ifndef _LIBC_ARCH_TLS_H
#define _LIBC_ARCH_TLS_H

/* Arch-neutral thread-local storage (TLS) and thread entry facade.
 * Dispatches to the per-architecture override header (matching kernel/include/arch/). */
#if defined(__x86_64__)
#include <libc_arch/x86_64/tls.h>
#elif defined(__aarch64__)
#include <libc_arch/aarch64/tls.h>
#else
#error "Unsupported architecture for libc TLS facade"
#endif

/* Per-architecture thread entry trampoline (libc/arch/<arch>/pthread_entry.S).
 * Clears the frame pointer and hands the initial TCB argument to __pthread_start(). */
extern void __pthread_entry_stub(void);

#endif /* _LIBC_ARCH_TLS_H */
