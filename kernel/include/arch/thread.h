#ifndef _ARCH_THREAD_H
#define _ARCH_THREAD_H

// arch/regs.h provides `pt_regs_t` (and arch-specific register-layout
// constants). Always include via the facade, not the per-arch path
// directly, so that arch-neutral callers stay neutral.
#include <arch/regs.h>

// ── Signal delivery ─────────────────────────────────────
//
// Arch-specific because it manipulates the user-mode register frame
// on the kernel stack before returning to userspace.
// aarch64 uses aarch64_do_signal_delivery() directly in its EL0
// return path; the inline no-op below keeps tty.c's NULL-frame clear
// linkable until tty signal clearing is lifted.

#ifdef __aarch64__

#include <arch/aarch64/fp.h>
#define ARCH_FPU_STATE_SIZE AARCH64_FP_STATE_SIZE

static inline void arch_fpu_init_state(void *aligned)
{
    (void)aligned;
}

static inline int arch_do_signal_delivery(pt_regs_t *regs) { (void)regs; return 0; }

#else

#include <arch/x86_64/fpu.h>
#define ARCH_FPU_STATE_SIZE X86_FXSAVE_SIZE

static inline void arch_fpu_init_state(void *aligned)
{
    *(uint16_t *)((char *)aligned + X86_FXSAVE_FCW_OFFSET)   = 0x037F;
    *(uint16_t *)((char *)aligned + X86_FXSAVE_MXCSR_OFFSET) = 0x1F80;
}

int arch_do_signal_delivery(pt_regs_t *regs);

#endif

#endif
