#ifndef _HOST_MOCK_X86_MADT_MSR_H
#define _HOST_MOCK_X86_MADT_MSR_H

#include <stdint.h>
#include <arch/x86_64/regs.h>

uint64_t mock_x86_madt_rdmsr(uint32_t msr);
void mock_x86_madt_wrmsr(uint32_t msr, uint64_t value);

#define rdmsr mock_x86_madt_rdmsr
#define wrmsr mock_x86_madt_wrmsr

#endif
