#ifndef OS01_AARCH64_BOOT_OFFSETS_H
#define OS01_AARCH64_BOOT_OFFSETS_H

/* Integer-only shared C/assembly ABI. */
#include <config/limits.h>
#include <percpu/percpu.h>  /* pulls in PERCPU_DATA_SIZE for asm context */

#define AARCH64_BOOT_PERCPU_SIZE       48
#define AARCH64_BOOT_SELF_OFFSET       0
#define AARCH64_BOOT_CPU_ID_OFFSET     8
#define AARCH64_BOOT_MPIDR_OFFSET     16
#define AARCH64_BOOT_STACK_OFFSET     24
#define AARCH64_BOOT_ONLINE_OFFSET    32
#define AARCH64_BOOT_GO_OFFSET        36
#define AARCH64_BOOT_ENTRY_OFFSET     40
#define AARCH64_BOOT_STACK_SHIFT     12
#define AARCH64_BOOT_STACK_SIZE      0x1000
#define AARCH64_BOOT_SCTLR           (0x300c00 | (1 << 12) | (1 << 2) | 1)
#define AARCH64_BOOT_AFFINITY_MASK   0x000000ff00ffffff

/* Low-address AP boot descriptor (P4 Task 10).  Lives in .boot.data
 * (low VMA = LMA, identity mapped) and is the ONE source of boot-time
 * PAs the AP dereferences with the MMU off.  cpu_count is the capacity
 * admitted for this boot, replacing the retired AARCH64_BOOT_CAPACITY
 * compile-time alias.  All pointer fields are PHYSICAL addresses inside
 * the TTBR0 boot identity map. */
#define AARCH64_AP_DESC_CPU_COUNT_OFF    0
#define AARCH64_AP_DESC_MPIDR_TABLE_OFF  8
#define AARCH64_AP_DESC_BOOT_PERCPU_OFF  16
#define AARCH64_AP_DESC_BOOT_STACKS_OFF  24
#define AARCH64_AP_DESC_PERCPU_DATA_VA_OFF 32
#define AARCH64_AP_DESC_RUNTIME_TTBR1_OFF 40
#define AARCH64_AP_DESC_SIZE             48
#define AARCH64_BOOT_GO_WAIT          0
#define AARCH64_BOOT_GO_TEST          1
#define AARCH64_BOOT_GO_IDLE          2

/* Phase 2 #3: assembly-safe sizeof(percpu_t). The value normally comes
 * from kernel/include/percpu/percpu.h above (it is __ASSEMBLER__-safe);
 * this fallback mirrors it for include orders that predefine
 * _KERNEL_PERCPU_H. Keep both copies in sync (P3 consolidation: 216). */
#ifndef PERCPU_DATA_SIZE
#define PERCPU_DATA_SIZE  216
#endif

/* boot_context field offsets the low boot path reads from the handoff
 * (struct boot_context in core/bootinfo.h is not assembly-safe).
 * Pinned by _Static_asserts in bootinfo.h and re-pinned by
 * hosttests/cases/test_bootinfo_abi.c. */
#define BOOT_CTX_MAGIC_OFF             0
#define BOOT_CTX_FLAGS_OFF             12
#define BOOT_CTX_GRAPHICS_H_RES_OFF    24
#define BOOT_CTX_GRAPHICS_V_RES_OFF    28
#define BOOT_CTX_GRAPHICS_STRIDE_OFF   32
#define BOOT_CTX_GRAPHICS_FB_BASE_OFF  40
#define BOOT_CTX_GRAPHICS_FB_SIZE_OFF  48
#define BOOT_CTX_EARLY_CONSOLE_OFF     176
#define BOOT_CTX_EARLY_DEVBASE_OFF     184
#define BOOT_CTX_EARLY_DEVBLOCKS_OFF   192
/* Assembly-safe BOOT_CONTEXT_HAS_FRAMEBUFFER (enum in bootinfo.h). */
#define BOOT_CTX_FLAG_FRAMEBUFFER      (1 << 0)
/* Assembly-safe BOOT_CONTEXT_HAS_EARLY_MMIO (enum in bootinfo.h). */
#define BOOT_CTX_FLAG_EARLY_MMIO       (1 << 7)
#define BOOT_CTX_MAGIC                 0x4f533031

#endif
