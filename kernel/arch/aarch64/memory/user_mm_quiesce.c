/* kernel/arch/aarch64/memory/user_mm_quiesce.c — Cross-core IPI remote
 * mm/TLB quiesce engine for AArch64 (GICv2 & GICv3, dynamic SMP).
 *
 * See docs/memory/aarch64-ipi-mm-quiesce-spec.md for the lock hierarchy,
 * happens-before proof, and protocol specification.
 *
 * Compiles cleanly for both the AArch64 kernel and host clang tests
 * (-DOS01_HOST_TEST).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <errno.h>

#include <arch/cpu.h>
#include <arch/irq.h>
#include <arch/spinlock.h>
#include <arch/aarch64/ipi.h>
#include <arch/aarch64/page_table.h>
#include <arch/aarch64/user_asid.h>
#include <arch/aarch64/user_mm.h>
#include <arch/aarch64/user_task.h>
#include <arch/aarch64/vmm_gate.h>
#include <lib/cpumask.h>
#include <memory/slab.h>
#include <percpu/percpu.h>

#ifndef MM_QUIESCE_TIMEOUT_CYCLES
#ifdef OS01_HOST_TEST
#define MM_QUIESCE_TIMEOUT_CYCLES 4096ULL
#else
#define MM_QUIESCE_TIMEOUT_CYCLES 1000000000ULL
#endif
#endif

static uint32_t *mm_quiesce_ack_gen;
static uint32_t *mm_quiesce_target_gen;
static cpumask_t mm_quiesce_target_mask;
static uint32_t mm_quiesce_capacity;
static bool mm_quiesce_ready;
static uint64_t g_quiesce_target_root_pa;
static spinlock_T mm_quiesce_lock = { .lock = 1UL };

#ifdef OS01_HOST_TEST
extern uint64_t aarch64_mm_quiesce_test_read_ttbr0_pa(void);

static inline uint64_t mm_quiesce_read_local_ttbr0_pa(void)
{
    return aarch64_mm_quiesce_test_read_ttbr0_pa() & AARCH64_TTBR_BASE_MASK;
}

static inline void mm_quiesce_dsb_ishst(void)
{
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

void aarch64_mm_quiesce_test_reset(void)
{
    if (mm_quiesce_ack_gen) {
        kfree(mm_quiesce_ack_gen);
        mm_quiesce_ack_gen = NULL;
    }
    if (mm_quiesce_target_gen) {
        kfree(mm_quiesce_target_gen);
        mm_quiesce_target_gen = NULL;
    }
    cpumask_free(&mm_quiesce_target_mask);
    mm_quiesce_capacity = 0;
    __atomic_store_n(&mm_quiesce_ready, false, __ATOMIC_RELEASE);
    __atomic_store_n(&g_quiesce_target_root_pa, 0, __ATOMIC_RELEASE);
    mm_quiesce_lock.lock = 1UL;
}

void aarch64_mm_quiesce_test_set_ack_gen(uint32_t cpu, uint32_t gen)
{
    if (mm_quiesce_ack_gen && cpu < mm_quiesce_capacity)
        __atomic_store_n(&mm_quiesce_ack_gen[cpu], gen, __ATOMIC_RELEASE);
}

uint32_t aarch64_mm_quiesce_test_get_ack_gen(uint32_t cpu)
{
    if (!mm_quiesce_ack_gen || cpu >= mm_quiesce_capacity)
        return 0;
    return __atomic_load_n(&mm_quiesce_ack_gen[cpu], __ATOMIC_ACQUIRE);
}

bool aarch64_mm_quiesce_test_lock_is_unlocked(void)
{
    return __atomic_load_n(&mm_quiesce_lock.lock, __ATOMIC_ACQUIRE) == 1UL;
}
#else
static inline uint64_t mm_quiesce_read_local_ttbr0_pa(void)
{
    uint64_t ttbr0 = 0;
    __asm__ __volatile__("mrs %0, ttbr0_el1" : "=r"(ttbr0));
    return ttbr0 & AARCH64_TTBR_BASE_MASK;
}

static inline void mm_quiesce_dsb_ishst(void)
{
    __asm__ __volatile__("dsb ishst" ::: "memory");
}
#endif

int aarch64_mm_quiesce_init(uint32_t ncpus)
{
    if (ncpus == 0 || ncpus == UINT32_MAX)
        return -EINVAL;
    if (__atomic_load_n(&mm_quiesce_ready, __ATOMIC_ACQUIRE))
        return (mm_quiesce_capacity >= ncpus) ? 0 : -EINVAL;

    uint32_t *ack = kzalloc((size_t)ncpus * sizeof(*ack));
    if (!ack)
        return -ENOMEM;

    uint32_t *target = kzalloc((size_t)ncpus * sizeof(*target));
    if (!target) {
        kfree(ack);
        return -ENOMEM;
    }

    cpumask_t mask = {0};
    if (cpumask_alloc_n(&mask, ncpus) != 0) {
        kfree(target);
        kfree(ack);
        return -ENOMEM;
    }

    mm_quiesce_ack_gen = ack;
    mm_quiesce_target_gen = target;
    mm_quiesce_target_mask = mask;
    mm_quiesce_capacity = ncpus;
    __atomic_store_n(&g_quiesce_target_root_pa, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&mm_quiesce_ready, true, __ATOMIC_RELEASE);
    return 0;
}

void aarch64_mm_quiesce_sgi_handler(uint32_t intid, uint64_t param,
                                    pt_regs_t *regs)
{
    (void)intid;
    (void)param;
    (void)regs;

    uint32_t cpu = cpu_id();
    uint64_t target_pa = __atomic_load_n(&g_quiesce_target_root_pa,
                                         __ATOMIC_ACQUIRE);

    if (cpu < __atomic_load_n(&num_cpus, __ATOMIC_ACQUIRE)) {
        percpu_t *pcpu = &percpu_data[cpu];
        if (target_pa != 0 &&
            __atomic_load_n(&pcpu->user_live_root_is_user, __ATOMIC_ACQUIRE) &&
            __atomic_load_n(&pcpu->user_live_root_pa, __ATOMIC_ACQUIRE) == target_pa) {
            aarch64_user_restore_kernel_root();
            __atomic_store_n(&pcpu->need_resched, 1, __ATOMIC_RELEASE);
        }
    }

    if (mm_quiesce_ack_gen && cpu < mm_quiesce_capacity) {
        __atomic_fetch_add(&mm_quiesce_ack_gen[cpu], 1u, __ATOMIC_RELEASE);
    }
}

int aarch64_mm_quiesce_root(uint64_t root_pa, uint8_t asid)
{
    if (root_pa == 0)
        return -EINVAL;

    /* Step 3: Local hardware TTBR0_EL1 must already be detached. */
    if (mm_quiesce_read_local_ttbr0_pa() == root_pa)
        return -EBUSY;

    /* Step 4: Single-core / uncontended fast path (zero IPI, no global lock). */
    if (!aarch64_pt_root_is_published(&root_pa)) {
        aarch64_asid_tlbi(asid);
        return 0;
    }

    /* Step 5: Cross-core IPI detach path. */
    if (arch_irqs_disabled())
        return -EBUSY;
    if (!__atomic_load_n(&mm_quiesce_ready, __ATOMIC_ACQUIRE))
        return -EBUSY;

    spin_lock(&mm_quiesce_lock); /* IRQs remain ENABLED */

    if (!aarch64_pt_root_is_published(&root_pa)) {
        spin_unlock(&mm_quiesce_lock);
        aarch64_asid_tlbi(asid);
        return 0;
    }

    uint32_t self = cpu_id();
    uint32_t ncpus = __atomic_load_n(&num_cpus, __ATOMIC_ACQUIRE);
    if (ncpus > mm_quiesce_capacity)
        ncpus = mm_quiesce_capacity;

    cpumask_zero(&mm_quiesce_target_mask);
    for (uint32_t c = 0; c < ncpus; c++) {
        if (c == self)
            continue;
        percpu_t *pcpu = &percpu_data[c];
        if (__atomic_load_n(&pcpu->online, __ATOMIC_ACQUIRE) &&
            __atomic_load_n(&pcpu->ipi_ready, __ATOMIC_ACQUIRE) &&
            __atomic_load_n(&pcpu->user_live_root_is_user, __ATOMIC_ACQUIRE) &&
            __atomic_load_n(&pcpu->user_live_root_pa, __ATOMIC_ACQUIRE) == root_pa) {
            cpumask_set(c, &mm_quiesce_target_mask);
        }
    }

    if (!cpumask_empty(&mm_quiesce_target_mask)) {
        __atomic_store_n(&g_quiesce_target_root_pa, root_pa, __ATOMIC_RELEASE);

        uint32_t c;
        for_each_cpu(c, &mm_quiesce_target_mask) {
            mm_quiesce_target_gen[c] =
                __atomic_load_n(&mm_quiesce_ack_gen[c], __ATOMIC_RELAXED) + 1u;
        }
        mm_quiesce_dsb_ishst();
        ipi_broadcast(AARCH64_IPI_VECTOR_MM_QUIESCE, &mm_quiesce_target_mask);

        uint64_t spins = 0;
        while (!cpumask_empty(&mm_quiesce_target_mask)) {
            for_each_cpu(c, &mm_quiesce_target_mask) {
                uint32_t ack = __atomic_load_n(&mm_quiesce_ack_gen[c],
                                               __ATOMIC_ACQUIRE);
                if ((int32_t)(ack - mm_quiesce_target_gen[c]) >= 0) {
                    cpumask_clear(c, &mm_quiesce_target_mask);
                }
            }
            if (cpumask_empty(&mm_quiesce_target_mask))
                break;
            arch_cpu_pause();
            if (++spins >= MM_QUIESCE_TIMEOUT_CYCLES) {
                __atomic_store_n(&g_quiesce_target_root_pa, 0, __ATOMIC_RELEASE);
                spin_unlock(&mm_quiesce_lock);
                arch_local_irq_disable();
                vmm_gate_violation("mm-quiesce: IPI ACK timeout");
#ifdef OS01_HOST_TEST
                return -ETIMEDOUT;
#else
                for (;;)
                    arch_cpu_halt();
#endif
            }
        }
        __atomic_store_n(&g_quiesce_target_root_pa, 0, __ATOMIC_RELEASE);
    }

    spin_unlock(&mm_quiesce_lock);

    /* Step 6: Final verification that no CPU or non-formal holder remains. */
    if (mm_quiesce_read_local_ttbr0_pa() == root_pa ||
        aarch64_pt_root_is_published(&root_pa)) {
        return -EBUSY;
    }

    /* Step 7: Inner-shareable ASID/VMALL TLB invalidation. */
    aarch64_asid_tlbi(asid);
    return 0;
}
