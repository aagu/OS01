/* hosttests/mock/mm_quiesce_test_runtime.h
 *
 * Host-only runtime surface for compiling PRODUCTION
 * kernel/arch/aarch64/memory/vmm_gate.c and
 * kernel/arch/aarch64/memory/user_mm_quiesce.c on the host.
 *
 * Must be -included BEFORE any kernel header.
 */
#ifndef OS01_MM_QUIESCE_TEST_RUNTIME_H
#define OS01_MM_QUIESCE_TEST_RUNTIME_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

#include <config/limits.h>

/* Short-circuit heavy/arch-specific kernel headers. */
#define OS01_HOST_PERCPU_T_PROVIDED
#define OS01_HOST_SPINLOCK_T_PROVIDED
#define _ARCH_CPU_H
#define _ARCH_IRQ_H
#define _ARCH_SPINLOCK_H
#define _KERNEL_PERCPU_H
#define _KERNEL_SLAB_H
#define _AARCH64_IPI_H
#define OS01_AARCH64_USER_ASID_H
#define OS01_AARCH64_USER_MM_H
#define OS01_AARCH64_USER_TASK_H
#define OS01_AARCH64_PAGE_TABLE_H
#define OS01_AARCH64_VMM_BACKEND_H

#define AARCH64_TTBR_BASE_MASK      0x0000FFFFFFFFF000ULL
#define AARCH64_IPI_VECTOR_MM_QUIESCE 0x42

struct pt_regs;
typedef struct pt_regs pt_regs_t;
struct cpumask;
typedef struct cpumask cpumask_t;

void *kzalloc(size_t sz);
size_t kfree(void *p);
uint32_t percpu_table_capacity(void);
uint32_t dtb_cpu_count(void);

typedef struct percpu {
    uint64_t self;
    uint64_t need_resched;
    uint32_t online;
    uint32_t scheduler_ok;
    uint32_t nr_running;
    uint32_t cpu_capacity;
    uint32_t cpu_arch_id;
    uint32_t ipi_ready;
    uint32_t tlb_ack_gen;
    uint64_t user_live_ttbr0;
    uint64_t user_live_root_pa;
    uint8_t  user_live_asid;
    uint8_t  user_live_root_is_user;
} percpu_t;

extern percpu_t *percpu_data;
extern uint32_t num_cpus;
extern uint32_t g_test_cpu_id;

static inline uint32_t cpu_id(void)
{
    return __atomic_load_n(&g_test_cpu_id, __ATOMIC_ACQUIRE);
}

/* Spinlock with real lock/unlock state tracking so hosttests can verify
 * mm_quiesce_lock is unlocked on timeout / error paths. */
typedef struct { unsigned long lock; } spinlock_T;
#ifndef SPINLOCK_INIT
#define SPINLOCK_INIT { .lock = 1UL }
#endif
static inline void raw_spin_init(spinlock_T *l) { l->lock = 1UL; }
static inline _Bool raw_spin_is_locked(const spinlock_T *l) { return __atomic_load_n(&l->lock, __ATOMIC_ACQUIRE) != 1UL; }
static inline _Bool spin_is_locked(const spinlock_T *l) { return raw_spin_is_locked(l); }
static inline void spin_init(spinlock_T *l) { l->lock = 1UL; }
static inline void spin_lock(spinlock_T *l)
{
    __atomic_store_n(&l->lock, 0UL, __ATOMIC_RELEASE);
}
static inline void spin_unlock(spinlock_T *l)
{
    __atomic_store_n(&l->lock, 1UL, __ATOMIC_RELEASE);
}
static inline uint64_t spin_lock_irqsave(spinlock_T *l)
{
    spin_lock(l);
    return 0;
}
static inline void spin_unlock_irqrestore(spinlock_T *l, uint64_t flags)
{
    (void)flags;
    spin_unlock(l);
}

/* Mockable IRQ and CPU primitives provided by test_aarch64_mm_quiesce.c */
extern bool g_test_irqs_disabled;
static inline bool arch_irqs_disabled(void)
{
    return __atomic_load_n(&g_test_irqs_disabled, __ATOMIC_ACQUIRE);
}
static inline void arch_local_irq_disable(void)
{
    __atomic_store_n(&g_test_irqs_disabled, true, __ATOMIC_RELEASE);
}
static inline void arch_local_irq_enable(void)
{
    __atomic_store_n(&g_test_irqs_disabled, false, __ATOMIC_RELEASE);
}
static inline void arch_cpu_pause(void) {}
static inline void arch_cpu_halt(void) {}

/* Production hooks implemented/mocked by the test TU */
void ipi_broadcast(uint8_t vector, const cpumask_t *targets);
void aarch64_asid_tlbi(uint8_t asid);
void aarch64_user_restore_kernel_root(void);

/* Declarations for production user_mm_quiesce.c */
int aarch64_mm_quiesce_init(uint32_t ncpus);
void aarch64_mm_quiesce_sgi_handler(uint32_t intid, uint64_t param, pt_regs_t *regs);
int aarch64_mm_quiesce_root(uint64_t root_pa, uint8_t asid);

/* Host-test seam functions in user_mm_quiesce.c */
void aarch64_mm_quiesce_test_reset(void);
void aarch64_mm_quiesce_test_set_ack_gen(uint32_t cpu, uint32_t gen);
uint32_t aarch64_mm_quiesce_test_get_ack_gen(uint32_t cpu);
bool aarch64_mm_quiesce_test_lock_is_unlocked(void);

#endif /* OS01_MM_QUIESCE_TEST_RUNTIME_H */
