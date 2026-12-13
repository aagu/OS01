// ─────────────────────────────────────────────────────────
//  intr/arch_irq_hooks.c — optional weak defaults for
//  arch-neutral IRQ translation and route-preparation hooks
//
//  Contract split (ABS-D2):
//    • Mandatory strong link-time contracts (NO weak stubs):
//        - arch_irq_select_controller()
//        - arch_irq_dispatch()
//      Omitting either backend must fail at link time with an
//      undefined symbol error rather than silently dropping IRQs
//      or halting at runtime.
//
//    • Optional weak defaults (defined below):
//        - arch_irq_gsi_to_vector()  — identity (GIC / linear)
//        - arch_irq_vector_to_gsi()  — identity
//        - arch_irq_isa_to_gsi()     — identity
//        - arch_irq_route_prepare()  — validates ptr + identity
//
//  x86_64 strong overrides live in kernel/arch/x86_64/intr/irq_hooks.c
//  and kernel/arch/x86_64/intr/irq_entry.c.
// ─────────────────────────────────────────────────────────
#include <arch/irq.h>
#include <errno.h>

__attribute__((weak))
uint64_t arch_irq_gsi_to_vector(uint32_t gsi)
{
    return (uint64_t)gsi;
}

__attribute__((weak))
uint32_t arch_irq_vector_to_gsi(uint64_t vector)
{
    return (uint32_t)vector;
}

__attribute__((weak))
uint32_t arch_irq_isa_to_gsi(uint8_t source)
{
    return (uint32_t)source;
}

__attribute__((weak))
int arch_irq_route_prepare(uint32_t gsi, uint64_t *vector)
{
    if (!vector)
        return -EINVAL;
    *vector = arch_irq_gsi_to_vector(gsi);
    return 0;
}

__attribute__((weak))
int arch_irq_register_gsi(uint32_t gsi, arch_gsi_handler_fn handler,
                          void *ctx, const char *name)
{
    (void)gsi;
    (void)handler;
    (void)ctx;
    (void)name;
    return -ENOTSUP;
}

__attribute__((weak))
int arch_irq_unregister_gsi(uint32_t gsi)
{
    (void)gsi;
    return -ENOTSUP;
}
