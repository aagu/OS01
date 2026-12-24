#include <arch/syscall.h>
#include <arch/x86_64/fpu.h>
#include <arch/x86_64/hw.h>
#include <arch/x86_64/msr.h>
#include <arch/x86_64/regs.h>
#include <arch/x86_64/trap.h>
#include <arch/irq.h>
#include <core/printk.h>
#include <driver/serial.h>
#include <arch/x86_64/apic.h>
#include <acpi/acpi_core.h>
#include <memory/slab.h>
#include <sched/task.h>
#include <arch/x86_64/user_layout.h>
#include <arch/x86_64/context.h>
#include <uapi/syscall.h>
#include <log/log.h>
#include <memory/uaccess.h>
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

int64_t arch_syscall_putchar(uint64_t ch)
{
    // putchar(int c) — write one char to framebuffer AND serial
    char c = (char)ch;
    color_printk(WHITE, BLACK, "%c", c);
    {
        // Hold serial_lock across the putchar so the byte is
        // emitted atomically with respect to other writers.
        // Use write_serial_unlocked to avoid re-locking deadlock
        // (write_serial() now acquires serial_lock internally —
        // see kernel/arch/x86_64/driver/serial.c).
        uint64_t sf = spin_lock_irqsave(&serial_lock);
        write_serial_unlocked(c);  // also echo to serial for interactive shell
        spin_unlock_irqrestore(&serial_lock, sf);
    }
    return (unsigned char)c;
}

void arch_syscall_exit(uint64_t status)
{
    // exit(int code) — the shared native handler encodes the user code
    // in the high byte and hands the status over here.
    current->exit_code = (int64_t)status;
    do_exit(status);
    // do_exit() ends in schedule(), which never returns.  If it ever
    // did, the task would have no valid way back to user mode: mask
    // interrupts and stop instead of returning to the caller.
    arch_local_irq_disable();
    while (1) __asm__ __volatile__("hlt");
}

int64_t arch_syscall_reboot(int cmd)
{
    log_info("syscall: reboot(cmd=%d) from pid=%d\n",
             cmd, (int)current->pid);

    // ── ACPI power-off ─────────────────────────────────
    if (cmd == RB_POWER_OFF) {
        if (acpi_power_off() == 0) {
            while (1) __asm__ __volatile__("hlt");
        }
        if (apic_info.pm1a_port) {
            // Legacy fallback: SLP_EN (bit 13) with SLP_TYPa=0 (QEMU q35).
            log_info("ACPI: powering off via PM1a=%#x\n",
                     (unsigned)apic_info.pm1a_port);
            outw(apic_info.pm1a_port, 0x2000);
            while (1) __asm__ __volatile__("hlt");
        }
    }

    // ── ACPI reboot / halt fallback ────────────────────
    if (acpi_power_reboot() == 0) {
        while (1) __asm__ __volatile__("hlt");
    }
    // Keyboard controller pulse-reset ($0xFE → port $0x64)
    while ((inb(0x64) & 0x02) != 0) { /* wait */ }
    outb(0xFE, 0x64);
    while (1) __asm__ __volatile__("hlt");
    return -EIO;
}

const char *arch_uname_machine(void)
{
    return "x86_64";
}

int64_t arch_sys_arch_prctl(uint64_t op, uint64_t arg)
{
    if (op == ARCH_SET_FS) {
        if (arg > X86_USER_ADDR_LIMIT)
            return -EPERM;
        task_t *cur = arch_current_task();
        arch_irq_state_t flags = arch_local_irq_save();
        x86_install_current_user_fs(cur->thread, arg);
        arch_local_irq_restore(flags);
        return 0;
    }
    if (op == ARCH_GET_FS) {
        uint64_t base = x86_read_fs_base();
        ssize_t r = copy_to_user_ft((void *)(uintptr_t)arg, &base,
                                    sizeof(base));
        return r < 0 ? (int64_t)r : 0;
    }
    return -EINVAL;
}

