# libc/arch/aarch64/pthread_entry.S — new thread entry trampoline
# Entered directly from the kernel's thread creation path with x0 = os01_tcb_t *.
# Clears x29 (FP) and x30 (LR) to terminate stack unwinds cleanly and tail-calls
# __pthread_start().

    .section .text,"ax"
    .global __pthread_entry_stub
    .type __pthread_entry_stub, @function
__pthread_entry_stub:
    mov x29, #0
    mov x30, #0
    b __pthread_start
    .size __pthread_entry_stub, . - __pthread_entry_stub
