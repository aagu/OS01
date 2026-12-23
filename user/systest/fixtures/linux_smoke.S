/* Freestanding static Linux x86_64 ELF smoke fixture (M3).
 * Embeds NT_GNU_ABI_TAG (Linux 5.15.0) in .note.ABI-tag -> PT_NOTE so OS01
 * activates PF_LINUX_ABI via PT_NOTE without touching PT_INTERP. */

.section .note.ABI-tag, "a", @note
.p2align 2
    .long 4                 /* n_namesz: "GNU\0" */
    .long 16                /* n_descsz: 4 x uint32_t */
    .long 1                 /* n_type: NT_GNU_ABI_TAG */
    .asciz "GNU"
    .long 0                 /* ELF_NOTE_OS_LINUX */
    .long 5                 /* Linux major */
    .long 15                /* Linux minor */
    .long 0                 /* Linux patch */

.section .text.start, "ax", @progbits
.globl _start
.type _start, @function
_start:
    /* Align stack to 16 bytes before C call (System V AMD64 ABI) */
    andq $-16, %rsp
    call linux_smoke_main

    /* exit_group(status) via Linux x86_64 syscall 231 */
    movq %rax, %rdi
    movq $231, %rax
    syscall
    hlt
.size _start, . - _start
