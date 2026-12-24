#ifndef _KERNEL_SYNC_SEMAPHORE_H
#define _KERNEL_SYNC_SEMAPHORE_H

#include <stdint.h>
#include <arch/spinlock.h>
#include <sync/wait.h>

/*
 * IRQ-safe unbounded (64-bit) counting semaphore for kernel subsystems
 * (including uACPI 7.0.0 OSL, which uses semaphores both as binary locks
 * with initial_units=1 and as unbounded counting events with initial_units=0).
 *
 * Lock ordering (CONFIG_KERNEL_LOCKDEP):
 *   Level 0 (sleeping) : ksem_t conceptual acquire
 *   Level 1 (IRQ-safe) : ksem_t.lock  (spin_lock_irqsave)
 *   Level 2 (IRQ-safe) : ksem_t.wq.lock (via wait_queue_arm / wake_one)
 *
 * ksem_up() is strictly non-sleeping and safe from hard IRQ context or with
 * interrupts disabled.
 */

#define KSEM_TIMEOUT_INFINITE 0xFFFFU

typedef struct ksem {
    spinlock_T   lock;
    uint64_t     count;
    wait_queue_t wq;
} ksem_t;

void     ksem_init(ksem_t *sem, uint64_t initial_units);
void     ksem_up(ksem_t *sem);
int      ksem_down_timeout(ksem_t *sem, uint16_t timeout_ms);
uint64_t ksem_count(ksem_t *sem);

#endif /* _KERNEL_SYNC_SEMAPHORE_H */
