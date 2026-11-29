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
#include <percpu/percpu.h>          /* percpu_data[cpu].ipi_ready */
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

static uint64_t published_roots[AARCH64_PT_MAX_PUBLISHED_ROOTS];
static spinlock_T published_roots_lock = { .lock = 1UL };

bool aarch64_pt_root_publish(uint64_t root_pa)
{
    if (root_pa == 0)
        return false;

    spin_lock(&published_roots_lock);
    for (unsigned i = 0; i < AARCH64_PT_MAX_PUBLISHED_ROOTS; i++) {
        if (published_roots[i] == root_pa) {         /* idempotent */
            spin_unlock(&published_roots_lock);
            return true;
        }
    }
    for (unsigned i = 0; i < AARCH64_PT_MAX_PUBLISHED_ROOTS; i++) {
        if (published_roots[i] == 0) {
            published_roots[i] = root_pa;
            spin_unlock(&published_roots_lock);
            return true;
        }
    }
    spin_unlock(&published_roots_lock);
    vmm_gate_violation("aarch64_pt_root_publish: registry full");
    return false;
}

void aarch64_pt_root_unpublish_local(uint64_t root_pa)
{
    spin_lock(&published_roots_lock);
    for (unsigned i = 0; i < AARCH64_PT_MAX_PUBLISHED_ROOTS; i++) {
        if (published_roots[i] == root_pa) {
            published_roots[i] = 0;
            break;
        }
    }
    spin_unlock(&published_roots_lock);
}

bool aarch64_pt_root_is_published(const uint64_t *root)
{
    if (root == NULL || *root == 0)
        return false;

    spin_lock(&published_roots_lock);
    for (unsigned i = 0; i < AARCH64_PT_MAX_PUBLISHED_ROOTS; i++) {
        if (published_roots[i] == *root) {
            spin_unlock(&published_roots_lock);
            return true;
        }
    }
    spin_unlock(&published_roots_lock);
    return false;
}

unsigned aarch64_pt_published_root_count(void)
{
    unsigned count = 0;

    spin_lock(&published_roots_lock);
    for (unsigned i = 0; i < AARCH64_PT_MAX_PUBLISHED_ROOTS; i++) {
        if (published_roots[i])
            count++;
    }
    spin_unlock(&published_roots_lock);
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
     * the required ordering without _Atomic-qualifying the shared struct. */
    if (cpu >= NR_CPUS ||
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
    if (expected == 0 || expected > NR_CPUS)
        return -EOPNOTSUPP;

    if (ipi_ready_count_get() < expected)
        return -EAGAIN;

    uint32_t cpu = cpu_id();
    if (cpu >= NR_CPUS || cpu >= expected)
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
    if (ncpus == 0 || ncpus > NR_CPUS)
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
