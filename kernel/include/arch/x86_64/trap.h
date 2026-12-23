#ifndef _KERNEL_ARCH_TRAP_H

#define _KERNEL_ARCH_TRAP_H

#include <stdint.h>
#include <arch/x86_64/regs.h>

int  arch_do_signal_delivery(pt_regs_t *regs);

void divide_error();
void debug();
void nmi();
void int3();
void overflow();
void bounds();
void undefined_opcode();
void dev_not_available();
void double_fault();
void coprocessor_segment_overrun();
void invalid_TSS();
void segment_not_present();
void stack_segment_fault();
void general_protection();
void page_fault();
void x87_FPU_error();
void alignment_check();
void machine_check();
void SIMD_exception();
void virtualization_exception();

// int 0x80 and x86_64 SYSCALL entry
void system_call();
void syscall_entry();
void x86_syscall_init_cpu(void);
void do_system_call(pt_regs_t *regs, uint64_t error_code);

void sys_vector_install();

#endif
