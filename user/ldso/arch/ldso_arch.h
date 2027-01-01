/*
 * arch/ldso_arch.h — the ONLY architecture dispatch point of the
 * OS01 dynamic linker (ABS-S18).
 *
 * user/ldso/ldso.c includes this header once, after the shared TLS
 * Variant I/II arithmetic (the per-arch implementations call it).
 * Every architecture-specific construct of the linker lives in the
 * per-arch headers below; ldso.c and ldso_elf.h stay arch-neutral.
 *
 * Both per-arch headers define the same contract (see
 * specs/2027-01-01-abs-s18-ldso-arch-split-design.md §3.2); all
 * definitions are static so the single-TU host test keeps them
 * reachable.
 */

#ifndef OS01_LDSO_ARCH_H
#define OS01_LDSO_ARCH_H

#if defined(__aarch64__)
#include "aarch64/ldso_arch.h"
#elif defined(__x86_64__)
#include "x86_64/ldso_arch.h"
#else
#error "ldso: unsupported architecture"
#endif

#endif /* OS01_LDSO_ARCH_H */
