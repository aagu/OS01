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
#include <string.h>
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
/* The registered-handler path writes the sigframe into the user frame
 * in TWO segments: the 8 B restorer, then the frame itself.  Both the
 * range check and the copies are observable so a test can prove a
 * truncated delivery (first segment kept, second segment refused). */

int arch_signal_range_calls;
bool arch_signal_range_ok;
int arch_signal_copy_calls;
int arch_signal_copy_fail_at;
int arch_signal_copy_fail_rc;
uint64_t arch_signal_copy_dst[ARCH_SIGNAL_COPY_SLOTS];
size_t arch_signal_copy_len[ARCH_SIGNAL_COPY_SLOTS];
uint8_t arch_signal_copy_bytes[ARCH_SIGNAL_COPY_SLOTS][ARCH_SIGNAL_COPY_MAX];

void arch_signal_stubs_reset(void)
{
    arch_signal_range_calls = 0;
    arch_signal_range_ok = false;
    arch_signal_copy_calls = 0;
    arch_signal_copy_fail_at = 0;
    arch_signal_copy_fail_rc = -EFAULT;
    memset(arch_signal_copy_dst, 0, sizeof(arch_signal_copy_dst));
    memset(arch_signal_copy_len, 0, sizeof(arch_signal_copy_len));
    memset(arch_signal_copy_bytes, 0, sizeof(arch_signal_copy_bytes));
}

bool syscall_check_user_range(uint64_t addr, uint64_t len, bool writable)
{
    (void)addr;
    (void)len;
    (void)writable;
    arch_signal_range_calls++;
    return arch_signal_range_ok;
}

ssize_t copy_to_user_ft_res(void *dst, const void *src, size_t n,
                           void (*on_fault)(void *), void *arg)
{
    (void)on_fault;
    (void)arg;
    arch_signal_copy_calls++;
    int slot = arch_signal_copy_calls - 1;
    if (slot >= 0 && slot < ARCH_SIGNAL_COPY_SLOTS) {
        arch_signal_copy_dst[slot] = (uint64_t)(uintptr_t)dst;
        arch_signal_copy_len[slot] = 0;
    }
    if (arch_signal_copy_fail_at > 0 &&
        arch_signal_copy_calls == arch_signal_copy_fail_at)
        return (ssize_t)arch_signal_copy_fail_rc;
    if (slot >= 0 && slot < ARCH_SIGNAL_COPY_SLOTS &&
        n <= ARCH_SIGNAL_COPY_MAX) {
        memcpy(arch_signal_copy_bytes[slot], src, n);
        arch_signal_copy_len[slot] = n;
    }
    return (ssize_t)n;
}
