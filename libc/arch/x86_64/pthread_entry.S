# libc/arch/x86_64/pthread_entry.S — new thread entry trampoline
# Entered directly from the kernel's thread creation path with %rdi = os01_tcb_t *.
# Clears %rbp to terminate stack unwinds cleanly and invokes __pthread_start().

    .section .text,"ax"
    .global __pthread_entry_stub
    .type __pthread_entry_stub, @function
__pthread_entry_stub:
    xorq %rbp, %rbp
    call __pthread_start@PLT
    ud2
    .size __pthread_entry_stub, . - __pthread_entry_stub
