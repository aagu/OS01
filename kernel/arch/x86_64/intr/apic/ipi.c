#include <intr/ipi.h>
#ifdef OS01_SELFTEST
#include <selftest/x86_intr.h>
#endif
#include <arch/x86_64/apic.h>
#include <percpu/percpu.h>
#include <core/debug.h>
#include <memory/vmm.h>
#include <arch/irq.h>
#include <arch/cpu.h>
#include <arch/x86_64/gate.h>
#include <arch/x86_64/vmm.h>
#include <trace/event.h>

// ── File-scope: generate assembly stubs ──────────────────
// MUST be outside any function so the stub code is not
// executed as part of normal control flow.

DEFINE_INTR_STUB(tlb,     0x40);
DEFINE_INTR_STUB(resched, 0x41);

// ── C handlers ───────────────────────────────────────────
// Called from generic_intr_dispatch via the stubs above.

static void ipi_tlb_handler(uint64_t nr __attribute__((unused)),
                            uint64_t param __attribute__((unused)),
                            pt_regs_t *regs __attribute__((unused)))
{
    percpu_t *cpu = this_cpu();
    /* M3 Task 12: the legacy shootdown flag protocol was replaced by
     * the serialized generation protocol (kernel/memory/tlb.c): the
     * handler unconditionally invalidates and bumps this CPU's
     * generation counter (release) so the initiator's equality wait on
     * tlb_ack_gen observes completion.  lapic_eoi() stays here —
     * x86_handle_registered_irq (kernel/arch/x86_64/intr/vector_dispatch.c)
     * invokes the handler
     * only and never EOIs itself. */
    flush_tlb();
#ifdef OS01_SELFTEST
    selftest_x86_intr_tlb(cpu_id());
#endif
    __sync_synchronize();
    /* Traced generation = this fetch_add's old value + 1 (u32 wrap); the
     * counter is never read a second time to derive it. */
    uint32_t ack_gen = __atomic_fetch_add(&cpu->tlb_ack_gen, 1, __ATOMIC_RELEASE);
    event_trace_emit(EVENT_TLB_IPI, (uint32_t)(ack_gen + 1u), 0);
    (void)ack_gen; /* unused when event tracing is compiled out */
    lapic_eoi();
}

static void ipi_resched_handler(uint64_t nr __attribute__((unused)),
                                uint64_t param __attribute__((unused)),
                                pt_regs_t *regs __attribute__((unused)))
{
    __atomic_store_n(&this_cpu()->need_resched, 1, __ATOMIC_RELEASE);
#ifdef OS01_SELFTEST
    selftest_x86_intr_resched(cpu_id());
#endif
    lapic_eoi();
}

// ── Initialisation ───────────────────────────────────────

void ipi_init(void)
{
    REGISTER_INTR_HANDLER(tlb,     0x40, ipi_tlb_handler);
    REGISTER_INTR_HANDLER(resched, 0x41, ipi_resched_handler);
    debug_ipi("IPI: vectors TLB=%#x RESCHED=%#x registered\n",
                  (unsigned)IPI_VECTOR_TLB, (unsigned)IPI_VECTOR_RESCHED);
}

// ── Send IPI ──────────────────────────────────────────────

void ipi_send(uint32_t dest_apic_id, uint8_t vector)
{
    uint32_t timeout = 10000;
    while (lapic_read(LAPIC_ICR_LOW) & ICR_STATUS_PENDING) {
        if (--timeout == 0) {
            debug_ipi("IPI: ICR stuck pending\n");
            break;
        }
        arch_cpu_pause();
    }

    uint32_t high = dest_apic_id << 24;
    lapic_write(LAPIC_ICR_HIGH, high);
    lapic_write(LAPIC_ICR_LOW, (uint32_t)vector | ICR_DEST_PHYSICAL);
}

void ipi_broadcast(uint32_t vector, const cpumask_t *target_mask)
{
    if (!target_mask || !target_mask->bits)
        return;
    uint32_t i;
    for_each_cpu(i, target_mask) {
        /* BOOT-1: acquire — a target's readiness publication must be
         * visible before the IPI aims at it.  ipi_broadcast stays a
         * vector-generic transport: ipi_ready gating is the callers'
         * protocol responsibility (TLB shootdown builds its mask in
         * memory/tlb.c), not a blanket check here. */
        if (!__atomic_load_n(&percpu_data[i].online, __ATOMIC_ACQUIRE))
            continue;
        ipi_send(percpu_data[i].arch_processor_id, (uint8_t)vector);
    }
}
