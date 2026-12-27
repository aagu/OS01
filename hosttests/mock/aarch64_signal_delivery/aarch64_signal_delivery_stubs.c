#include "aarch64_signal_delivery_stubs.h"

#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include <arch/aarch64/fp.h>
#include <arch/aarch64/user_task.h>
#include <arch/aarch64/user_vm.h>
#include <arch/syscall.h>
#include <log/log.h>
#include <memory/slab.h>
#include <memory/uaccess.h>

task_t *host_test_current = NULL;

int g_log_level = 0;

jmp_buf  a64_sig_exit_jmp;
bool     a64_sig_exit_armed = false;
int      a64_sig_exit_calls = 0;
uint64_t a64_sig_exit_status = 0;

int       a64_sig_vm_enter_calls = 0;
pt_regs_t *a64_sig_vm_enter_regs = NULL;
uint64_t  a64_sig_vm_enter_nr = 0;
int       a64_sig_vm_leave_calls = 0;

int a64_sig_fp_save_calls = 0;
int a64_sig_fp_restore_calls = 0;

int  a64_sig_kmalloc_calls = 0;
int  a64_sig_kfree_calls = 0;
bool a64_sig_kmalloc_fail = false;

int      a64_sig_copy_to_user_calls = 0;
uint64_t a64_sig_copy_to_user_dst = 0;
size_t   a64_sig_copy_to_user_len = 0;
int      a64_sig_copy_to_user_rc = 0;
uint8_t  a64_sig_copy_to_user_buf[sizeof(struct aarch64_sigframe)];

int                a64_sig_event_count = 0;
enum a64_sig_event a64_sig_events[A64_SIG_MAX_EVENTS];

static void record_event(enum a64_sig_event ev)
{
    if (a64_sig_event_count < A64_SIG_MAX_EVENTS)
        a64_sig_events[a64_sig_event_count++] = ev;
}

void a64_sig_stubs_reset(void)
{
    a64_sig_exit_armed = false;
    a64_sig_exit_calls = 0;
    a64_sig_exit_status = 0;

    a64_sig_vm_enter_calls = 0;
    a64_sig_vm_enter_regs = NULL;
    a64_sig_vm_enter_nr = 0;
    a64_sig_vm_leave_calls = 0;

    a64_sig_fp_save_calls = 0;
    a64_sig_fp_restore_calls = 0;

    a64_sig_kmalloc_calls = 0;
    a64_sig_kfree_calls = 0;
    a64_sig_kmalloc_fail = false;

    a64_sig_copy_to_user_calls = 0;
    a64_sig_copy_to_user_dst = 0;
    a64_sig_copy_to_user_len = 0;
    a64_sig_copy_to_user_rc = 0;
    memset(a64_sig_copy_to_user_buf, 0xaa, sizeof(a64_sig_copy_to_user_buf));

    a64_sig_event_count = 0;
    memset(a64_sig_events, 0, sizeof(a64_sig_events));
}

void _log_info_impl(const char *fmt, ...)
{
    (void)fmt;
}

void _log_warn_impl(const char *fmt, ...)
{
    (void)fmt;
}

void _log_err_impl(const char *fmt, ...)
{
    (void)fmt;
}

bool aarch64_user_task_is_user(const struct task_struct *tsk)
{
    return tsk && tsk->thread && tsk->thread->user_task != NULL;
}

void aarch64_vm_native_enter(pt_regs_t *regs, uint64_t nr)
{
    a64_sig_vm_enter_calls++;
    a64_sig_vm_enter_regs = regs;
    a64_sig_vm_enter_nr = nr;
    record_event(A64_SIG_EVT_VM_ENTER);
}

void aarch64_vm_native_leave(void)
{
    a64_sig_vm_leave_calls++;
    record_event(A64_SIG_EVT_VM_LEAVE);
}

void aarch64_fp_save(void *raw_area)
{
    a64_sig_fp_save_calls++;
    if (!raw_area)
        return;
    /* Production aarch64_fp_save writes bytes [0..519] (q0..q31 + fpsr + fpcr)
     * and leaves trailing padding [520..527] untouched. */
    uint8_t *p = (uint8_t *)raw_area;
    for (size_t i = 0; i < 520; i++)
        p[i] = (uint8_t)((i * 37u + 0x5au) & 0xffu);
}

void aarch64_fp_restore(const void *raw_area)
{
    (void)raw_area;
    a64_sig_fp_restore_calls++;
}

_Noreturn void arch_syscall_exit(uint64_t status)
{
    a64_sig_exit_calls++;
    a64_sig_exit_status = status;
    record_event(A64_SIG_EVT_SYSCALL_EXIT);
    if (a64_sig_exit_armed)
        longjmp(a64_sig_exit_jmp, 1);
    abort();
}

void *kmalloc(size_t size)
{
    a64_sig_kmalloc_calls++;
    if (a64_sig_kmalloc_fail)
        return NULL;
    /* Pre-fill with non-zero poison so tests verify signal.c zeroes the frame. */
    void *p = malloc(size);
    if (p)
        memset(p, 0xcd, size);
    return p;
}

size_t kfree(void *ptr)
{
    if (!ptr)
        return 0;
    a64_sig_kfree_calls++;
    free(ptr);
    return 1;
}

ssize_t copy_to_user_ft_res(void *dst, const void *src, size_t n,
                             void (*on_fault)(void *), void *arg)
{
    (void)on_fault;
    (void)arg;
    a64_sig_copy_to_user_calls++;
    a64_sig_copy_to_user_dst = (uint64_t)(uintptr_t)dst;
    a64_sig_copy_to_user_len = n;
    record_event(A64_SIG_EVT_COPY_TO_USER);
    if (a64_sig_copy_to_user_rc < 0)
        return a64_sig_copy_to_user_rc;
    if (n <= sizeof(a64_sig_copy_to_user_buf))
        memcpy(a64_sig_copy_to_user_buf, src, n);
    return (ssize_t)n;
}

ssize_t copy_from_user_ft_res(void *dst, const void *src, size_t n,
                               void (*on_fault)(void *), void *arg)
{
    (void)dst;
    (void)src;
    (void)n;
    (void)on_fault;
    (void)arg;
    return -EFAULT;
}

void sched_do_stop(int sig, uint32_t expected_cont_seq) { (void)sig; (void)expected_cont_seq; }
