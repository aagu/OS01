/* aarch64 spinlock — single-CPU-correct implementation.
 *
 * Field convention (matches x86_64 spinlock.h):
 *   lock->lock == 1  →  unlocked
 *   lock->lock == 0  →  locked
 *
 * Memory ordering:
 *   raw_spin_lock    = ACQUIRE  on the successful CAS (arch_atomic_cas uses
 *                      LDAXR; per the ARM ARM, LDAXR/STLXR pairs are at
 *                      least ACQUIRE/RELEASE — see the atomic.h upgrade in
 *                      step 2.1).
 *   raw_spin_unlock  = RELEASE  on the store that writes 1 back.
 *
 * We use arch_atomic_write() for the unlock store so that the RELEASE
 * comes from STLXR (paired with the LDAXR in raw_spin_lock's CAS).  Without
 * that, a compiler that elides the STLXR (treating the store as plain)
 * would lose the synchronisation — the brief explicitly required this.
 *
 * IRQ-safe variants use arch_local_irq_save/restore() from
 * kernel/include/arch/irq.h (already inline for aarch64); they save the full
 * DAIF as a uint64_t and restore it verbatim.  We do NOT use any
 * x86-specific pushfq/popfq here — that would be an arch-port bug.
 */

#ifndef _ARCH_AARCH64_SPINLOCK_H
#define _ARCH_AARCH64_SPINLOCK_H

#include <stdbool.h>
#include <stdint.h>
#include <arch/atomic.h>   /* arch_atomic_cas, arch_atomic_write,
                                   * arch_atomic_xchg */
#include <arch/irq.h>      /* arch_local_irq_save,
                                   * arch_local_irq_restore */
#include <arch/cpu.h>      /* arch_cpu_pause (yield) */

/* Match x86_64: 1=unlocked, 0=locked.  unsigned long is 64-bit on
 * aarch64 Linux/ELF, so it's the same width as uint64_t. */
typedef struct
{
    __volatile__ unsigned long lock;
} spinlock_T;

#define SPINLOCK_INIT { .lock = 1UL }

#ifdef OS01_CONC_TEST
void det_sched_spin_yield(const void *lock);
#endif

static inline void __attribute__((always_inline)) raw_spin_init(spinlock_T *lock)
{
    lock->lock = 1UL;
}

static inline bool __attribute__((always_inline)) raw_spin_is_locked(const spinlock_T *lock)
{
    return __atomic_load_n(&lock->lock, __ATOMIC_ACQUIRE) != 1UL;
}

static inline long __attribute__((always_inline)) raw_spin_trylock(spinlock_T *lock)
{
    /* xchg unconditionally swaps and returns the previous value.  If
     * the old value was 1 (unlocked), we just took the lock.  Return
     * non-zero (= old value) on success, matching x86_64's
     * xchgq-based trylock. */
    unsigned long prev = (unsigned long)arch_atomic_xchg(
        (volatile uint64_t *)&lock->lock, 0UL);
    return (long)prev;   /* 1 if we got it, 0 if it was already locked */
}

static inline void __attribute__((always_inline)) raw_spin_lock(spinlock_T *lock)
{
#ifdef OS01_CONC_TEST
    while (!raw_spin_trylock(lock)) {
        det_sched_spin_yield(lock);
    }
#else
    /* CAS spinloop: try to flip 1 → 0.  arch_atomic_cas uses LDAXR
     * (acquire) on the load and STLXR (release) on the store, so the
     * successful CAS acts as the critical-section's ACQUIRE — any
     * prior release-store (from the matching raw_spin_unlock) is
     * ordered-before the loads/stores that follow. */
    while (!arch_atomic_cas((volatile uint64_t *)&lock->lock, 1UL, 0UL)) {
        arch_cpu_pause();   /* `yield` — see kernel/include/arch/cpu.h */
    }
#endif
}

static inline void __attribute__((always_inline)) raw_spin_unlock(spinlock_T *lock)
{
    /* RELEASE store: must pair with the ACQUIRE in raw_spin_lock.
     * arch_atomic_write() now uses STLXR (post-upgrade), so this
     * provides the release semantics.  A bare `lock->lock = 1` would
     * be relaxed on aarch64. */
    arch_atomic_write((volatile uint64_t *)&lock->lock, 1UL);
}

/* Lock with IRQs disabled.  Returns the previous DAIF value, which
 * MUST be passed to raw_spin_unlock_irqrestore() to restore IRQ state.
 * (See kernel/include/arch/irq.h: arch_local_irq_save returns the full DAIF
 * as uint64_t, and arch_local_irq_restore writes it back verbatim.) */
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
