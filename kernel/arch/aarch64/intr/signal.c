/* kernel/arch/aarch64/intr/signal.c — AArch64 EL0 signal delivery & sigreturn. */

#include <arch/context.h>
#include <arch/syscall.h>
#include <arch/thread.h>
#include <arch/aarch64/el0.h>
#include <arch/aarch64/fp.h>
#include <arch/aarch64/regs.h>
#include <arch/aarch64/syscall.h>
#include <arch/aarch64/user_image.h>
#include <arch/aarch64/user_task.h>
#include <arch/aarch64/user_vm.h>
#include <errno.h>
#include <log/log.h>
#include <memory/slab.h>
#include <memory/uaccess.h>
#include <sched/internal.h>
#include <sched/signal.h>
#include <sched/task.h>
#include <string.h>
#include <uapi/syscall.h>
#ifdef AARCH64_USER_RUNTIME_TEST
#include <selftest/aarch64_user_runtime.h>
#endif

/* ── Signal delivery and sigreturn ────────────────────────────── */

int arch_do_signal_delivery(pt_regs_t *regs)
{
    task_t *cur = arch_current_task();
    if (!aarch64_user_task_is_user(cur))
        return 0;

    if (!regs || (regs->spsr_el1 & AARCH64_SPSR_MODE_MASK) != AARCH64_SPSR_MODE_EL0T) {
        signal_clear_ignored(cur);
        return 0;
    }

    struct signal_delivery_action act;
    bool stopped_then_continued = false;
    for (;;) {
        act = signal_dequeue_action(cur);
        if (act.kind == SIGNAL_ACTION_NONE) {
            if (stopped_then_continued && cur->syscall_restart_pending) {
                regs->elr_el1 -= 4;
                regs->x0 = cur->syscall_restart_arg0;
                cur->syscall_restart_pending = false;
            }
            return 0;
        }

        if (act.kind == SIGNAL_ACTION_STOP) {
            /* Runs strictly outside any aarch64_vm_native_enter()
             * window: syscall return paths call
             * aarch64_vm_native_leave() BEFORE running this delivery
             * loop (see intr/syscall.c), and sched_do_stop() may
             * schedule() away, which is only legal with the window
             * closed.  Keep any new caller of this loop under the
             * same rule. */
            sched_do_stop(act.sig, act.cont_seq);
            stopped_then_continued = true;
            /* Re-check pending signals after SIGCONT / SIGKILL wakeup. */
            continue;
        }

        if (act.kind == SIGNAL_ACTION_TERMINATE) {
            log_info("signal: task %d killed by signal %d (default)\n",
                     (int)cur->pid, act.sig);
            aarch64_vm_native_leave();
            arch_syscall_exit((uint64_t)act.sig);
        }

        if (act.kind == SIGNAL_ACTION_NO_RESTORER) {
            log_warn("signal: task %d sig %d has no restorer, killing\n",
                     (int)cur->pid, act.sig);
            aarch64_vm_native_leave();
            arch_syscall_exit((uint64_t)act.sig);
        }

        break; /* SIGNAL_ACTION_HANDLE */
    }

    /* The staged frame is heap-allocated: 816 bytes would blow the
     * kernel's -Wframe-larger-than=512 stack budget (the same rule
     * the ELF loader's program-header array follows).  Zero it
     * first: the reserved[8] pad and the fp[520..527] tail are
     * never written by aarch64_fp_save, and the whole frame is
     * copied to user memory — stale heap bytes must not leak. */
    bool want_siginfo = (act.sa_flags & SA_SIGINFO) != 0;
    struct aarch64_sigframe *frame = kmalloc(sizeof(*frame));
    if (!frame)
        return 0;  /* pending bit kept — retry on next return-work pass */
    memset(frame, 0, sizeof(*frame));
    frame->regs    = *regs;
    frame->blocked = (uint64_t)cur->blocked;
    /* SA_RESTART: rewind saved ELR_EL1 by 4 bytes (`svc #0` width) and
     * restore original x0 argument into saved frame->regs.x0. */
    if (cur->syscall_restart_pending && (act.sa_flags & SA_RESTART)) {
        frame->regs.elr_el1 = regs->elr_el1 - 4;
        frame->regs.x0      = cur->syscall_restart_arg0;
    }
    /* The interrupted task's FP state is live in the hardware at
     * delivery time (the kernel never touches FP/SIMD); stash it
     * so the handler may clobber the registers freely.  sigreturn
     * restores it from frame->fp. */
    aarch64_fp_save(frame->fp);
    size_t total = sizeof(struct aarch64_sigframe) +
                   (want_siginfo ? sizeof(siginfo_t) : 0);
    uint64_t new_sp = (regs->sp_el0 - total) & ~UINT64_C(0xf);
    uint64_t si_uaddr = new_sp + sizeof(struct aarch64_sigframe);

    siginfo_t *si = NULL;
    if (want_siginfo) {
        si = kmalloc(sizeof(*si));
        if (!si) {
            kfree(frame);
            return 0;
        }
        memset(si, 0, sizeof(*si));
        si->si_signo = act.sig;
        si->si_errno = 0;
        si->si_code  = act.si_code;
        si->si_pid   = act.sender_pid;
        si->si_uid   = act.sender_uid;
        si->si_ptr   = (void *)(uintptr_t)act.sigval_raw;
    }

    aarch64_vm_native_enter(regs, SYS_sigreturn);
    ssize_t copy_rc = copy_to_user_ft((void *)(uintptr_t)new_sp, frame, sizeof(*frame));
    if (copy_rc >= 0 && want_siginfo)
        copy_rc = copy_to_user_ft((void *)(uintptr_t)si_uaddr, si, sizeof(*si));
    aarch64_vm_native_leave();
    if (si)
        kfree(si);
    kfree(frame);
    if (copy_rc < 0)
        return 0;  /* pending bit kept — do not touch regs */

    cur->syscall_restart_pending = false;
    signal_commit_handler(cur, &act);

    regs->x0       = (uint64_t)act.sig;
    if (want_siginfo) {
        regs->x1   = si_uaddr;
        regs->x2   = 0;  /* ucontext_t * = NULL */
    }
    regs->x30      = (uint64_t)(uintptr_t)act.restorer;
    regs->sp_el0   = new_sp;
    regs->elr_el1  = (uint64_t)(uintptr_t)act.handler;
    regs->spsr_el1 = AARCH64_USER_TASK_PSTATE;
    return 1;
}

