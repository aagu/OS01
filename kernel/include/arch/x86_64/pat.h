#ifndef _ARCH_X86_64_PAT_H
#define _ARCH_X86_64_PAT_H

#include <stdbool.h>

/*
 * Program IA32_PAT (MSR 0x277) on the current CPU so PAT1 (PWT=1, PCD=0,
 * PAT=0) encodes Write-Combining (0x01) instead of Write-Through (0x04),
 * matching both 4 KiB PTEs and 2 MiB PMD leaves without needing the PAT
 * bit (which sits at different bit positions for 4 KiB vs 2 MiB entries).
 *
 * Must be called on the BSP before early framebuffer mapping and on every
 * AP as early as possible during AP bring-up so all CPUs share identical
 * PAT encodings.
 */
void x86_pat_init(void);

/* Returns true once x86_pat_init() has verified CPUID PAT support and
 * programmed PAT1 = WC. */
bool x86_pat_wc_supported(void);

#endif /* _ARCH_X86_64_PAT_H */
