/* kernel/arch/aarch64/memory/vmm_gate.c — VMM change-entry gate and
 * shootdown foundations (M3 Task 7). See <arch/aarch64/vmm_gate.h> for
 * the public contract.
 *
 * Dependency-light on purpose: only DTB (cpu count), the percpu tail
 * fields (ipi_ready) and a spinlock. The hosttest compiles this file
 * unmodified against mock/vmm_gate_test_runtime.h.
 */

#include <stdint.h>
#include <stdbool.h>
#include <errno.h>

#include <arch/aarch64/vmm_gate.h>
#include <arch/aarch64/dtb.h>       /* dtb_cpu_count */
#include <arch/spinlock.h>
#include <memory/slab.h>            /* P3: aarch64_pt_registry_init kzalloc */
#include <percpu/percpu.h>          /* percpu_data[cpu].ipi_ready,
                                     * percpu_table_capacity() */
#include <sched/boot.h>             /* sched_boot_creation_open */

/* Fatal path. kpanic is not in the aarch64 kernel source whitelist
 * (pmm.c/slab.c convention); violations go through this weak hook —
 * the kernel default spins, the hosttest overrides it to observe. */
__attribute__((weak)) void vmm_gate_violation(const char *reason)
{
    (void)reason;
    for (;;)
        ;
}

/* ── Published-root registry ─────────────────────────────────────── */

/* §3.3.2 early-slot migration: the registry starts as the fixed
 * AARCH64_PT_EARLY_ROOTS inline table (arch_boot_direct_map_init
 * publishes the M1 root into it before DTB parsing / num_cpus
 * publication); aarch64_pt_registry_init(num_cpus) swaps in a
 * heap table of 2 * num_cpus + 8 slots once the heap and num_cpus
 * are up, copying every early root across under the lock. */
struct aarch64_pt_root_slot {
    uint64_t root_pa;
    uint32_t refs;
};

static struct aarch64_pt_root_slot early_published_slots[AARCH64_PT_EARLY_ROOTS];
static struct aarch64_pt_root_slot *published_slots = early_published_slots;
static uint32_t published_roots_cap = AARCH64_PT_EARLY_ROOTS;
static spinlock_T published_roots_lock = { .lock = 1UL };

int aarch64_pt_registry_init(uint32_t ncpus)
{
    if (ncpus == 0)
        return -EINVAL;
    /* new_cap = 2 * ncpus + 8 (65 -> 138); reject a count whose double
     * would wrap. */
    if (ncpus > (UINT32_MAX - 8u) / 2u)
        return -EINVAL;
    uint32_t new_cap = 2u * ncpus + 8u;

    if (new_cap <= __atomic_load_n(&published_roots_cap, __ATOMIC_ACQUIRE))
        return 0;   /* the current table already suffices: reuse it */

    struct aarch64_pt_root_slot *new_table =
        kzalloc((size_t)new_cap * sizeof(*new_table));
    if (!new_table)
        return -ENOMEM;

    /* Copy every early published root and its refcount under the IRQ-safe
     * lock (same slot index), then swap the pointer + capacity. */
    uint64_t irq_flags = spin_lock_irqsave(&published_roots_lock);
    struct aarch64_pt_root_slot *old_table = published_slots;
    uint32_t old_cap = published_roots_cap;
    if (new_cap <= old_cap) {
        spin_unlock_irqrestore(&published_roots_lock, irq_flags);
        kfree(new_table);
        return 0;
    }
    for (uint32_t i = 0; i < old_cap; i++) {
        if (old_table[i].root_pa != 0)
            new_table[i] = old_table[i];
    }
    published_slots = new_table;
    published_roots_cap = new_cap;
    spin_unlock_irqrestore(&published_roots_lock, irq_flags);
    if (old_table != early_published_slots)
        kfree(old_table);
    return 0;
}

uint32_t aarch64_pt_registry_capacity(void)
{
    return __atomic_load_n(&published_roots_cap, __ATOMIC_ACQUIRE);
}

bool aarch64_pt_root_publish(uint64_t root_pa)
{
    if (root_pa == 0)
        return false;

    uint64_t irq_flags = spin_lock_irqsave(&published_roots_lock);
    uint32_t cap = published_roots_cap;
    for (uint32_t i = 0; i < cap; i++) {
        if (published_slots[i].root_pa == root_pa) { /* idempotent */
            if (published_slots[i].refs == 0)
                published_slots[i].refs = 1u;
            spin_unlock_irqrestore(&published_roots_lock, irq_flags);
            return true;
        }
    }
    for (uint32_t i = 0; i < cap; i++) {
        if (published_slots[i].root_pa == 0) {
            published_slots[i].root_pa = root_pa;
            published_slots[i].refs = 1u;
            spin_unlock_irqrestore(&published_roots_lock, irq_flags);
            return true;
        }
    }
    spin_unlock_irqrestore(&published_roots_lock, irq_flags);
    vmm_gate_violation("aarch64_pt_root_publish: registry full");
    return false;
}

