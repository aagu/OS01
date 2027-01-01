#include <percpu/percpu.h>
#include <arch/cpu.h>
#include <sched/preempt.h>
#if !defined(OS01_HOST_TEST) && !__STDC_HOSTED__
#include <arch/irq.h>
#include <core/assert.h>
#endif
#include <memory/slab.h>
#include <errno.h>
#include <stddef.h>
#include <string.h>

static percpu_t bsp_boot_percpu;
percpu_t *percpu_data = &bsp_boot_percpu;
static uint32_t percpu_capacity = 1u;
uint32_t num_cpus;

#if !defined(OS01_HOST_TEST) && !__STDC_HOSTED__
static bool percpu_base_ready;

uint32_t preempt_count(void)
{
    if (!__atomic_load_n(&percpu_base_ready, __ATOMIC_ACQUIRE))
        return 0;
    return __atomic_load_n(&this_cpu()->preempt_count, __ATOMIC_RELAXED);
}

void preempt_disable(void)
{
    if (!__atomic_load_n(&percpu_base_ready, __ATOMIC_ACQUIRE))
        return;
    /* Pin the CPU across lookup and increment. An IRQ before the first
     * increment could otherwise move us to another run queue. */
    arch_irq_state_t flags = arch_local_irq_save();
    percpu_t *cpu = this_cpu();
    cpu->preempt_count++;
    arch_local_irq_restore(flags);
}

void preempt_enable(void)
{
    if (!__atomic_load_n(&percpu_base_ready, __ATOMIC_ACQUIRE))
        return;
    arch_irq_state_t flags = arch_local_irq_save();
    percpu_t *cpu = this_cpu();
    ASSERT(cpu->preempt_count != 0);
    cpu->preempt_count--;
    arch_local_irq_restore(flags);
}

uint32_t irq_depth(void)
{
    if (!__atomic_load_n(&percpu_base_ready, __ATOMIC_ACQUIRE))
        return 0;
    return (uint32_t)__atomic_load_n(&this_cpu()->irq_depth, __ATOMIC_RELAXED);
}

void irq_enter(void)
{
    if (!__atomic_load_n(&percpu_base_ready, __ATOMIC_ACQUIRE))
        return;
    percpu_t *cpu = this_cpu();
    cpu->irq_depth++;
}

void irq_exit(void)
{
    if (!__atomic_load_n(&percpu_base_ready, __ATOMIC_ACQUIRE))
        return;
    percpu_t *cpu = this_cpu();
    ASSERT(cpu->irq_depth != 0);
    cpu->irq_depth--;
}

uint32_t softirq_depth(void)
{
    if (!__atomic_load_n(&percpu_base_ready, __ATOMIC_ACQUIRE))
        return 0;
    return (uint32_t)__atomic_load_n(&this_cpu()->softirq_depth, __ATOMIC_RELAXED);
}

void softirq_enter(void)
{
    if (!__atomic_load_n(&percpu_base_ready, __ATOMIC_ACQUIRE))
        return;
    arch_irq_state_t flags = arch_local_irq_save();
    percpu_t *cpu = this_cpu();
    cpu->softirq_depth++;
    arch_local_irq_restore(flags);
}

void softirq_exit(void)
{
    if (!__atomic_load_n(&percpu_base_ready, __ATOMIC_ACQUIRE))
        return;
    arch_irq_state_t flags = arch_local_irq_save();
    percpu_t *cpu = this_cpu();
    ASSERT(cpu->softirq_depth != 0);
    cpu->softirq_depth--;
    arch_local_irq_restore(flags);
}
#endif

uint32_t percpu_table_capacity(void)
{
    return __atomic_load_n(&percpu_capacity, __ATOMIC_ACQUIRE);
}

#if defined(__clang__) || defined(__GNUC__)
__attribute__((no_sanitize("kernel-address")))
#endif
void percpu_init_bsp_early(void)
{
    bsp_boot_percpu.cpu_id = 0u;
    bsp_boot_percpu.self = (uint64_t)(uintptr_t)&bsp_boot_percpu;
    bsp_boot_percpu.cpu_capacity = 1024u;
    bsp_boot_percpu.cpu_arch_id = 0u;
    __atomic_store_n(&percpu_data, &bsp_boot_percpu, __ATOMIC_RELEASE);
    __atomic_store_n(&percpu_capacity, 1u, __ATOMIC_RELEASE);
    arch_set_percpu_base(&bsp_boot_percpu);
#if !defined(OS01_HOST_TEST) && !__STDC_HOSTED__
    __atomic_store_n(&percpu_base_ready, true, __ATOMIC_RELEASE);
#endif
}

