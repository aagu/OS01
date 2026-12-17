/* kernel/arch/aarch64/intr/ipi.c — IPI broadcast via GICv2/GICv3 SGIs (M3 Task 7).
 *
 * Maps the arch-neutral logical IPI vectors (<intr/ipi.h>: IPI_VECTOR_TLB
 * = 0x40 …) onto GIC SGI INTIDs and translates a logical-CPU bitmask
 * into the GICD_SGIR 8-bit TargetListFilter byte (GICv2) or full-MPIDR
 * ICC_SGI1R_EL1 writes (GICv3).
 *
 * Dependency-light by design (like gic_driver.c): no UART logging, no
 * arch inline asm — so the hosttest compiles this file unmodified against
 * mock MMIO. gic_dev_current() lives in gic.c (which pulls DTB/boot-log
 * dependencies the host cannot build); hosttests supply their own.
 */

#include <stdint.h>

#include <intr/ipi.h>            /* IPI_VECTOR_TLB = 0x40 (shared with x86) */
#include <arch/aarch64/ipi.h>    /* public surface of this file */
#include <arch/aarch64/gic.h>    /* gic_send_sgi, gic_dev_current, FILTER_LIST */
#include <arch/aarch64/dtb.h>    /* dtb_cpu_count() */

/* Fatal path. kpanic is not in the aarch64 kernel source whitelist
 * (pmm.c/slab.c convention), so the halt is behind this hook: the weak
 * default just spins; the hosttest overrides it to observe the call. */
__attribute__((weak)) void ipi_panic_unsupported_vector(uint32_t vector)
{
    (void)vector;
    for (;;)
        ;
}

/* Logical vector → SGI INTID map (M3: TLB shootdown → 3; P2 Task 1:
 * resched → 4, spec §5.1; further vectors get entries here as their
 * consumers land). */
#define AARCH64_IPI_SGI_TLB     3u
#define AARCH64_IPI_SGI_RESCHED    4u
#define AARCH64_IPI_SGI_MM_QUIESCE 5u

#ifdef __aarch64__
#include <percpu/percpu.h>
#ifdef OS01_SELFTEST
#include <selftest/aarch64_scheduler.h>  /* selftest_aarch64_resched_hit */
#endif
#endif

static uint8_t gic_target_bit[AARCH64_GICV2_MAX_CPUS];
static uint8_t gic_target_claimed_mask;
static uint8_t gic_target_committed[AARCH64_GICV2_MAX_CPUS];

__attribute__((weak)) void ipi_fatal_itargets(uint32_t cpu_id, uint8_t byte)
{
    (void)cpu_id; (void)byte;
    for (;;)
        ;
}

__attribute__((weak)) void ipi_warn_mask_bit_out_of_range(uint64_t mask)
{
    (void)mask;
}

void gic_target_bit_init(uint32_t cpu_id)
{
    const struct gic_dev *dev = gic_dev_current();
    if (dev && dev->is_v3) {
        return;
    }
    if (cpu_id >= AARCH64_GICV2_MAX_CPUS) {
        ipi_fatal_itargets(cpu_id, 0);
        return; /* unreachable: hook does not return */
    }
    if (__atomic_exchange_n(&gic_target_committed[cpu_id], 1u, __ATOMIC_ACQ_REL) != 0u) {
        ipi_fatal_itargets(cpu_id, gic_target_bit[cpu_id]);
        return;
    }
    uint8_t mask = gic_cpu_target_mask(dev, dtb_cpu_count() == 1u);
    if (mask == 0u) {
        ipi_fatal_itargets(cpu_id, 0);
        return; /* unreachable: hook does not return */
    }
    uint8_t prev = __atomic_fetch_or(&gic_target_claimed_mask, mask, __ATOMIC_ACQ_REL);
    if ((prev & mask) != 0u) {
        ipi_fatal_itargets(cpu_id, mask);
        return; /* unreachable: hook does not return */
    }
    __atomic_store_n(&gic_target_bit[cpu_id], mask, __ATOMIC_RELEASE);
}