void aarch64_pt_root_unpublish_local(uint64_t root_pa)
{
    if (root_pa == 0)
        return;

    uint64_t irq_flags = spin_lock_irqsave(&published_roots_lock);
    uint32_t cap = published_roots_cap;
    for (uint32_t i = 0; i < cap; i++) {
        if (published_slots[i].root_pa == root_pa) {
            published_slots[i].root_pa = 0;
            published_slots[i].refs = 0;
            break;
        }
    }
    spin_unlock_irqrestore(&published_roots_lock, irq_flags);
}

bool aarch64_pt_root_acquire(uint64_t root_pa)
{
    if (root_pa == 0)
        return false;

    uint64_t irq_flags = spin_lock_irqsave(&published_roots_lock);
    uint32_t cap = published_roots_cap;
    for (uint32_t i = 0; i < cap; i++) {
        if (published_slots[i].root_pa == root_pa) {
            if (published_slots[i].refs == UINT32_MAX) {
                spin_unlock_irqrestore(&published_roots_lock, irq_flags);
                vmm_gate_violation("aarch64_pt_root_acquire: refcount overflow");
                return false;
            }
            published_slots[i].refs++;
            spin_unlock_irqrestore(&published_roots_lock, irq_flags);
            return true;
        }
    }
    for (uint32_t i = 0; i < cap; i++) {
        if (published_slots[i].root_pa == 0) {
            published_slots[i].root_pa = root_pa;
            published_slots[i].refs = 1u;
            spin_unlock_irqrestore(&published_roots_lock, irq_flags);
            return true;
        }
    }
    spin_unlock_irqrestore(&published_roots_lock, irq_flags);
    vmm_gate_violation("aarch64_pt_root_acquire: registry full");
    return false;
}

void aarch64_pt_root_release(uint64_t root_pa)
{
    if (root_pa == 0)
        return;

    uint64_t irq_flags = spin_lock_irqsave(&published_roots_lock);
    uint32_t cap = published_roots_cap;
    for (uint32_t i = 0; i < cap; i++) {
        if (published_slots[i].root_pa == root_pa) {
            if (published_slots[i].refs > 1u) {
                published_slots[i].refs--;
            } else {
                published_slots[i].refs = 0;
                published_slots[i].root_pa = 0;
            }
            break;
        }
    }
    spin_unlock_irqrestore(&published_roots_lock, irq_flags);
}

bool aarch64_pt_root_is_published(const uint64_t *root)
{
    if (root == NULL || *root == 0)
        return false;

    uint64_t irq_flags = spin_lock_irqsave(&published_roots_lock);
    uint32_t cap = published_roots_cap;
    for (uint32_t i = 0; i < cap; i++) {
        if (published_slots[i].root_pa == *root) {
            spin_unlock_irqrestore(&published_roots_lock, irq_flags);
            return true;
        }
    }
    spin_unlock_irqrestore(&published_roots_lock, irq_flags);
    return false;
}

unsigned aarch64_pt_published_root_count(void)
{
    unsigned count = 0;

    uint64_t irq_flags = spin_lock_irqsave(&published_roots_lock);
    uint32_t cap = published_roots_cap;
    for (uint32_t i = 0; i < cap; i++) {
        if (published_slots[i].root_pa != 0)
            count++;
    }
    spin_unlock_irqrestore(&published_roots_lock, irq_flags);
    return count;
}

/* ── SMP bring-up gate state ─────────────────────────────────────── */

/* Plain counters + __atomic builtins: the freestanding aarch64 build
 * has no <stdatomic.h> (wchar_t), and the shared percpu_t cannot carry
 * _Atomic-qualified fields for x86_64. */
static uint32_t smp_starting = 0;
static uint32_t ipi_ready_count = 0;

#if AARCH64_EL0_TEST
bool aarch64_vmm_pre_smp(void)
{
    return __atomic_load_n(&smp_starting, __ATOMIC_ACQUIRE) == 0;
}
#endif

void smp_starting_enter(void)
{
    uint32_t prev = __atomic_exchange_n(&smp_starting, 1, __ATOMIC_SEQ_CST);
    if (prev != 0)
        vmm_gate_violation("smp_starting_enter: already entered");
}

void ipi_ready_publish_and_count(uint32_t cpu)
{
    /* Single publication site for BSP and APs alike; one-shot per CPU.
     * percpu_data[cpu].ipi_ready is a plain field (percpu_t is shared
     * with x86_64) — relaxed loads/stores via the atomic builtins give
     * the required ordering without _Atomic-qualifying the shared struct.
     * P3: the admission bound is the allocated per-CPU table capacity
     * (the approved runtime capacity), not a compile-time macro. */
    if (cpu >= percpu_table_capacity() ||
        __atomic_load_n(&percpu_data[cpu].ipi_ready, __ATOMIC_ACQUIRE) != 0) {
        vmm_gate_violation("ipi_ready_publish_and_count: already published");
        return;
    }
    __atomic_store_n(&percpu_data[cpu].ipi_ready, 1, __ATOMIC_RELEASE);
    __atomic_fetch_add(&ipi_ready_count, 1, __ATOMIC_RELEASE);
}

