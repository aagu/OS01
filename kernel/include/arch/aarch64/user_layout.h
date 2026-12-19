#ifndef _ARCH_AARCH64_USER_LAYOUT_H
#define _ARCH_AARCH64_USER_LAYOUT_H

/*
 * AArch64 runtime user-VA layout and ASLR window constants.
 */

#include <stdint.h>
#include <arch/aarch64/mmu.h>
#include <arch/aarch64/user_image.h>

#define AARCH64_USER_MMAP_FLOOR UINT64_C(0x40000000)

/*
 * User stack ASLR window: 16-bit 4 KiB-aligned slots in
 * [0x20400000, 0x30400000). Keeps at least one 4 KiB guard page above
 * USER_VM_HEAP_LIMIT (0x203ff000) and stays strictly below
 * USER_VM_MMAP_BASE (0x40000000) even with AARCH64_PRODUCT_STACK_PAGES.
 */
#define AARCH64_USER_STACK_RND_BASE AARCH64_USER_STACK_BASE
#define AARCH64_USER_STACK_RND_BITS 16U
#define AARCH64_USER_STACK_RND_SPAN (UINT64_C(1) << (AARCH64_USER_STACK_RND_BITS + 12U))
#define AARCH64_USER_STACK_RND_END  (AARCH64_USER_STACK_RND_BASE + AARCH64_USER_STACK_RND_SPAN)

/*
 * User mmap_base ASLR window: 28-bit 4 KiB-aligned slots in
 * [0x0000400000000000, 0x0000410000000000), well above USER_VM_MMAP_BASE
 * and strictly below AARCH64_USER_LIMIT (1ULL << 48).
 */
#define AARCH64_USER_MMAP_RND_BASE  UINT64_C(0x0000400000000000)
#define AARCH64_USER_MMAP_RND_BITS  28U
#define AARCH64_USER_MMAP_RND_SPAN  (UINT64_C(1) << (AARCH64_USER_MMAP_RND_BITS + 12U))
#define AARCH64_USER_MMAP_RND_END   (AARCH64_USER_MMAP_RND_BASE + AARCH64_USER_MMAP_RND_SPAN)

/* Static PIE load window (16-bit 4 KiB-aligned bias below heap limit) */
#define AARCH64_USER_PIE_LINK_END   UINT64_C(0x02000000)
#define AARCH64_USER_PIE_BIAS_BASE  UINT64_C(0x00400000)
#define AARCH64_USER_PIE_BIAS_BITS  16U
#define AARCH64_USER_PIE_BIAS_SPAN  (UINT64_C(1) << (AARCH64_USER_PIE_BIAS_BITS + 12U))
#define AARCH64_USER_PIE_BIAS_END   (AARCH64_USER_PIE_BIAS_BASE + AARCH64_USER_PIE_BIAS_SPAN)
#define AARCH64_USER_PIE_MAX_END    (AARCH64_USER_PIE_BIAS_END - UINT64_C(0x1000) + AARCH64_USER_PIE_LINK_END)

/*
 * ELF interpreter (ld.so) load window: a dedicated 64 MiB window of
 * 4 KiB slots above the randomized stack window and below
 * AARCH64_USER_MMAP_FLOOR.  The main PIE window lives inside the
 * future brk heap range [main_end, USER_VM_HEAP_LIMIT); placing an
 * interpreter there lets heap growth collide with its RO/RX leaves,
 * so the interpreter gets its own disjoint window.
 */
#define AARCH64_USER_INTERP_BIAS_BASE UINT64_C(0x31000000)
#define AARCH64_USER_INTERP_BIAS_BITS 14U
#define AARCH64_USER_INTERP_BIAS_SPAN (UINT64_C(1) << (AARCH64_USER_INTERP_BIAS_BITS + 12U))
#define AARCH64_USER_INTERP_BIAS_END  (AARCH64_USER_INTERP_BIAS_BASE + AARCH64_USER_INTERP_BIAS_SPAN)

#endif /* _ARCH_AARCH64_USER_LAYOUT_H */