void gic_target_bit_inject(uint32_t cpu, uint8_t byte)
{
    if (cpu < AARCH64_GICV2_MAX_CPUS)
        gic_target_bit[cpu] = byte;
}

uint8_t gic_target_bit_get(uint32_t cpu)
{
    return cpu < AARCH64_GICV2_MAX_CPUS ? gic_target_bit[cpu] : 0;
}

static uint32_t ipi_vector_to_sgi(uint32_t vector)
{
    switch (vector) {
    case IPI_VECTOR_TLB:     return AARCH64_IPI_SGI_TLB;
    case IPI_VECTOR_RESCHED:            return AARCH64_IPI_SGI_RESCHED;
    case AARCH64_IPI_VECTOR_MM_QUIESCE: return AARCH64_IPI_SGI_MM_QUIESCE;
    default:
        ipi_panic_unsupported_vector(vector);
        return 0; /* unreachable (hook does not return) */
    }
}

static uint8_t logical_to_gic_targets(const cpumask_t *mask)
{
    if (!mask || !mask->bits)
        return 0;
    uint8_t out = 0;
    uint64_t out_of_range = mask->bits[0] & ~((UINT64_C(1) << AARCH64_GICV2_MAX_CPUS) - 1);
    if (out_of_range)
        ipi_warn_mask_bit_out_of_range(out_of_range);
    for (uint32_t cpu = 0; cpu < AARCH64_GICV2_MAX_CPUS; cpu++) {
        if (mask->bits[0] & (UINT64_C(1) << cpu))
            out |= gic_target_bit[cpu];
    }
    return out;
}

void ipi_broadcast(uint32_t vector, const cpumask_t *target_mask)
{
    uint32_t sgi = ipi_vector_to_sgi(vector);
    struct gic_dev *dev = gic_dev_current();
    if (dev && dev->is_v3) {
        gic_send_sgi_mask(dev, sgi, target_mask, GICD_SGIR_FILTER_LIST);
        return;
    }
    uint8_t targets = logical_to_gic_targets(target_mask);
    if (targets == 0)
        return; /* empty/unmapped mask: nothing to send */
    gic_send_sgi(dev, sgi, targets, GICD_SGIR_FILTER_LIST);
}

void ipi_send_logical(uint32_t vector, uint32_t cpu)
{
    uint32_t sgi = ipi_vector_to_sgi(vector);
    struct gic_dev *dev = gic_dev_current();
    if (dev && dev->is_v3) {
        if (cpu < num_cpus) {
            gic_send_sgi_cpu(dev, sgi, cpu);
        } else {
            ipi_warn_mask_bit_out_of_range(
                UINT64_C(1) << (cpu < 64u ? cpu : 63u));
        }
        return;
    }
    if (cpu >= AARCH64_GICV2_MAX_CPUS) {
        ipi_warn_mask_bit_out_of_range(UINT64_C(1) << (cpu < 64u ? cpu : 63u));
        return;
    }
    uint8_t targets = gic_target_bit[cpu];
    if (targets == 0)
        return;
    gic_send_sgi(dev, sgi, targets, GICD_SGIR_FILTER_LIST);
}

/* ── P2 Task 1: resched SGI4 (spec §5.1) ─────────────────────────── */

#if defined(__aarch64__)
static uint64_t *aarch64_resched_need_slot(void)
{
    return &this_cpu()->need_resched;
}
#else
__attribute__((weak)) uint64_t *aarch64_resched_need_slot(void)
{
    return 0;
}
#endif

void aarch64_resched_sgi_handler(uint32_t intid, uint64_t param,
                                 struct pt_regs *regs)
{
    (void)intid;
    (void)param;
    (void)regs;
    __atomic_store_n(aarch64_resched_need_slot(), 1, __ATOMIC_RELEASE);
#if defined(__aarch64__) && defined(OS01_SELFTEST)
    selftest_aarch64_resched_hit(cpu_id());
#endif
}
