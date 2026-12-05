/*
 * interp_entry.S — entry stub for /lib/ld.so and the PT_INTERP acceptance probes.
 *
 * The SysV initial stack pointer (argc/argv/envp/auxv) is handed to
 * the freestanding C entry verbatim; it never returns (ld.so jumps to
 * the main image's AT_ENTRY, the main-image probes exit through the
 * raw exit syscall), but a defensive exit+halt closes the path.
 */
    .text
    .globl _start
    .type _start, @function
_start:
#if defined(__aarch64__)
    mov x0, sp
    and x1, x0, #-16
    mov sp, x1
    bl interp_probe_main
    mov w8, #2                  /* SYS_exit */
    mov x0, #90
    svc #0
1:  b 1b
#else
    movq %rsp, %rdi
    andq $-16, %rsp
    call interp_probe_main
    movq $2, %rax              /* SYS_exit */
    movq $90, %rdi
    int $0x80
1:  hlt
    jmp 1b
#endif
    .size _start, . - _start
