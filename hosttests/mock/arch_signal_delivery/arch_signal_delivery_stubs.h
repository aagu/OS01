/*
 * test/mock/arch_signal_delivery/arch_signal_delivery_stubs.h
 *
 * The observation points the production trap.c and syscall_frame.c
 * reach through the stubs in arch_signal_delivery_stubs.c.
 */
#ifndef OS01_ARCH_SIGNAL_DELIVERY_STUBS_H
#define OS01_ARCH_SIGNAL_DELIVERY_STUBS_H

#include <setjmp.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* How many times the production code asked to terminate the task. */
extern int arch_signal_exit_calls;

/* The status the production code passed to the exit call. */
extern uint64_t arch_signal_exit_status;

/* The jump target the test arms.  do_exit() is _Noreturn in
 * production, so the stub unwinds back into the test instead of
 * returning into a dead frame. */
extern jmp_buf arch_signal_exit_jmp;

/* ── User-copy boundary observation ──────────────────────────
 *
 * The registered-handler path writes the sigframe in TWO segments:
 * the 8 B restorer first, then the 720 B frame (GPR+iretq+blocked+fp).
 * The stub records every call so a test can prove a truncated delivery
 * or capture the delivered frame for a real sigreturn round-trip. */
#define ARCH_SIGNAL_COPY_SLOTS 4
#define ARCH_SIGNAL_COPY_MAX   1024

/* How many times the production code asked for a user-range check. */
extern int arch_signal_range_calls;

/* What syscall_check_user_range() answers (default: false).
 * If arch_signal_range_fail_at > 0, that Nth call returns false even
 * when arch_signal_range_ok is true. */
extern bool arch_signal_range_ok;
extern int  arch_signal_range_fail_at;

/* How many times the production code attempted a copy_to_user_ft. */
extern int arch_signal_copy_calls;

/* The Nth copy_to_user_ft attempt fails with arch_signal_copy_fail_rc (0 = never). */
extern int arch_signal_copy_fail_at;
extern int arch_signal_copy_fail_rc;

/* Per-attempt record: destination, length and the bytes actually
 * written (only for attempts that succeeded). */
extern uint64_t arch_signal_copy_dst[ARCH_SIGNAL_COPY_SLOTS];
extern size_t   arch_signal_copy_len[ARCH_SIGNAL_COPY_SLOTS];
extern uint8_t  arch_signal_copy_bytes[ARCH_SIGNAL_COPY_SLOTS][ARCH_SIGNAL_COPY_MAX];

/* copy_from_user_ft observation and fault injection for sigreturn tests. */
extern int arch_signal_from_calls;
extern int arch_signal_from_fail_at;
extern int arch_signal_from_fail_rc;

/* Heap allocation tracking (proves zero leaks and OOM handling). */
extern int  arch_signal_kmalloc_calls;
extern int  arch_signal_kfree_calls;
extern bool arch_signal_kmalloc_fail;

/* Reset every observation point above. */
void arch_signal_stubs_reset(void);

#endif /* OS01_ARCH_SIGNAL_DELIVERY_STUBS_H */
