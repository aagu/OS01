#ifndef _ARCH_THREAD_H
#define _ARCH_THREAD_H

// arch/regs.h provides `pt_regs_t` (and arch-specific register-layout
// constants). Always include via the facade, not the per-arch path
// directly, so that arch-neutral callers stay neutral.
#include <arch/regs.h>

// ── Signal delivery ─────────────────────────────────────
//
// Deliver one pending user signal on return to userspace, or clear ignored
// pending signals when regs == NULL or represents a kernel-mode frame.
// Returns 1 if a signal handler frame was installed, 0 otherwise; fatal
// signals terminate the current task without returning.
int arch_do_signal_delivery(pt_regs_t *regs);

#ifdef __aarch64__

#include <arch/aarch64/fp.h>
#define ARCH_FPU_STATE_SIZE AARCH64_FP_STATE_SIZE

static inline void arch_fpu_init_state(void *aligned)
{
    (void)aligned;
}

#else

#include <arch/x86_64/fpu.h>
#define ARCH_FPU_STATE_SIZE X86_FXSAVE_SIZE

static inline void arch_fpu_init_state(void *aligned)
{
    *(uint16_t *)((char *)aligned + X86_FXSAVE_FCW_OFFSET)   = 0x037F;
    *(uint16_t *)((char *)aligned + X86_FXSAVE_MXCSR_OFFSET) = 0x1F80;
}

#endif

#endif
