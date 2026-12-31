#include <arch/aarch64/boot_offsets.h>

/* ──────────────────────────────────────────────────────────────────
 * Helpers exposed to high-half C code (smp.c) so it can address the
 * low-half .boot.bss storage without triggering an out-of-range
 * R_AARCH64_ADR_PREL_PG_HI21 relocation.
 *
 * Each helper returns the absolute LOW PHYSICAL address of the
 * corresponding structure in x0, which smp.c may then cast to a
 * volatile pointer.
 * ────────────────────────────────────────────────────────────────── */
.section .text, "ax"

/* x0 = cpu_id; returns that CPU's boot slot PA.  The slot table is the
 * dynamically allocated one published in aarch64_ap_boot_desc.  Slot
 * stride AARCH64_BOOT_PERCPU_SIZE = 48. */
.globl aarch64_percpu_slot_addr
aarch64_percpu_slot_addr:
    ldr     x1, =aarch64_ap_boot_desc
    movz    x2, #0xffff, lsl #48
    add     x1, x1, x2
    ldr     x1, [x1, #AARCH64_AP_DESC_BOOT_PERCPU_OFF]
    mov     x2, #AARCH64_BOOT_PERCPU_SIZE
    madd    x0, x0, x2, x1
    ret

/* Returns the low-address AP boot descriptor itself. */
.globl aarch64_ap_boot_desc_addr
aarch64_ap_boot_desc_addr:
    ldr     x0, =aarch64_ap_boot_desc
    ret

/* Returns the BSP's static boot stack top (low phys / identity VA). */
.globl aarch64_bsp_boot_stack_top_addr
aarch64_bsp_boot_stack_top_addr:
    ldr     x0, =aarch64_bsp_boot_stack
    add     x0, x0, #AARCH64_BOOT_STACK_SIZE
    ret

/* x0 = cpu_id; returns that CPU's boot stack top (low phys).
 * CPU 0 uses the dedicated BSP stack; AP stacks are the contiguous
 * 4 KiB-stride range published by the BSP. */
.globl aarch64_boot_stack_top_addr
aarch64_boot_stack_top_addr:
    cbnz    x0, 1f
    b       aarch64_bsp_boot_stack_top_addr
1:
    ldr     x1, =aarch64_ap_boot_desc
    movz    x2, #0xffff, lsl #48
    add     x1, x1, x2
    ldr     x1, [x1, #AARCH64_AP_DESC_BOOT_STACKS_OFF]
    add     x0, x1, x0, lsl #AARCH64_BOOT_STACK_SHIFT
    add     x0, x0, #AARCH64_BOOT_STACK_SIZE
    ret

/* Returns secondary_start (low phys, PSCI cpu_on entry). */
.globl secondary_start_addr
secondary_start_addr:
    ldr     x0, =secondary_start
    ret

/* Returns the pre-MMU PC-relative _start address for arch_early_init. */
.globl aarch64_boot_observed_entry
aarch64_boot_observed_entry:
    ldr     x0, =aarch64_boot_observed_entry_value
    movz    x1, #0xffff, lsl #48
    add     x0, x0, x1
    ldr     x0, [x0]
    ret

/* Returns the early-MMIO console PA parked by head.S (0 = no handoff), so
 * high-half C resolves the pre-DTB console exactly like head.S and the
 * early vectors do. */
.globl aarch64_boot_early_console_pa
aarch64_boot_early_console_pa:
    ldr     x0, =aarch64_boot_early_mmio_console
    movz    x1, #0xffff, lsl #48
    add     x0, x0, x1
    ldr     x0, [x0]
    ret

.globl aarch64_boot_console_firmware_configured
aarch64_boot_console_firmware_configured:
    ldr     x0, =aarch64_boot_early_mmio_flags
    movz    x1, #0xffff, lsl #48
    add     x0, x0, x1
    ldr     w0, [x0]
    ubfx    x0, x0, #8, #1
    ret

.globl aarch64_boot_page_tables_addr
aarch64_boot_page_tables_addr:
    ldr     x0, =boot_page_tables
    ret

.globl aarch64_boot_page_tables_end_addr
aarch64_boot_page_tables_end_addr:
    ldr     x0, =boot_page_tables_end
    ret

/* Returns _boot_start (low physical LMA of the kernel image). High-half
 * C cannot take the address directly because adrp+add cannot span the
 * ~2^48 gap to the low physical linker symbol; the ldr literal pool
 * stays within +/-1 MiB of the PC and is link-time resolved. */
.globl aarch64_boot_image_start_addr
aarch64_boot_image_start_addr:
    ldr     x0, =_boot_start
    ret

/* Returns _kernel_lma_end (low physical LMA just past the kernel
 * image). Same rationale as aarch64_boot_image_start_addr. */
.globl aarch64_kernel_lma_end_addr
aarch64_kernel_lma_end_addr:
    ldr     x0, =_kernel_lma_end
    ret

.globl aarch64_runtime_root_address
aarch64_runtime_root_address:
    ldr x0, =runtime_ttbr1_pa
    ret
.globl aarch64_probe_pa_address
aarch64_probe_pa_address:
    ldr x0, =pt_probe_pa
    ret
.globl aarch64_probe_expected_address
aarch64_probe_expected_address:
    ldr x0, =pt_probe_expected
    ret
