/*
 * test/mock/arch_signal_delivery/arch_signal_delivery_stubs.c
 *
 * The handful of external symbols kernel/arch/x86_64/intr/trap.c and
 * kernel/arch/x86_64/intr/syscall_frame.c need so both PRODUCTION
 * translation units can be linked into the host binary
 * test_arch_signal_delivery.
 *
 * Only the symbols reachable from arch_do_signal_delivery() and
 * arch_syscall_sigreturn() have to exist: the binary is linked with
 * --gc-sections, so unreferenced functions are discarded and their
 * dependencies never reach the linker.
 */
#include "arch_signal_delivery_stubs.h"

#include <sched/task.h>
#include <errno.h>
#include <memory/slab.h>
#include <memory/uaccess.h>
#include <stdbool.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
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

/* ── Heap allocation stubs ─────────────────────────────────── */

int  arch_signal_kmalloc_calls;
int  arch_signal_kfree_calls;
bool arch_signal_kmalloc_fail;

void *kmalloc(size_t size)
{
    arch_signal_kmalloc_calls++;
    if (arch_signal_kmalloc_fail)
        return NULL;
    return malloc(size);
}

size_t kfree(void *address)
{
    if (address) {
        arch_signal_kfree_calls++;
        free(address);
    }
    return 0;
}

/* ── User-copy boundary ────────────────────────────────────── */

int arch_signal_range_calls;
bool arch_signal_range_ok;
int arch_signal_range_fail_at;
int arch_signal_copy_calls;
int arch_signal_copy_fail_at;
int arch_signal_copy_fail_rc;
uint64_t arch_signal_copy_dst[ARCH_SIGNAL_COPY_SLOTS];
size_t arch_signal_copy_len[ARCH_SIGNAL_COPY_SLOTS];
uint8_t arch_signal_copy_bytes[ARCH_SIGNAL_COPY_SLOTS][ARCH_SIGNAL_COPY_MAX];

int arch_signal_from_calls;
int arch_signal_from_fail_at;
int arch_signal_from_fail_rc;

void arch_signal_stubs_reset(void)
{
    arch_signal_range_calls = 0;
    arch_signal_range_ok = false;
    arch_signal_range_fail_at = 0;
    arch_signal_copy_calls = 0;
    arch_signal_copy_fail_at = 0;
    arch_signal_copy_fail_rc = -EFAULT;
    memset(arch_signal_copy_dst, 0, sizeof(arch_signal_copy_dst));
    memset(arch_signal_copy_len, 0, sizeof(arch_signal_copy_len));
    memset(arch_signal_copy_bytes, 0, sizeof(arch_signal_copy_bytes));
    arch_signal_from_calls = 0;
    arch_signal_from_fail_at = 0;
    arch_signal_from_fail_rc = -EFAULT;
    arch_signal_kmalloc_calls = 0;
    arch_signal_kfree_calls = 0;
    arch_signal_kmalloc_fail = false;
}

bool syscall_check_user_range(uint64_t addr, uint64_t len, bool writable)
{
    (void)addr;
    (void)len;
    (void)writable;
    arch_signal_range_calls++;
    if (arch_signal_range_fail_at > 0 &&
        arch_signal_range_calls == arch_signal_range_fail_at)
        return false;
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

ssize_t copy_from_user_ft_res(void *dst, const void *src, size_t n,
                              void (*on_fault)(void *), void *arg)
{
    (void)on_fault;
    (void)arg;
    arch_signal_from_calls++;
    if (arch_signal_from_fail_at > 0 &&
        arch_signal_from_calls == arch_signal_from_fail_at)
        return (ssize_t)arch_signal_from_fail_rc;
    memcpy(dst, src, n);
    return (ssize_t)n;
}

void sched_do_stop(int sig, uint32_t expected_cont_seq) { (void)sig; (void)expected_cont_seq; }
