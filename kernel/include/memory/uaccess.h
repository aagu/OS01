#ifndef _KERNEL_UACCESS_H
#define _KERNEL_UACCESS_H

// kernel/include/memory/uaccess.h — syscall-boundary DoS hardening
//
// Public surface of the uaccess subsystem: the fault-tolerant user
// copy primitives and the fast syscall-entry range check.  All
// user-pointer dereferences on the syscall / signal-delivery path MUST
// go through the primitives declared here (or through the owning
// architecture's write-preparation API — x86:
// <arch/x86_64/uaccess.h>).  See docs/superpowers/specs/2026-08-23-
// syscall-boundary-audit-design.md for the full design rationale.
//
// (mm-architecture-boundaries Task 3: the x86 address window, jmp
// buffer, strnlen_user and the locked write-preparation pair moved to
// <arch/x86_64/uaccess.h>; this header carries no MMU or VFS include
// any more.)

#include <stdint.h>
#include <stddef.h>      // size_t
#include <sys/types.h>   // ssize_t (libc + sysroot both typedef long)
#include <stdbool.h>

// Forward declarations (avoid circular task.h ↔ vma.h)
struct mm_struct;
typedef struct mm_struct mm_t;

// ── Bounce-buffer block size for Cat C syscalls (read/write/sendto/
//    recvfrom).  VFS/FS callbacks write into this kernel buffer; the user
//    pointer is only touched by copy_*_ft.  64 KiB matches the largest
//    reasonable single fs read and stays clear of the kernel stack. ──────
#define UACCESS_BOUNCE_SIZE (64 * 1024)

// ── exec argv/envp limits (Cat A' deep copy, Task 5) ───────
// MAX_ARGV:        at most this many pointers in argv[]/envp[]
// MAX_ARG_STRLEN:  per-element string length cap (incl. NUL)
// MAX_ARG_TOTAL:   combined cap across all elements in argv OR envp
// Exceeding any of these returns -E2BIG (no crash).
#define MAX_ARGV          128
#define MAX_ARG_STRLEN    4096
#define MAX_ARG_TOTAL     65536

// ── Fault-tolerant user-memory primitives ──────────────────
//
// All four return ssize_t for consistency with the size_t n argument:
//   >= 0: bytes copied (== n on success; never short-counted)
//   <  0: -EFAULT on fault; kernel-to-user may also return -ENOMEM during
//         COW preparation (the _ft primitives never return partial counts)
//
// The _res variants take an explicit cleanup callback (Task 2 wires these
// to release mm->lock / wait-queue refs that the longjmp would otherwise
// leak).  The plain variants are convenience wrappers that pass NULL for
// the callback — use them when no resource needs releasing.
ssize_t copy_to_user_ft_res(void *dst, const void *src, size_t n,
                            void (*on_fault)(void *), void *arg);
ssize_t copy_from_user_ft_res(void *dst, const void *src, size_t n,
                              void (*on_fault)(void *), void *arg);

static inline ssize_t copy_to_user_ft(void *dst, const void *src, size_t n)
{
    return copy_to_user_ft_res(dst, src, n, NULL, NULL);
}

static inline ssize_t copy_from_user_ft(void *dst, const void *src, size_t n)
{
    return copy_from_user_ft_res(dst, src, n, NULL, NULL);
}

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

// ── Syscall entry-point check (used by every handler with user ptrs) ──
//
// Returns true iff [addr, addr+len) is fully mapped into the current task
// with effective permissions matching `writable`.  This is the fast-reject
// gate; if it returns true the handler may proceed but should still use
// copy_*_ft for the actual access (check_user_range is a snapshot, not a
// pin — munmap can race the gap between check and use).
//
// On any failure returns false (handler maps to -EFAULT).  Implements the
// four checks from the design §3:
//   1. addr != 0 && len > 0           (len==0 → true no-op)
//   2. addr >= USER_MIN_ADDR
//   3. addr < addr_limit && len <= addr_limit - addr (overflow-safe)
//   4. the owning architecture's range-accessible walker
//      (x86: arch/x86_64/mmu.h)
//
// Writable prechecks accept COW only when its VMA permits writing and is
// not VMA_IO. They do not allocate or change PTEs; actual output must use
// copy_to_user_ft or the owning architecture's locked write pair.
bool syscall_check_user_range(uint64_t addr, uint64_t len, bool writable);

/* Classify a raw pointer address against the owning architecture's user VA
 * window: true = user pointer (needs the locked write-preparation pair
 * before a kernel-side write), false = kernel pointer (write directly).
 * Kernel-agnostic consumer: devfs random_read (AAGU-5 Cat C / Task 8 split).
 *   x86_64:  [X86_USER_MIN_ADDR, current->addr_limit)
 *   aarch64: [AARCH64_USER_MIN, AARCH64_USER_LIMIT) */
bool uaccess_addr_is_user(uint64_t addr);

/* Validate-and-lock a user write range before a kernel-side write into it
 * (getrandom / devfs random read).  Kernel buffers pass through without
 * check.  On success the caller MUST call uaccess_user_write_end(); on
 * failure returns -EFAULT / -ENOMEM with nothing held.
 *   x86_64:  holds current->mm->pgdir_lock across the write (getrandom
 *            parity — see <arch/x86_64/uaccess.h> user_write_range_begin).
 *   aarch64: validates and resolves lazy anon/COW pages via
 *            syscall_prepare_user_write, without pinning mm->lock (no
 *            concurrent-munmap pin exists on aarch64 yet). */
int uaccess_user_write_begin(uint64_t addr, size_t len);
void uaccess_user_write_end(void);

/* Prepare [addr, addr+len) for a subsequent kernel-to-user write (e.g.
 * copy_to_user_ft).  x86_64 forwards to syscall_check_user_range;
 * AArch64 also resolves lazy anonymous pages / COW splits before blocking.
 * Returns 0 on success, -EFAULT or -ENOMEM on failure. */
int syscall_prepare_user_write(uint64_t addr, uint64_t len);

/* Bounded user-string length scan (excluding NUL) within the architecture's
 * user address window.  When max == 0, validates that addr lies in the user
 * address window and returns 0 or -EFAULT.  When max > 0, returns 0..max
 * (== max if no NUL within max bytes) or -EFAULT on fault / range violation. */
int syscall_strnlen_user(uint64_t addr, size_t max);

#endif // _KERNEL_UACCESS_H
