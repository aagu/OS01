#ifndef _HOST_MOCK_X86_MADT_IO_H
#define _HOST_MOCK_X86_MADT_IO_H

#include <stdint.h>

static inline void arch_outb(uint16_t port, uint8_t val)
{
    (void)port;
    (void)val;
}

#endif
