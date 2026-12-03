/*
 * test/mock/arch_signal_delivery/arch_signal_delivery_stubs.h
 *
 * The observation points the production trap.c reaches through the
 * stubs in arch_signal_delivery_stubs.c.
 */
#ifndef OS01_ARCH_SIGNAL_DELIVERY_STUBS_H
#define OS01_ARCH_SIGNAL_DELIVERY_STUBS_H

#include <setjmp.h>
#include <stdint.h>

/* How many times the production code asked to terminate the task. */
extern int arch_signal_exit_calls;

/* The status the production code passed to the exit call. */
extern uint64_t arch_signal_exit_status;

/* The jump target the test arms.  do_exit() is _Noreturn in
 * production, so the stub unwinds back into the test instead of
 * returning into a dead frame. */
extern jmp_buf arch_signal_exit_jmp;

#endif /* OS01_ARCH_SIGNAL_DELIVERY_STUBS_H */
