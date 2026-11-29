// kernel/memory/tlb.c — TLB shootdown, serialized generation-ack protocol
// (M2/M3 Task 12, dynamic cpumask Task 3). Shared between x86_64 and aarch64
// (whitelisted in kernel/Makefile for both).

#include <stdint.h>
#include <stdbool.h>
#include <errno.h>

#include <percpu/percpu.h>      /* percpu_data, this_cpu, cpu_id, num_cpus */
#include <lib/cpumask.h>        /* cpumask_t, cpumask_* */
#include <memory/tlb.h>         /* tlb_shootdown_init, tlb_shootdown */
#include <memory/slab.h>        /* kzalloc, kfree */
#include <intr/ipi.h>           /* ipi_broadcast, IPI_VECTOR_TLB */
#include <arch/spinlock.h>      /* spinlock_T, spin_lock, spin_unlock */
#include <arch/mmu.h>           /* arch_flush_tlb_all */
#include <arch/cpu.h>           /* arch_cycle_counter, arch_cpu_pause */

#define TLB_SD_TIMEOUT_CYCLES  1000000000ULL

spinlock_T tlb_sd_lock = { .lock = 1UL };

static cpumask_t tlb_sd_target_mask;
static uint32_t *tlb_sd_target_gen;
static uint32_t tlb_sd_capacity;
static bool tlb_sd_ready;

__attribute__((weak)) void tlb_shootdown_panic(const char *reason)
{
    (void)reason;
    for (;;)
        ;
}

int tlb_shootdown_init(uint32_t ncpus)
{
    if (ncpus == 0U)
        return -EINVAL;
    if (__atomic_load_n(&tlb_sd_ready, __ATOMIC_ACQUIRE) &&
        tlb_sd_capacity >= ncpus)
        return 0;

    cpumask_t m = {0};
    int rc = cpumask_alloc_n(&m, ncpus);
    if (rc != 0)
        return rc;

    uint32_t *gen = (uint32_t *)kzalloc((size_t)ncpus * sizeof(uint32_t));
    if (!gen) {
        cpumask_free(&m);
        return -ENOMEM;
    }

    cpumask_free(&tlb_sd_target_mask);
    kfree(tlb_sd_target_gen);
    tlb_sd_target_mask = m;
    tlb_sd_target_gen = gen;
    tlb_sd_capacity = ncpus;
    __atomic_store_n(&tlb_sd_ready, true, __ATOMIC_RELEASE);
    return 0;
}

static void build_target_mask_excl_self(cpumask_t *out)
{
    uint32_t self = cpu_id();
    cpumask_zero(out);

    for (uint32_t cpu = 0; cpu < num_cpus; cpu++) {
        if (cpu == self ||
            !__atomic_load_n(&percpu_data[cpu].online, __ATOMIC_ACQUIRE))
            continue;
        if (__atomic_load_n(&percpu_data[cpu].ipi_ready,
                            __ATOMIC_ACQUIRE))
            cpumask_set(cpu, out);
    }
}

void tlb_shootdown(void)
{
    spin_lock(&tlb_sd_lock);

    if (!__atomic_load_n(&tlb_sd_ready, __ATOMIC_ACQUIRE)) {
        arch_flush_tlb_all();
        __atomic_fetch_add(&this_cpu()->tlb_ack_gen, 1, __ATOMIC_RELEASE);
        spin_unlock(&tlb_sd_lock);
        return;
    }

    build_target_mask_excl_self(&tlb_sd_target_mask);

    uint32_t cpu;
    for_each_cpu(cpu, &tlb_sd_target_mask) {
        tlb_sd_target_gen[cpu] =
            __atomic_load_n(&percpu_data[cpu].tlb_ack_gen,
                            __ATOMIC_RELAXED) + 1;
    }

    arch_flush_tlb_all();
    __atomic_fetch_add(&this_cpu()->tlb_ack_gen, 1, __ATOMIC_RELEASE);

    if (!cpumask_empty(&tlb_sd_target_mask))
        ipi_broadcast(IPI_VECTOR_TLB, &tlb_sd_target_mask);

    uint64_t start = arch_cycle_counter();
    while (!cpumask_empty(&tlb_sd_target_mask)) {
        for_each_cpu(cpu, &tlb_sd_target_mask) {
            uint32_t g = __atomic_load_n(&percpu_data[cpu].tlb_ack_gen,
                                         __ATOMIC_ACQUIRE);
            if (g == tlb_sd_target_gen[cpu])
                cpumask_clear(cpu, &tlb_sd_target_mask);
        }
        if (cpumask_empty(&tlb_sd_target_mask))
            break;
        if (arch_cycle_counter() - start > TLB_SD_TIMEOUT_CYCLES) {
            spin_unlock(&tlb_sd_lock);
            tlb_shootdown_panic("tlb_shootdown: TIMEOUT (stale targets)");
        }
        arch_cpu_pause();
    }

    spin_unlock(&tlb_sd_lock);
}