int64_t arch_syscall_sigreturn(void *arch_frame)
{
    pt_regs_t *regs = (pt_regs_t *)arch_frame;
    // regs->rsp == sigframe start in user space (handler ret pop'd
    // trampoline, then int $0x80 saved this RSP as pt_regs->rsp).
    //
    // Heap-allocate the 720-byte staged frame so we stay well within
    // -Wframe-larger-than=512, and align up to 16 bytes so frame->fp
    // (offset 208, 16-aligned) satisfies FXRSTOR64's 16-byte requirement
    // regardless of allocator alignment.
    void *frame_raw = kmalloc(sizeof(struct sigframe) + 16u);
    if (!frame_raw)
        return -ENOMEM;
    struct sigframe *frame =
        (struct sigframe *)(((uintptr_t)frame_raw + 15u) & ~(uintptr_t)15u);

    // Two-stage copy (mirrors aarch64): read the 200-byte GPR + iretq +
    // blocked prefix first so a forged short frame with kernel CS still
    // fails the ring-3 validation guard with -EINVAL instead of hitting
    // -EFAULT on the FP tail.  Nothing is restored until both copies
    // succeed (no partial restore).
    const size_t gpr_len = offsetof(struct sigframe, reserved);
    if (!syscall_check_user_range(regs->rsp, gpr_len, false) ||
        copy_from_user_ft(frame, (void *)regs->rsp, gpr_len) < 0) {
        kfree(frame_raw);
        return -EFAULT;  // other regs untouched
    }

    // Validate sigframe: iretq CS must be ring-3
    if ((frame->cs & 3) != 3) {
        kfree(frame_raw);
        return -EINVAL;
    }

    // Probe hardware MXCSR_MASK once using the private aligned fp buffer
    // before copying user FP bytes into it.
    uint32_t mxcsr_mask = x86_fpu_probe_mxcsr_mask(frame->fp);

    const uint64_t fp_uaddr = regs->rsp + offsetof(struct sigframe, fp);
    if (!syscall_check_user_range(fp_uaddr, sizeof(frame->fp), false) ||
        copy_from_user_ft(frame->fp, (void *)fp_uaddr,
                          sizeof(frame->fp)) < 0) {
        kfree(frame_raw);
        return -EFAULT;  // no partial restore
    }

    // Mask out reserved MXCSR bits so forged user frames cannot #GP fxrstor64.
    x86_fpu_sanitize_mxcsr(frame->fp, mxcsr_mask);

    // Restore blocked mask (SIGKILL and SIGSTOP can never be blocked)
    current->blocked = (int64_t)((uint64_t)frame->blocked &
                                 ~((1ULL << (SIGKILL - 1)) |
                                   (1ULL << (SIGSTOP - 1))));

    // Restore all GPRs (from kernel heap frame only)
    regs->r15 = frame->r15; regs->r14 = frame->r14; regs->r13 = frame->r13;
    regs->r12 = frame->r12; regs->r11 = frame->r11; regs->r10 = frame->r10;
    regs->r9  = frame->r9;  regs->r8  = frame->r8;
    regs->rbx = frame->rbx; regs->rcx = frame->rcx; regs->rdx = frame->rdx;
    regs->rsi = frame->rsi; regs->rdi = frame->rdi; regs->rbp = frame->rbp;
    regs->ds  = frame->ds;  regs->es  = frame->es;  regs->rax = frame->rax;

    // Restore iretq frame → RESTORE_ALL → iretq to original context
    regs->rip = frame->rip; regs->cs  = frame->cs;  regs->rflags = frame->rflags;
    regs->rsp = frame->rsp; regs->ss  = frame->ss;

    // Restore x87/SSE state from the sanitized FXSAVE area
    x86_fpu_restore(frame->fp);
    kfree(frame_raw);

    // Pending signals are delivered by the entry adapter after restoration.
    return 0;
}

void x86_syscall_init_cpu(void)
{
    uint64_t efer = rdmsr(IA32_EFER);
    wrmsr(IA32_EFER, efer | EFER_SYSCALL_ENABLE);

    /* STAR[47:32] = 0x0008 (SYSCALL: CS=0x08, SS=0x10)
     * STAR[63:48] = 0x0018 (64-bit SYSRET: SS=0x23 slot 4, CS=0x2B slot 5) */
    uint64_t star = ((uint64_t)0x0018ULL << 48) | ((uint64_t)X86_KERNEL_CS << 32);
    wrmsr(IA32_STAR, star);
    wrmsr(IA32_LSTAR, (uint64_t)(uintptr_t)syscall_entry);
    wrmsr(IA32_CSTAR, 0ULL);
    wrmsr(IA32_FMASK, RFLAGS_IF | RFLAGS_TF | RFLAGS_DF | RFLAGS_AC | RFLAGS_NT);
}
