/* aarch64 spinlock — ARMv8.0 FIFO ticket lock (LL/SC + WFE).
 *
 * Layout (matches x86_64 spinlock.h — 8 bytes, 8-byte aligned):
 *   lock->ticket.owner == lock->ticket.next  ->  unlocked
 *   lock->ticket.owner != lock->ticket.next  ->  locked
 *   BSS zero-initialization (owner=0, next=0) is naturally unlocked.
 *
 * Memory ordering:
 *   raw_spin_lock    = ACQUIRE via 64-bit LDAXR on the uncontended fast path,
 *                      or via 32-bit LDAXR on ticket.owner on the WFE slow path.
 *   raw_spin_unlock  = RELEASE via STLR on ticket.owner (+1), which clears
 *                      waiting CPUs' exclusive monitors and wakes WFE even
 *                      when DAIF.I is masked.
 *
 * IRQ-safe variants use arch_local_irq_save/restore() from
 * kernel/include/arch/irq.h; they save the full DAIF as uint64_t and restore
 * it verbatim.
 */

#ifndef _ARCH_AARCH64_SPINLOCK_H
#define _ARCH_AARCH64_SPINLOCK_H

#include <stdbool.h>
#include <stdint.h>
#include <arch/irq.h>      /* arch_local_irq_save, arch_local_irq_restore */

typedef struct
{
    _Alignas(8) union {
        uint64_t raw;
        struct {
            uint32_t owner;
            uint32_t next;
        } ticket;
    };
} spinlock_T;

_Static_assert(sizeof(spinlock_T) == 8 && _Alignof(spinlock_T) == 8,
               "spinlock_T must remain 8 bytes, 8-byte aligned");

#define SPINLOCK_INIT { .raw = 0ULL }

#ifdef OS01_CONC_TEST
void det_sched_spin_yield(const void *lock);
#endif

static inline void __attribute__((always_inline)) raw_spin_init(spinlock_T *lock)
{
    __atomic_store_n(&lock->raw, 0ULL, __ATOMIC_RELAXED);
}

static inline bool __attribute__((always_inline)) raw_spin_is_locked(const spinlock_T *lock)
{
    uint64_t v = __atomic_load_n(&lock->raw, __ATOMIC_ACQUIRE);
    return (uint32_t)v != (uint32_t)(v >> 32);
}

static inline long __attribute__((always_inline)) raw_spin_trylock(spinlock_T *lock)
{
#if defined(OS01_HOST_TEST) || defined(OS01_CONC_TEST)
    uint64_t cur = __atomic_load_n(&lock->raw, __ATOMIC_RELAXED);
    if ((uint32_t)cur != (uint32_t)(cur >> 32))
        return 0L;
    uint64_t next = cur + (UINT64_C(1) << 32);
    return __atomic_compare_exchange_n(&lock->raw, &cur, next, false,
                                       __ATOMIC_ACQUIRE, __ATOMIC_RELAXED) ? 1L : 0L;
#else
    uint64_t val, tmp;
    uint32_t status;
    uint64_t inc = UINT64_C(1) << 32;
    __asm__ __volatile__(
        "1: ldaxr  %0, [%3]\n\t"
        "   lsr    %1, %0, #32\n\t"
        "   cmp    %w0, %w1\n\t"
        "   b.ne   2f\n\t"
        "   add    %1, %0, %4\n\t"
        "   stlxr  %w2, %1, [%3]\n\t"
        "   cbnz   %w2, 1b\n\t"
        "   b      3f\n\t"
        "2: clrex\n\t"
        "   mov    %w2, #1\n\t"
        "3:\n\t"
        : "=&r"(val), "=&r"(tmp), "=&r"(status)
        : "r"(&lock->raw), "r"(inc)
        : "cc", "memory"
    );
    return status == 0u ? 1L : 0L;
#endif
}

static inline void __attribute__((always_inline)) raw_spin_lock(spinlock_T *lock)
{
#ifdef OS01_CONC_TEST
    while (!raw_spin_trylock(lock)) {
        det_sched_spin_yield(lock);
    }
#elif defined(OS01_HOST_TEST)
    uint32_t my_ticket = __atomic_fetch_add(&lock->ticket.next, 1u, __ATOMIC_ACQUIRE);
    while (__atomic_load_n(&lock->ticket.owner, __ATOMIC_ACQUIRE) != my_ticket) {
        __asm__ __volatile__("" ::: "memory");
    }
#else
    uint64_t val, tmp;
    uint32_t status;
    uint64_t inc = UINT64_C(1) << 32;
    __asm__ __volatile__(
        "1: ldaxr  %0, [%3]\n\t"
        "   add    %1, %0, %4\n\t"
        "   stlxr  %w2, %1, [%3]\n\t"
        "   cbnz   %w2, 1b\n\t"
        : "=&r"(val), "=&r"(tmp), "=&r"(status)
        : "r"(&lock->raw), "r"(inc)
        : "memory"
    );
    uint32_t old_owner = (uint32_t)val;
    uint32_t my_ticket = (uint32_t)(val >> 32);
    if (old_owner != my_ticket) {
        uint32_t cur;
        __asm__ __volatile__(
            "1: ldaxr  %w0, [%1]\n\t"
            "   cmp    %w0, %w2\n\t"
            "   b.eq   2f\n\t"
            "   wfe\n\t"
            "   b      1b\n\t"
            "2: clrex\n\t"
            : "=&r"(cur)
            : "r"(&lock->ticket.owner), "r"(my_ticket)
            : "cc", "memory"
        );
    }
#endif
}

static inline void __attribute__((always_inline)) raw_spin_unlock(spinlock_T *lock)
{
    uint32_t next_owner = __atomic_load_n(&lock->ticket.owner, __ATOMIC_RELAXED) + 1u;
    __atomic_store_n(&lock->ticket.owner, next_owner, __ATOMIC_RELEASE);
}

/* Lock with IRQs disabled. Returns the previous DAIF value, which
 * MUST be passed to raw_spin_unlock_irqrestore() to restore IRQ state. */
static inline uint64_t __attribute__((always_inline))
raw_spin_lock_irqsave(spinlock_T *lock)
{
    uint64_t flags = arch_local_irq_save();
    raw_spin_lock(lock);
    return flags;
}

static inline void __attribute__((always_inline))
raw_spin_unlock_irqrestore(spinlock_T *lock, uint64_t flags)
{
    raw_spin_unlock(lock);
    arch_local_irq_restore(flags);
}

#include <sync/lockdep_spin.h>

#endif /* _ARCH_AARCH64_SPINLOCK_H */