int percpu_alloc_table(uint32_t discovered_cpus)
{
    if (discovered_cpus == 0u)
        return -EINVAL;

    percpu_t *table = kzalloc((size_t)discovered_cpus * sizeof(percpu_t));
    if (!table)
        return -ENOMEM;

    for (uint32_t i = 0u; i < discovered_cpus; i++) {
        table[i].cpu_id = i;
        table[i].self = (uint64_t)(uintptr_t)&table[i];
        table[i].cpu_capacity = 1024u;
        table[i].cpu_arch_id = 0u;
        rbtree_init(&table[i].run_queue);
        spin_init(&table[i].rq_lock);
    }

    uint32_t early_ack_gen = __atomic_load_n(&bsp_boot_percpu.tlb_ack_gen,
                                             __ATOMIC_ACQUIRE);
    __atomic_store_n(&table[0].tlb_ack_gen, early_ack_gen, __ATOMIC_RELEASE);

    /* Publication order matters: percpu_data is released FIRST, the
     * capacity second.  percpu_table_capacity() acquire-loads the
     * capacity, so any reader that observes capacity == N is also
     * guaranteed to see the full table that backs slots 0..N-1; a
     * reader that races ahead sees the old (early-slot) pointer with
     * the old capacity, never a new capacity over an old table. */
    __atomic_store_n(&percpu_data, table, __ATOMIC_RELEASE);
    __atomic_store_n(&percpu_capacity, discovered_cpus, __ATOMIC_RELEASE);
    percpu_install_gs(0u);
    return 0;
}

void percpu_install_gs(uint32_t cpu)
{
    arch_set_percpu_base(&percpu_data[cpu]);
}

/* M3 (Task 7): the ipi_ready/tlb_ack_gen tail is excluded from the wipe —
 * ipi_ready has one-shot publication semantics (ipi_ready_publish_and_count)
 * and a re-init must not clobber a published flag. Callers set these fields
 * explicitly. The tail position is pinned by _Static_asserts in percpu.h. */
_Static_assert(offsetof(percpu_t, ipi_ready) == sizeof(percpu_t) - 8,
               "memset-skip tail drifted; fix the wipe size below");

void percpu_init(uint32_t cpu, uint32_t apic_id)
{
    /* BOOT-1 construction contract: this function only PREPARES data.
     * It must be called once per CPU, before that CPU (or any other)
     * publishes runtime state — the wipe below must never clobber a
     * published online.  After it returns, online == 0 and
     * scheduler_ok == 0; the CPU's own boot path (x86 AP ap_entry /
     * BSP x86_64_boot_percpu, aarch64 arch_boot_percpu / AP
     * secondary_idle) release-publishes online at the arch-defined
     * readiness point.  A constructed CPU is NOT a running CPU.
     *
     * (The old M3.5 behaviour of publishing online here made every
     * constructed CPU look running — on x86 the BSP constructed all
     * MADT CPUs before the first SIPI, so the boot-wait and every
     * shootdown/scheduler consumer saw phantom online CPUs.  The
     * aarch64 AP now publishes runtime online itself in secondary_idle
     * before its boot ACK, preserving the M3.5 shootdown fix.)
     *
     * P3: the sched_balance candidate buffer is preallocated by
     * sched_balance_init() at BSP boot time, but aarch64 APs run this
     * construction AFTER that — the wipe must preserve the buffer. */
    struct sched_balance_cand *balance_cands = percpu_data[cpu].balance_cands;
    memset(&percpu_data[cpu], 0, sizeof(percpu_t) - 8);
    percpu_data[cpu].balance_cands = balance_cands;
    percpu_data[cpu].cpu_id  = cpu;
    percpu_data[cpu].arch_processor_id = apic_id;
    percpu_data[cpu].cpu_capacity = 1024u;
    percpu_data[cpu].cpu_arch_id = 0u;
    // Store self-pointer as the first qword so GS:0 yields &percpu_data[cpu]
    percpu_data[cpu].self = (uint64_t)&percpu_data[cpu];
    rbtree_init(&percpu_data[cpu].run_queue);
    percpu_data[cpu].min_vruntime = 0;
    spin_init(&percpu_data[cpu].rq_lock);
}
