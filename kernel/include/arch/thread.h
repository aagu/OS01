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

static inline int arch_do_signal_delivery(pt_regs_t *regs) { (void)regs; return 0; }

#else

int arch_do_signal_delivery(pt_regs_t *regs);

#endif

#endif
