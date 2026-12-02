/* kernel/selftest/fixtures/aarch64_exit_retire.S
 *
 * AArch64 EL0 fixture for SMP exit-retirement + waitpid ownership selftest.
 *
 * Parent on CPU1 forks one child:
 *   - Child sets non-zero TPIDR_EL0 and exits with 42.
 *   - Parent calls native SYS_waitpid(child_pid, &status, 0) and verifies
 *     the reaped PID and (42 << 8) exit status, then exits 0.
 *
 * Exits with 0 on pass, or 1..3 on failure.
 */

#include <uapi/syscall.h>

.macro ER_SYSCALL nr
    mov     x8, #\nr
    svc     #0
.endm

.macro ER_EXIT code
    mov     x0, #\code
    ER_SYSCALL SYS_exit
.endm

    .text
    .globl _start
    .type _start, @function
_start:
    sub     sp, sp, #16

    ER_SYSCALL SYS_fork
    cmp     x0, #0
    b.lt    .Lfail_fork
    b.eq    .Lchild

    mov     x19, x0                 /* x19 = child_pid */

    mov     x0, x19
    mov     x1, sp
    mov     x2, #0
    ER_SYSCALL SYS_waitpid
    cmp     x0, x19
    b.ne    .Lfail_wait_pid

    ldr     w9, [sp]
    mov     w10, #(42 << 8)
    cmp     w9, w10
    b.ne    .Lfail_wait_status

    ER_EXIT 0

.Lchild:
    movz    x9, #0x1234
    movk    x9, #0x5678, lsl #16
    msr     tpidr_el0, x9
    ER_EXIT 42

.Lfail_fork:
    ER_EXIT 1
.Lfail_wait_pid:
    ER_EXIT 2
.Lfail_wait_status:
    ER_EXIT 3
