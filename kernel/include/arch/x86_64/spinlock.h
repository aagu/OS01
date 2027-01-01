#ifndef __SPINLOCK_H__
#define __SPINLOCK_H__

#include "linkage.h"
#include <stdbool.h>
#include <stdint.h>
#include <arch/x86_64/regs.h>   // RFLAGS_IF

typedef struct
{
    __volatile__ unsigned long lock; //1:unlock,0:lock
}spinlock_T;

#define SPINLOCK_INIT { .lock = 1L }

#ifdef OS01_CONC_TEST
void det_sched_spin_yield(const void *lock);
uint64_t det_sched_irq_save(void);
void det_sched_irq_restore(uint64_t flags);
#endif

static inline void __attribute__((always_inline)) raw_spin_init(spinlock_T *lock)
{
	lock->lock = 1L;
}

static inline bool __attribute__((always_inline)) raw_spin_is_locked(const spinlock_T *lock)
{
	return __atomic_load_n(&lock->lock, __ATOMIC_ACQUIRE) != 1UL;
}

static inline long __attribute__((always_inline)) raw_spin_trylock(spinlock_T * lock)
{
	/* raw_spin_lock() decrements the word even when another CPU owns it. */
	unsigned long unlocked = 1;
	return __atomic_compare_exchange_n(&lock->lock, &unlocked, 0, 0,
	                                   __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
}

static inline void __attribute__((always_inline)) raw_spin_lock(spinlock_T *lock)
{
#ifdef OS01_CONC_TEST
	while (!raw_spin_trylock(lock)) {
		det_sched_spin_yield(lock);
	}
#else
	__asm__	__volatile__	(	"1:	\n\t"
					"lock	decq	%0	\n\t"
					"jns	3f	\n\t"
					"2:	\n\t"
					"pause	\n\t"
					"cmpq	$0,	%0	\n\t"
					"jle	2b	\n\t"
					"jmp	1b	\n\t"
					"3:	\n\t"
					:"=m"(lock->lock)
					:
					:"memory"
				);
#endif
}

static inline void __attribute__((always_inline)) raw_spin_unlock(spinlock_T * lock)
{
#ifdef OS01_CONC_TEST
	__atomic_store_n(&lock->lock, 1UL, __ATOMIC_RELEASE);
#else
	__asm__	__volatile__	(	"movq	$1,	%0	\n\t"
					:"=m"(lock->lock)
					:
					:"memory"
				);
#endif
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
