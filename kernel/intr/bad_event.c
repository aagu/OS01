// ─────────────────────────────────────────────────────────
//  kernel/intr/bad_event.c — fatal bad-event backend
//
//  Strong definition of the arch_intr_bad_event() contract
//  (spec §5.2, kernel/include/arch/intr.h).  The common
//  dispatcher (kernel/intr/dispatch.c) reaches this function
//  when the contract is broken: a NULL event, a NULL register
//  frame, or a kind outside {INTR_SYNC, INTR_IRQ}.
//
//  Properties of this path (all mandatory):
//    • It MUST guard against `event == NULL` or `regs == NULL`
//      before dereferencing either pointer.
//    • It MUST NOT access current / per-CPU state, MUST NOT
//      call the ordinary logger, MUST NOT allocate, MUST NOT
//      take a lock.
//    • It masks all interrupts on this core, prints the fixed
//      prefix plus any non-NULL event/regs diagnostics through
//      the lock-free early-print facade, and parks the CPU
//      forever.  It never returns.
//
//  Early-reachable chain: no stack canary (the prologue would
//  need a guard reload this path cannot depend on), so the
//  definition repeats the no_stack_protector attribute.
// ─────────────────────────────────────────────────────────

#include <stdint.h>

#include <arch/cpu.h>        // arch_cpu_halt()
#include <arch/early_print.h>// arch_early_puts(), arch_early_putc()
#include <arch/irq.h>        // arch_local_irq_disable_all()
#include <arch/intr.h>       // arch_intr_bad_event()

/* The fixed diagnostic prefix required by the contract. */
#define BAD_EVENT_PREFIX "[intr-dispatch] FATAL bad-event"

static inline void bad_event_put_hex64(uint64_t val)
{
    static const char hex[] = "0123456789abcdef";
    arch_early_puts("0x");
    for (int shift = 60; shift >= 0; shift -= 4) {
        arch_early_putc(hex[(val >> shift) & 0xfU]);
    }
}

__attribute__((noreturn, no_stack_protector, cold))
void arch_intr_bad_event(const struct intr_event *event, pt_regs_t *regs)
{
    /* 1. Mask all interrupts on this core (cli on x86_64, full DAIF on aarch64). */
    arch_local_irq_disable_all();

    /* 2. Fixed prefix + non-NULL event/regs diagnostics through the
     *    lock-free early-print facade (no logger, no lock, no allocation). */
    arch_early_puts(BAD_EVENT_PREFIX);

    if (event != (const struct intr_event *)0) {
        arch_early_puts(" kind=");
        bad_event_put_hex64((uint64_t)event->kind);
        arch_early_puts(" origin=");
        bad_event_put_hex64((uint64_t)event->origin);
        arch_early_puts(" reason=");
        bad_event_put_hex64((uint64_t)event->reason);
        arch_early_puts(" vec=");
        bad_event_put_hex64(event->native_vector);
        arch_early_puts(" status=");
        bad_event_put_hex64(event->native_status);
        arch_early_puts(" addr=");
        bad_event_put_hex64(event->native_address);
        if (event->fault_addr_valid) {
            arch_early_puts(" fault=");
            bad_event_put_hex64(event->fault_addr);
        }
    } else {
        arch_early_puts(" event=NULL");
    }

    if (regs != (pt_regs_t *)0) {
        arch_early_puts(" pc=");
        bad_event_put_hex64(arch_regs_pc(regs));
        arch_early_puts(" sp=");
        bad_event_put_hex64(arch_regs_sp(regs));
    } else {
        arch_early_puts(" regs=NULL");
    }

    arch_early_putc('\n');

    /* 3. Park the core forever.  Never returns. */
    for (;;) {
        arch_cpu_halt();
    }
}
