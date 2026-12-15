#ifndef _HOSTTEST_AARCH64_SIGDELIV_ARCH_CPU_H
#define _HOSTTEST_AARCH64_SIGDELIV_ARCH_CPU_H

/*
 * Minimal host-test shim for <arch/cpu.h> so production AArch64 signal.c
 * compiles on an x86_64 host without pulling in <arch/x86_64/regs.h> or
 * target inline assembly.
 */

#include <stdint.h>

static inline void arch_pause(void) {}
static inline void arch_mb(void) {}
static inline void arch_rmb(void) {}
static inline void arch_wmb(void) {}

#endif /* _HOSTTEST_AARCH64_SIGDELIV_ARCH_CPU_H */