uint32_t ipi_ready_count_get(void)
{
    /* Acquire-load mirrors the release-store in ipi_ready_publish_and_count
     * so a caller that observes count >= expected also observes the
     * percpu_data[cpu].ipi_ready stores that contributed to it. */
    return __atomic_load_n(&ipi_ready_count, __ATOMIC_ACQUIRE);
}

void vmm_gate_check(void)
{
    if (__atomic_load_n(&smp_starting, __ATOMIC_ACQUIRE) == 0)
        return; /* pre-SMP例外: no AP can lag a VMM change yet */

    uint32_t expected = dtb_cpu_count();
    uint32_t ready = __atomic_load_n(&ipi_ready_count, __ATOMIC_ACQUIRE);
    if (ready < expected) {
        vmm_gate_violation("vmm_gate_check: ipi_ready_count < cpu_count");
    }
}

/* ── User-mm runtime gate & CPU placement ──────────────────────── */

/* Ordered per the C2 spec:
 *   1. SMP bring-up started
 *   2. All DTB target IPIs ready
 *   3. Current CPU online / ipi_ready / scheduler_ok (with BSP boot
 *      creation window special case). */
int aarch64_user_mm_runtime_check(void)
{
    if (__atomic_load_n(&smp_starting, __ATOMIC_ACQUIRE) == 0)
        return -EAGAIN;                     /* bring-up not started */

    uint32_t expected = dtb_cpu_count();
    /* The topology must be backed by an allocated per-CPU table: the
     * approved runtime capacity bounds every percpu_data[] index below. */
    if (expected == 0 || expected > percpu_table_capacity())
        return -EOPNOTSUPP;

    if (ipi_ready_count_get() < expected)
        return -EAGAIN;

    uint32_t cpu = cpu_id();
    if (cpu >= percpu_table_capacity() || cpu >= expected)
        return -EOPNOTSUPP;

    if (!__atomic_load_n(&percpu_data[cpu].online, __ATOMIC_ACQUIRE) ||
        !__atomic_load_n(&percpu_data[cpu].ipi_ready, __ATOMIC_ACQUIRE))
        return -EAGAIN;

    if (!__atomic_load_n(&percpu_data[cpu].scheduler_ok, __ATOMIC_ACQUIRE)) {
        if (cpu == 0 && sched_boot_creation_open())
            return 0;
        return -EAGAIN;
    }

    return 0;
}

static uint32_t user_pick_rr_cursor = 1;

int aarch64_user_pick_cpu(cpumask_t *allowed_cpus)
{
    if (!allowed_cpus)
        return -EINVAL;
    cpumask_free(allowed_cpus);

    if (__atomic_load_n(&smp_starting, __ATOMIC_ACQUIRE) == 0)
        return -EAGAIN;

    uint32_t ncpus = dtb_cpu_count();
    if (ncpus == 0 || ncpus > percpu_table_capacity())
        return -EOPNOTSUPP;

    if (ipi_ready_count_get() < ncpus)
        return -EAGAIN;

    if (cpumask_alloc_n(allowed_cpus, ncpus) != 0)
        return -ENOMEM;

    /* BSP boot-5 creation window: only CPU 0 is eligible. */
    if (sched_boot_creation_open() &&
        !__atomic_load_n(&percpu_data[0].scheduler_ok, __ATOMIC_ACQUIRE)) {
        if (!__atomic_load_n(&percpu_data[0].online, __ATOMIC_ACQUIRE) ||
            !__atomic_load_n(&percpu_data[0].ipi_ready, __ATOMIC_ACQUIRE)) {
            cpumask_free(allowed_cpus);
            return -EAGAIN;
        }
        cpumask_set(0, allowed_cpus);
        return 0;
    }

    /* Take a ready snapshot across 0..ncpus-1. */
    for (uint32_t c = 0; c < ncpus; c++) {
        if (__atomic_load_n(&percpu_data[c].online, __ATOMIC_ACQUIRE) &&
            __atomic_load_n(&percpu_data[c].ipi_ready, __ATOMIC_ACQUIRE) &&
            __atomic_load_n(&percpu_data[c].scheduler_ok, __ATOMIC_ACQUIRE)) {
            cpumask_set(c, allowed_cpus);
        }
    }
    if (cpumask_empty(allowed_cpus)) {
        cpumask_free(allowed_cpus);
        return -EAGAIN;
    }

    for (;;) {
        uint32_t cur = __atomic_load_n(&user_pick_rr_cursor, __ATOMIC_RELAXED);
        uint32_t start = cur % ncpus;
        int picked = -1;
        for (uint32_t off = 0; off < ncpus; off++) {
            uint32_t c = (start + off) % ncpus;
            if (cpumask_test(c, allowed_cpus)) {
                picked = (int)c;
                break;
            }
        }
        if (picked < 0) {
            cpumask_free(allowed_cpus);
            return -EAGAIN;
        }

        uint32_t next = ((uint32_t)picked + 1U) % ncpus;
        if (__atomic_compare_exchange_n(&user_pick_rr_cursor, &cur, next, true,
                                        __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
            return picked;
        }
    }
}
