/*
 * test/mock/arch_signal_delivery/arch_signal_delivery_stubs.c
 *
 * The handful of external symbols kernel/arch/x86_64/intr/trap.c needs
 * so the PRODUCTION translation unit can be linked into the host
 * binary test_arch_signal_delivery.
 *
 * Only the symbols reachable from arch_do_signal_delivery() have to
 * exist: the binary is linked with --gc-sections, so the trap.c
 * functions the test does not call are discarded and their
 * dependencies never reach the linker.
 *
 * The stubs are written against the production declarations (the real
 * kernel headers are included below), so a signature drift is a
 * compile error here rather than a silent mismatch at run time.
 */
#include "arch_signal_delivery_stubs.h"

#include <sched/task.h>
#include <errno.h>
#include <memory/uaccess.h>
#include <stdbool.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

/* The host build lets the test own the current task, so
 * arch_current_task() returns the fixture instead of guessing from
 * the stack pointer. */
task_t *host_test_current;

/* Log sink: the delivery path logs before it kills the task. */
int g_log_level = 0;

void _log_err_impl(const char *fmt, ...)
{
    (void)fmt;
}

/* ── The exit observation point ───────────────────────────── */

int arch_signal_exit_calls;
uint64_t arch_signal_exit_status;
jmp_buf arch_signal_exit_jmp;

_Noreturn void do_exit(uint64_t status)
{
    arch_signal_exit_calls++;
    arch_signal_exit_status = status;
    longjmp(arch_signal_exit_jmp, 1);
}

/* ── User-copy boundary ────────────────────────────────────── */
/* The registered-handler path writes the sigframe into the user frame.
 * The test only exercises the SIG_DFL paths, so the user range is
 * reported invalid and the copy fails: the delivery must not reach the
 * copy at all. */

bool syscall_check_user_range(uint64_t addr, uint64_t len, bool writable)
{
    (void)addr;
    (void)len;
    (void)writable;
    return false;
}

ssize_t copy_to_user_ft_res(void *dst, const void *src, size_t n,
                           void (*on_fault)(void *), void *arg)
{
    (void)dst;
    (void)src;
    (void)n;
    (void)on_fault;
    (void)arg;
    return -EFAULT;
}
