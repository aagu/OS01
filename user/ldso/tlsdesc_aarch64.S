/*
 * user/ldso/tlsdesc_aarch64.S — AArch64 TLSDESC trampolines for /lib/ld.so.
 *
 * Linked ONLY into $(INTERP_LDSO_ELF) on aarch64 (never into interp_entry.S,
 * which is shared with standalone probe fixtures).
 *
 * AArch64 TLSDESC ABI:
 *   Input:     x0 = pointer to 16-byte GOT TLSDESC pair { resolver_fn, arg }
 *   Output:    x0 = signed TP-relative offset (caller adds tpidr_el0)
 *   Preserved: all registers except x0 and NZCV.
 *   ldso.o is compiled with -mgeneral-regs-only on aarch64 so
 *   ldso_tlsdesc_dynamic_c never touches SIMD/FP registers q0..q31.
 */

    .text
    .balign 16
    .global __ldso_tlsdesc_static
    .type __ldso_tlsdesc_static, %function
__ldso_tlsdesc_static:
    ldr x0, [x0, #8]
    ret
    .size __ldso_tlsdesc_static, . - __ldso_tlsdesc_static

    .balign 16
    .global __ldso_tlsdesc_dynamic
    .type __ldso_tlsdesc_dynamic, %function
__ldso_tlsdesc_dynamic:
    stp x29, x30, [sp, #-160]!
    mov x29, sp
    stp x1,  x2,  [sp, #16]
    stp x3,  x4,  [sp, #32]
    stp x5,  x6,  [sp, #48]
    stp x7,  x8,  [sp, #64]
    stp x9,  x10, [sp, #80]
    stp x11, x12, [sp, #96]
    stp x13, x14, [sp, #112]
    stp x15, x16, [sp, #128]
    stp x17, x18, [sp, #144]

    bl ldso_tlsdesc_dynamic_c

    ldp x17, x18, [sp, #144]
    ldp x15, x16, [sp, #128]
    ldp x13, x14, [sp, #112]
    ldp x11, x12, [sp, #96]
    ldp x9,  x10, [sp, #80]
    ldp x7,  x8,  [sp, #64]
    ldp x5,  x6,  [sp, #48]
    ldp x3,  x4,  [sp, #32]
    ldp x1,  x2,  [sp, #16]
    ldp x29, x30, [sp], #160
    ret
    .size __ldso_tlsdesc_dynamic, . - __ldso_tlsdesc_dynamic