int64_t arch_syscall_sigreturn(void *arch_frame)
{
    pt_regs_t *regs = (pt_regs_t *)arch_frame;
    if (!aarch64_user_frame_is_valid_allow_detached(regs))
        return -EFAULT;

    if ((regs->sp_el0 & UINT64_C(0xf)) != 0)
        return -EFAULT;

    /* The staged frame is heap-allocated: 816 bytes would blow the
     * kernel's -Wframe-larger-than=512 stack budget. */
    struct aarch64_sigframe *frame = kmalloc(sizeof(*frame));
    if (!frame)
        return -ENOMEM;

    /* Two-stage copy: the GPR half first, so a forged frame gets the
     * documented -EINVAL from the PSTATE guard before the FP-area copy
     * can hit an unmapped stack tail with -EFAULT.  Nothing is
     * restored until both copies succeed (no partial restore). */
    if (!syscall_check_user_range(regs->sp_el0,
                                  offsetof(struct aarch64_sigframe, reserved),
                                  false)) {
        kfree(frame);
        return -EFAULT;
    }
    if (copy_from_user_ft(&frame->regs, (const void *)(uintptr_t)regs->sp_el0,
                          offsetof(struct aarch64_sigframe, reserved)) < 0) {
        kfree(frame);
        return -EFAULT;
    }

    /* Require exact AARCH64_USER_TASK_PSTATE (0x240: EL0t with D/F masked
     * and I enabled) in all non-NZCV bits; reject forged EL1 modes or DAIF edits. */
    if ((frame->regs.spsr_el1 & ~UINT64_C(0xf0000000)) != AARCH64_USER_TASK_PSTATE) {
        kfree(frame);
        return -EINVAL;
    }

    if (copy_from_user_ft(frame->fp,
                          (const void *)(uintptr_t)(regs->sp_el0 +
                              offsetof(struct aarch64_sigframe, fp)),
                          sizeof(frame->fp)) < 0) {
        kfree(frame);
        return -EFAULT;
    }

    *regs = frame->regs;
    task_t *cur = arch_current_task();
    cur->blocked = (int64_t)(frame->blocked &
                             ~((1ULL << (SIGKILL - 1)) | (1ULL << (SIGSTOP - 1))));
    aarch64_fp_restore(frame->fp);
    kfree(frame);
#ifdef AARCH64_USER_RUNTIME_TEST
    aarch64_user_runtime_test_sigreturn(cur);
#endif
    return 0;
}
