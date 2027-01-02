/* kernel/arch/aarch64/intr/syscall.c
 *
 * Formal AArch64 EL0 native syscall entry.
 *
 * The shared table (kernel/syscall/dispatch.c, compiled with
 * OS01_SYSCALL_A64_SUBSET=1) carries only the entries the AArch64 port
 * serves.  This unit only marshals the exception frame into the
 * architecture-neutral syscall context; it touches no per-architecture
 * register beyond x0-x8 and never manages ELR, SP or PSTATE.
 */

#include <arch/aarch64/syscall.h>
#include <arch/aarch64/psci.h>
#include <arch/context.h>
#include <arch/syscall.h>
#include <arch/aarch64/user_vm.h>
#include <driver/serial.h>
#include <errno.h>
#include <log/log.h>
#include <sched/signal.h>
#include <sched/task.h>
#include <syscall/dispatch.h>
#include <uapi/syscall.h>
#if AARCH64_EL0_TEST
#include <selftest/aarch64_user_fork_cow.h>
#include <selftest/aarch64_user_svc_uaccess.h>
#include <selftest/aarch64_user_vm.h>
#endif

void aarch64_user_syscall(pt_regs_t *regs)
{
    /* The full x8 is the number: a hole, a defined-but-unserved entry
     * or an out-of-range value has no handler and reports -ENOSYS. */
    uint64_t nr = regs->x8;
    if (!syscall_has_handler(nr)) {
        regs->x0 = (uint64_t)-ENOSYS;
        return;
    }

#if AARCH64_EL0_TEST
    /* M4 acceptance observation point: records the fixture's x19/x20
     * from the saved frame and runs the kernel copy self-test once, on
     * the fixture's first clock_gettime.  Test variant only. */
    aarch64_user_svc_uaccess_test_hook(regs, nr);
    aarch64_user_fork_cow_test_syscall_enter(regs, nr);
#endif

    uint64_t orig_x0 = regs->x0;
    syscall_ctx_t ctx = {
        .nr = nr,
        .args = {
            orig_x0, regs->x1, regs->x2,
            regs->x3, regs->x4, regs->x5,
        },
        .arch_frame = regs,
        .suppress_writeback = false,
    };

    /* A returning native dispatch may authorise a user-VM edit
     * transaction.  SYS_exit is skipped inside enter(); a number
     * without a handler never reaches this point. */
    aarch64_vm_native_enter(regs, nr);

    int64_t ret = syscall_dispatch(&ctx);

#if AARCH64_EL0_TEST
    /* Acceptance observation: mmap/brk must not have instantiated a
     * leaf, and the two clock_gettime -EFAULT targets are inspected
     * here while the user root is still installed. */
    aarch64_user_vm_test_syscall(regs, nr, ret);
    aarch64_user_fork_cow_test_syscall_ret(regs, nr, ret);
#endif

    aarch64_vm_native_leave();

    /* Both success and error keep every other register, SP, NZCV and
     * the hardware-saved return PC; only x0 carries the result. */
    task_t *cur = arch_current_task();
    if (!ctx.suppress_writeback) {
        regs->x0 = (uint64_t)ret;
        if (ret == -EINTR && cur &&
            syscall_is_restartable(ctx.nr, ctx.args[1], ctx.args[3])) {
            cur->syscall_restart_pending = true;
            cur->syscall_restart_arg0 = orig_x0;
        } else if (cur) {
            cur->syscall_restart_pending = false;
        }
    } else if (cur) {
        cur->syscall_restart_pending = false;
    }

    context_run_return_work(regs, CONTEXT_RETURN_SIGNAL_ONLY);
    if (cur)
        cur->syscall_restart_pending = false;
}

int64_t arch_syscall_putchar(uint64_t ch)
{
    char c = (char)ch;
    uint64_t sf = spin_lock_irqsave(&serial_lock);
    write_serial_unlocked(c);
    spin_unlock_irqrestore(&serial_lock, sf);
    return (unsigned char)c;
}

int64_t arch_syscall_reboot(int cmd)
{
    uint32_t ucmd = (uint32_t)cmd;
    int32_t st;
    if (ucmd == (uint32_t)RB_POWER_OFF || ucmd == (uint32_t)RB_HALT_SYSTEM) {
        log_info("[reboot] PSCI SYSTEM_OFF (cmd=%u)\n", ucmd);
        st = psci_system_off();
        if (st != 0)
            log_warn("[reboot] PSCI SYSTEM_OFF failed status=%d\n", (int)st);
    } else {
        log_info("[reboot] PSCI SYSTEM_RESET (cmd=%u)\n", ucmd);
        st = psci_system_reset();
        if (st != 0)
            log_warn("[reboot] PSCI SYSTEM_RESET failed status=%d\n", (int)st);
    }
    return -EIO;
}

const char *arch_uname_machine(void)
{
    return "aarch64";
}

int64_t arch_sys_arch_prctl(uint64_t op, uint64_t arg)
{
    (void)op;
    (void)arg;
    return -EINVAL;
}
