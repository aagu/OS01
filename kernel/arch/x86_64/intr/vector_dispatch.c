// ─────────────────────────────────────────────────────────
//  arch/x86_64/intr/vector_dispatch.c — x86_64 256-vector
//  handler table and direct registered-IRQ dispatcher
//
//  Owns the x86 IDT 256-vector handler/param tables and
//  dispatches registered vectors (e.g. IPIs) directly from
//  arch_intr_handle_irq() without an extra pass-through shell.
// ─────────────────────────────────────────────────────────
#include <arch/irq.h>
#include <arch/x86_64/intr_dispatch.h>

arch_intr_handler_fn intr_handler_table[256];
void *               intr_handler_param[256];

// ── Direct registered-vector dispatch ────────────────────
// Called from arch_intr_handle_irq() for vectors registered
// directly in intr_handler_table[] (such as TLB / resched IPIs).
// Does NOT send EOI — the registered handler owns its own EOI.
__attribute__((no_stack_protector))
void x86_handle_registered_irq(pt_regs_t *regs, uint64_t vector)
{
    if (vector < 256 && intr_handler_table[vector]) {
        intr_handler_table[vector](vector,
                                   (uint64_t)intr_handler_param[vector],
                                   regs);
    }
}
