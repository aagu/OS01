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
#include <memory/pmm.h>             /* pmm_4k_meta_ptr */
#include <memory/slab.h>            /* P3: aarch64_pt_registry_init kzalloc */
#include <percpu/percpu.h>          /* percpu_data[cpu].ipi_ready,
                                     * percpu_table_capacity() */
#include <sched/boot.h>             /* sched_boot_creation_open */
#include <sched/capacity.h>

/* Fatal path. kpanic is not in the aarch64 kernel source whitelist
 * (pmm.c/slab.c convention); violations go through this weak hook —
 * the kernel default spins, the hosttest overrides it to observe. */
__attribute__((weak)) void vmm_gate_violation(const char *reason)
{
    (void)reason;
    for (;;)
        ;
}

#ifdef OS01_HOST_TEST
/* Default hosttest stub: returns NULL so existing hosttests that do not
 * link pmm_production.o exercise the static/dynamic fallback registry.
 * Tests that link pmm_production.o or supply a strong override test the
 * O(1) pool-backed page_meta fast path. */
__attribute__((weak)) uint32_t *pmm_4k_meta_ptr(uint64_t phys)
{
    (void)phys;
    return NULL;
}
#endif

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
static spinlock_T published_roots_lock = SPINLOCK_INIT;
/* Count of pool-backed roots with (page_meta & A64_ROOT_REF_MASK) > 0.
 * Updated lock-free after each 0<->1 transition on page_meta, so it is
 * eventually consistent under concurrency and exact at quiescent points. */
static uint32_t published_pool_root_count = 0;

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

    uint32_t *meta = pmm_4k_meta_ptr(root_pa);
    if (meta) {
        uint32_t cur = __atomic_load_n(meta, __ATOMIC_ACQUIRE);
        for (;;) {
            if ((cur & A64_ROOT_REF_MASK) != 0u)
                return true; /* idempotent */
            uint32_t next = (cur & A64_ROOT_OWNED) | 1u;
            if (__atomic_compare_exchange_n(meta, &cur, next, false,
                                            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                __atomic_fetch_add(&published_pool_root_count, 1u, __ATOMIC_ACQ_REL);
                return true;
            }
        }
    }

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

    uint32_t *meta = pmm_4k_meta_ptr(root_pa);
    if (meta) {
        uint32_t cur = __atomic_load_n(meta, __ATOMIC_ACQUIRE);
        for (;;) {
            if ((cur & A64_ROOT_REF_MASK) == 0u)
                return;
            uint32_t next = cur & A64_ROOT_OWNED;
            if (__atomic_compare_exchange_n(meta, &cur, next, false,
                                            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                __atomic_fetch_sub(&published_pool_root_count, 1u, __ATOMIC_ACQ_REL);
                return;
            }
        }
    }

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

    uint32_t *meta = pmm_4k_meta_ptr(root_pa);
    if (meta) {
        uint32_t cur = __atomic_load_n(meta, __ATOMIC_ACQUIRE);
        for (;;) {
            uint32_t refs = cur & A64_ROOT_REF_MASK;
            if (refs == A64_ROOT_REF_MASK) {
                vmm_gate_violation("aarch64_pt_root_acquire: refcount overflow");
                return false;
            }
            uint32_t next = (cur & A64_ROOT_OWNED) | (refs + 1u);
            if (__atomic_compare_exchange_n(meta, &cur, next, false,
                                            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                if (refs == 0u)
                    __atomic_fetch_add(&published_pool_root_count, 1u, __ATOMIC_ACQ_REL);
                return true;
            }
        }
    }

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

    uint32_t *meta = pmm_4k_meta_ptr(root_pa);
    if (meta) {
        uint32_t cur = __atomic_load_n(meta, __ATOMIC_ACQUIRE);
        for (;;) {
            uint32_t refs = cur & A64_ROOT_REF_MASK;
            if (refs == 0u)
                return;
            uint32_t next = (cur & A64_ROOT_OWNED) | (refs - 1u);
            if (__atomic_compare_exchange_n(meta, &cur, next, false,
                                            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                if (refs == 1u)
                    __atomic_fetch_sub(&published_pool_root_count, 1u, __ATOMIC_ACQ_REL);
                return;
            }
        }
    }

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

    uint32_t *meta = pmm_4k_meta_ptr(*root);
    if (meta)
        return (__atomic_load_n(meta, __ATOMIC_ACQUIRE) & A64_ROOT_REF_MASK) != 0u;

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
    unsigned count = __atomic_load_n(&published_pool_root_count, __ATOMIC_ACQUIRE);

    uint64_t irq_flags = spin_lock_irqsave(&published_roots_lock);
    uint32_t cap = published_roots_cap;
    for (uint32_t i = 0; i < cap; i++) {
        if (published_slots[i].root_pa != 0)
            count++;
    }
    spin_unlock_irqrestore(&published_roots_lock, irq_flags);
    return count;
}

bool aarch64_pt_root_mark_owned(uint64_t root_pa)
{
    if (root_pa == 0)
        return false;
    uint32_t *meta = pmm_4k_meta_ptr(root_pa);
    if (!meta)
        return false;
    __atomic_fetch_or(meta, A64_ROOT_OWNED, __ATOMIC_RELEASE);
    return true;
}

bool aarch64_pt_root_is_owned(uint64_t root_pa)
{
    if (root_pa == 0)
        return false;
    uint32_t *meta = pmm_4k_meta_ptr(root_pa);
    if (!meta)
        return false;
    return (__atomic_load_n(meta, __ATOMIC_ACQUIRE) & A64_ROOT_OWNED) != 0u;
}

int aarch64_pt_root_try_begin_destroy(uint64_t root_pa)
{
    if (root_pa == 0)
        return -EINVAL;
    uint32_t *meta = pmm_4k_meta_ptr(root_pa);
    if (!meta)
        return -EINVAL;
    uint32_t expected = A64_ROOT_OWNED;
    if (!__atomic_compare_exchange_n(meta, &expected, 0u, false,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        if ((expected & A64_ROOT_OWNED) == 0u)
            return -EINVAL;
        return -EBUSY;
    }
    return 0;
}

void aarch64_pt_root_abort_destroy(uint64_t root_pa)
{
    uint32_t *meta = pmm_4k_meta_ptr(root_pa);
    if (meta)
        __atomic_fetch_or(meta, A64_ROOT_OWNED, __ATOMIC_RELEASE);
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

    unsigned picked = sched_pick_cpu_for_mask(ncpus, allowed_cpus, false,
                                              true, 0u, &user_pick_rr_cursor);
    if (picked >= ncpus) {
        cpumask_free(allowed_cpus);
        return -EAGAIN;
    }
    return (int)picked;
}
