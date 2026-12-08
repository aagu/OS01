#ifndef _ARCH_UACCESS_H
#define _ARCH_UACCESS_H

/*
 * Arch-neutral facade for uaccess prefault and bulk fault-guarded copy
 * primitives.  Per-architecture MMU/uaccess internals stay in
 * <arch/<arch>/uaccess.h> and are NOT included here so public <memory/uaccess.h>
 * preserves its header boundary.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Prefault a syscall buffer at an audited, sleepable call site. The copy
 * itself still needs a fault guard. Other architectures handle these pages
 * in their own uaccess implementation. */
#if defined(__x86_64__) && !defined(OS01_HOST_TEST)
int uaccess_prefault(uint64_t addr, size_t len, bool writable);
#else
static inline int uaccess_prefault(uint64_t addr, size_t len, bool writable)
{
    (void)addr;
    (void)len;
    (void)writable;
    return 0;
}
#endif

/* ── Fault-guarded bulk user-copy region ──────────────────────────
 * On architectures that use setjmp/longjmp fault recovery (x86_64,
 * and OS01_HOST_TEST), uaccess_fault_begin() arms current->fault_jmp
 * once across a loop of row copies so uaccess_copy_from_user_fast()
 * can copy without per-row setjmp overhead.  On architectures with
 * exception-table uaccess (aarch64), the guard is a no-op and
 * uaccess_copy_from_user_fast() delegates to copy_from_user_ft().
 *
 * NOTE: uaccess_fault_begin() MUST be a macro in the caller's stack
 * frame because __builtin_setjmp() cannot outlive a returning helper. */
typedef void *uaccess_jmp_buf[8];

struct uaccess_fault_state {
    uaccess_jmp_buf jb;
    void **old_jmp;
    void (*old_cb)(void *);
    void *old_arg;
};

#if defined(__x86_64__) || defined(OS01_HOST_TEST)
#define uaccess_fault_begin(state)                            \
    do {                                                      \
        (state).old_jmp = current->fault_jmp;                 \
        (state).old_cb = current->fault_cleanup;              \
        (state).old_arg = current->fault_cleanup_arg;         \
        current->fault_jmp = (void **)(state).jb;             \
        current->fault_cleanup = NULL;                        \
        current->fault_cleanup_arg = NULL;                    \
    } while (0);                                              \
    if (__builtin_setjmp((void **)(state).jb) == 0)

#define uaccess_fault_end(state)                              \
    do {                                                      \
        current->fault_jmp = (state).old_jmp;                 \
        current->fault_cleanup = (state).old_cb;              \
        current->fault_cleanup_arg = (state).old_arg;         \
    } while (0)
#else
#define uaccess_fault_begin(state)                            \
    (void)(state);                                            \
    if (1)
#define uaccess_fault_end(state) ((void)(state))
#endif

static inline int uaccess_copy_from_user_fast(void *dst, const void *src,
                                              size_t n)
{
#if defined(__x86_64__) && !defined(OS01_HOST_TEST)
    __builtin_memcpy(dst, src, n);
    return 0;
#else
    return (copy_from_user_ft(dst, src, n) < 0) ? -1 : 0;
#endif
}

#endif /* _ARCH_UACCESS_H */
