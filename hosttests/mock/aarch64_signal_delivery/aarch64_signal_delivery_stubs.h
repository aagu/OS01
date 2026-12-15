#ifndef _HOSTTEST_AARCH64_SIGNAL_DELIVERY_STUBS_H
#define _HOSTTEST_AARCH64_SIGNAL_DELIVERY_STUBS_H

#include <setjmp.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <arch/aarch64/regs.h>
#include <arch/aarch64/syscall.h>
#include <sched/task.h>

enum a64_sig_event {
    A64_SIG_EVT_NONE = 0,
    A64_SIG_EVT_VM_ENTER,
    A64_SIG_EVT_COPY_TO_USER,
    A64_SIG_EVT_VM_LEAVE,
    A64_SIG_EVT_SYSCALL_EXIT,
};

#define A64_SIG_MAX_EVENTS 16

extern task_t *host_test_current;

extern jmp_buf a64_sig_exit_jmp;
extern bool    a64_sig_exit_armed;
extern int     a64_sig_exit_calls;
extern uint64_t a64_sig_exit_status;

extern int     a64_sig_vm_enter_calls;
extern pt_regs_t *a64_sig_vm_enter_regs;
extern uint64_t a64_sig_vm_enter_nr;
extern int     a64_sig_vm_leave_calls;

extern int     a64_sig_fp_save_calls;
extern int     a64_sig_fp_restore_calls;

extern int     a64_sig_kmalloc_calls;
extern int     a64_sig_kfree_calls;
extern bool    a64_sig_kmalloc_fail;

extern int     a64_sig_copy_to_user_calls;
extern uint64_t a64_sig_copy_to_user_dst;
extern size_t  a64_sig_copy_to_user_len;
extern int     a64_sig_copy_to_user_rc; /* 0 => return len, <0 => return rc */
extern uint8_t a64_sig_copy_to_user_buf[sizeof(struct aarch64_sigframe)];

extern int     a64_sig_event_count;
extern enum a64_sig_event a64_sig_events[A64_SIG_MAX_EVENTS];

void a64_sig_stubs_reset(void);

#endif /* _HOSTTEST_AARCH64_SIGNAL_DELIVERY_STUBS_H */
