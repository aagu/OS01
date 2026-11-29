#ifndef _HOST_MOCK_X86_MADT_CPUID_H
#define _HOST_MOCK_X86_MADT_CPUID_H

#include <stdint.h>

#define CPUID_FEAT_EDX_APIC (1U << 9)

void cpuid(uint32_t leaf, uint32_t *eax, uint32_t *ebx,
           uint32_t *ecx, uint32_t *edx);

#endif
