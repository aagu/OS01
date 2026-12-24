#ifndef _KERNEL_INTERRUPT_H
#define _KERNEL_INTERRUPT_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <arch/irq.h>

// ── IRQ trigger mode flags (passed to register_irq) ──────────
#define IRQF_TRIGGER_NONE    0x00   // Let system decide
#define IRQF_TRIGGER_EDGE    0x01   // Edge-triggered
#define IRQF_TRIGGER_LEVEL   0x02   // Level-triggered
#define IRQF_NO_AUTOEN       0x04   // BOOT-2: install masked; owner unmasks
                                    // explicitly (never enable-then-disable)
#define IRQF_SHARED          0x80   // Shared IRQ line (level-triggered chain)

// ── Max GSI we handle (static fallback & legacy compatibility) ─
#define MAX_GSI              64

typedef void (*irq_handler_fn)(uint64_t nr, uint64_t parameter, pt_regs_t *regs);

typedef struct hw_int_type
{
    void (*enable)(uint64_t irq);
    void (*disable)(uint64_t irq);

    uint64_t (*install)(uint64_t irq, void* arg);
    void (*uninstall)(uint64_t irq);

    void (*ack)(uint64_t irq);
} hw_int_controller_t;

typedef struct irq_action
{
    irq_handler_fn     handler;
    uint64_t           parameter;
    uint32_t           flags;
    char               name[32];
    struct irq_action *next;
    bool               in_use;
    bool               heap_alloc;
} irq_action_t;

typedef struct irq_desc
{
    hw_int_controller_t* controller;

    char irq_name[32];
    uint64_t parameter;
    irq_handler_fn handler;
    uint64_t flags;          // IRQF_* trigger mode hints

    irq_action_t *actions;
    irq_action_t  primary_action;
} irq_desc_t;

#define NR_IQRS MAX_GSI

extern irq_desc_t irq_table[NR_IQRS];

struct irq_gsi_range {
    uint32_t base;
    uint32_t count;
};

void irq_registry_init_pic(void);
int irq_registry_init_ranges(const struct irq_gsi_range *ranges, size_t count);
irq_desc_t *irq_desc_for_gsi(uint32_t gsi);

// ── Register an IRQ handler for a given GSI ──────────────────
// gsi:       Global System Interrupt number (0..MAX_GSI-1 or dynamic IOAPIC range)
//            ISA IRQs 0-15 → GSI 0-15 (unless ISO overrides)
//            PCI INTx     → GSI 16+ (PIRQ routing)
// handler:   Called from do_IRQ with the interrupt vector as nr
// flags:     IRQF_TRIGGER_* / IRQF_SHARED / IRQF_NO_AUTOEN hints
//
// The controller is auto-selected: IOAPIC if available, else
// PIC (ISA-only, GSIs 0-15).  PCI GSIs (16+) require IOAPIC.
int32_t register_irq(uint32_t gsi, void * arg,
        irq_handler_fn handler,
        uint64_t parameter, uint32_t flags, const char * irq_name);

int32_t register_irq_action(uint32_t gsi, void *arg,
        irq_handler_fn handler, uint64_t parameter, uint32_t flags,
        const char *irq_name, irq_action_t **out_handle);

int unregister_irq_action(uint32_t gsi, irq_action_t *handle);

void irq_desc_dispatch(irq_desc_t *desc, uint64_t nr, pt_regs_t *regs);

uint32_t unregister_irq(uint32_t gsi);

// 只掩蔽/解掩蔽，不触碰 irq_desc 的 handler（作 fallback 保留用）。
// 参数是 gsi；内部转 vector(0x20+gsi) 再调 controller->disable/enable。
void irq_mask(uint32_t gsi);
void irq_unmask(uint32_t gsi);

void irq_install();

#endif
