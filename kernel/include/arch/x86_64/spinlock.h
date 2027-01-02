#ifndef __SPINLOCK_H__
#define __SPINLOCK_H__

#include "linkage.h"
#include <stdbool.h>
#include <stdint.h>
#include <arch/x86_64/regs.h>   // RFLAGS_IF

/* 8-byte FIFO ticket spinlock (matches aarch64 spinlock.h):
 *   ticket.owner == ticket.next  ->  unlocked
 *   ticket.owner != ticket.next  ->  locked
 *   BSS zero-initialization (owner=0, next=0) is naturally unlocked. */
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
uint64_t det_sched_irq_save(void);
void det_sched_irq_restore(uint64_t flags);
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
    uint64_t cur = __atomic_load_n(&lock->raw, __ATOMIC_RELAXED);
    if ((uint32_t)cur != (uint32_t)(cur >> 32))
        return 0L;
    uint64_t next = cur + (UINT64_C(1) << 32);
    return __atomic_compare_exchange_n(&lock->raw, &cur, next, false,
                                       __ATOMIC_ACQUIRE, __ATOMIC_RELAXED) ? 1L : 0L;
}

static inline void __attribute__((always_inline)) raw_spin_lock(spinlock_T *lock)
{
#ifdef OS01_CONC_TEST
    while (!raw_spin_trylock(lock)) {
        det_sched_spin_yield(lock);
    }
#elif defined(OS01_HOST_TEST)
    extern int sched_yield(void);
    uint32_t my_ticket = __atomic_fetch_add(&lock->ticket.next, 1u, __ATOMIC_ACQUIRE);
    unsigned spins = 0;
    while (__atomic_load_n(&lock->ticket.owner, __ATOMIC_ACQUIRE) != my_ticket) {
        if ((++spins & 1023u) == 0u) {
            (void)sched_yield();
        } else {
            __asm__ __volatile__("pause" ::: "memory");
        }
    }
#else
    uint32_t my_ticket = __atomic_fetch_add(&lock->ticket.next, 1u, __ATOMIC_ACQUIRE);
    while (__atomic_load_n(&lock->ticket.owner, __ATOMIC_ACQUIRE) != my_ticket) {
        __asm__ __volatile__("pause" ::: "memory");
    }
#endif
}

static inline void __attribute__((always_inline)) raw_spin_unlock(spinlock_T *lock)
{
    uint32_t next_owner = __atomic_load_n(&lock->ticket.owner, __ATOMIC_RELAXED) + 1u;
    __atomic_store_n(&lock->ticket.owner, next_owner, __ATOMIC_RELEASE);
}

// ── Interrupt-safe variants ────────────────────────────
// Used when a spinlock may be contended between a task
// and an interrupt handler on the SAME CPU — without
// disabling IRQs, the handler spins forever trying to
// acquire a lock already held by the interrupted code.

// Lock and save the current interrupt flag (RFLAGS.IF).
// Returns the old RFLAGS value — pass to _irqrestore.
static inline uint64_t __attribute__((always_inline)) raw_spin_lock_irqsave(spinlock_T *lock)
{
#ifdef OS01_CONC_TEST
    uint64_t flags = det_sched_irq_save();
    raw_spin_lock(lock);
    return flags;
#elif defined(OS01_HOST_TEST)
    raw_spin_lock(lock);
    return 0;
#else
    uint64_t flags;
    __asm__ __volatile__(
        "pushfq          \n\t"
        "popq  %0        \n\t"
        "cli             \n\t"
        : "=r"(flags)
        :
        : "memory"
    );
    raw_spin_lock(lock);
    return flags;
#endif
}

// Unlock and restore the interrupt flag to the state
// saved by raw_spin_lock_irqsave.
static inline void __attribute__((always_inline)) raw_spin_unlock_irqrestore(spinlock_T *lock, uint64_t flags)
{
    raw_spin_unlock(lock);
#ifdef OS01_CONC_TEST
    det_sched_irq_restore(flags);
#elif !defined(OS01_HOST_TEST)
    // Re-enable interrupts ONLY if they were enabled before lock
    if (flags & RFLAGS_IF) {
        __asm__ __volatile__("sti" ::: "memory");
    }
#else
    (void)flags;
#endif
}

#include <sync/lockdep_spin.h>

#endif
