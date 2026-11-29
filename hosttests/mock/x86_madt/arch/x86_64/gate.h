#ifndef _HOST_MOCK_X86_MADT_GATE_H
#define _HOST_MOCK_X86_MADT_GATE_H

#include <stdint.h>
#include <arch/x86_64/regs.h>

#define INTR_SAVE_ALL ""

static inline void set_intr_gate_raw(unsigned n, uint8_t ist, void *addr)
{
    (void)n;
    (void)ist;
    (void)addr;
}

#endif
