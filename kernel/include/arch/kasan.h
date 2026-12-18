// kernel/include/arch/kasan.h — per-architecture KASan contract
//
// Everything here is dictated by the architecture's address-space layout
// and the compiler's kernel-address mapping for it; the architecture-
// neutral runtime ABI lives in <kasan/kasan.h>.  With
// -fsanitize=kernel-address clang emits inline shadow checks of the form
//     shadow = (addr >> 3) + KASAN_SHADOW_OFFSET
// so the offset below and the -mllvm -asan-mapping-offset the build may
// pass MUST be one constant pair.  Changing the constant here WITHOUT a
// matching build flag (or vice versa) breaks every check.
//
// ⚠ Shadow memory must only be touched from uninstrumented code (the
// shadow of the shadow window is unmapped) — see <kasan/kasan.h>.
//
// Architecture split (2026-12-18 follow-up plan): the page-table shape,
// the install/diagnostic entry points and the page-size-derived spans are
// architecture state.  kernel/arch/<arch>/memory/kasan_shadow.c owns them;
// kernel/kasan/kasan.c only calls arch_kasan_dump_shadow().

#ifndef _ARCH_KASAN_H
#define _ARCH_KASAN_H

#include <stdint.h>
#include <arch/mmu.h>            /* ARCH_PAGE_OFFSET (aarch64 VA base) */

#ifdef __cplusplus
extern "C" {
#endif

#ifdef __x86_64__

// Shadow translation constant — MUST match clang's kernel-address mapping
// for the retargeted x86_64-unknown-linux-gnu triple (probe-verified: the
// emitted IR carries exactly this constant with no -asan-mapping-offset).
#ifndef KASAN_SHADOW_OFFSET
#define KASAN_SHADOW_OFFSET 0xdffffc0000000000UL
#endif

// Kernel direct-map band base (same value as ARCH_PAGE_OFFSET; spelled
// locally so this header works in host tests without arch includes).
#ifndef KASAN_KERNEL_VA_BASE
#define KASAN_KERNEL_VA_BASE 0xffff800000000000UL
#endif

// Shadow VA of the direct-map base = start of the shadow window.
#ifndef KASAN_SHADOW_BASE
#define KASAN_SHADOW_BASE ((KASAN_KERNEL_VA_BASE >> 3) + KASAN_SHADOW_OFFSET)
#endif

// PML4 slot holding the shadow window: KASAN_SHADOW_BASE >> 39 & 511 = 472.
#ifndef KASAN_SHADOW_PML4_INDEX
#define KASAN_SHADOW_PML4_INDEX ((KASAN_SHADOW_BASE >> 39) & 511)
#endif

// head.S phase-1 static window: 1 GiB of shadow VAs (= 8 GiB of kernel VA
// space) covered by two static page directories.  KASan builds support
// physical spans <= 8 GiB; kasan_shadow_install() refuses past that bound.
#define KASAN_PHASE1_SHADOW_BYTES 0x40000000UL

// Framebuffer bands instrumented code writes through (printk console and
// panic rendering).  The early window is a fixed PA band inside the
// direct-map band; the remapped window is its own PML4 slot whose shadow
// gets a second chain at install time.  16 MiB covers every QEMU VBE mode
// the build supports.
#define KASAN_FB_EARLY_PA       0x3F000000UL   /* VIRT_FRAMEBUFFER_EARLY pa */
#define KASAN_FB_EARLY_BYTES    0x01000000UL
#define KASAN_FB_OFFSET_VA      0xFFFF900000000000UL
#define KASAN_FB_OFFSET_BYTES   0x01000000UL
#ifndef KASAN_FB_PML4_INDEX
#define KASAN_FB_PML4_INDEX     476            /* slot of shadow(KASAN_FB_OFFSET_VA) = 0xffffee0000000000 */
#endif

// Reserved 2 MiB zero frame (inside the kernel image via head.S .org) that
// every phase-1 shadow PDE points at.
#define KASAN_ZERO_FRAME_PA 0x200000UL

#elif defined(__aarch64__)

// aarch64 (QEMU virt, single-check builds — see the build boundary):
// clang's DEFAULT kernel-address offset for this triple is 1<<36, which
// maps our kernel-half VAs (top bits 0xffff) to NON-canonical shadow VAs.
// The build must therefore pass -mllvm -asan-mapping-offset=<constant>
// and the runtime uses the same constant.  The value below is the Linux
// arm64 mapping: shadow(VA) stays inside the canonical top half for every
// kernel VA (shadow(0xffff000000000000) = 0xfffffa0000000000).
#define KASAN_SHADOW_OFFSET 0xdffffc0000000000UL

// Kernel VA base follows the architecture page layout facade.
#define KASAN_KERNEL_VA_BASE ARCH_PAGE_OFFSET

// Shadow VA of the kernel VA base = start of the shadow window.
#define KASAN_SHADOW_BASE ((KASAN_KERNEL_VA_BASE >> 3) + KASAN_SHADOW_OFFSET)

#else
#error "Unsupported architecture"
#endif

// Arch diagnostic callback: on a report, dump whichever architecture
// state identifies the shadow mapping (x86: the shadow VA's kernel_map
// page-table walk, the backing physical frame and the neighbouring
// shadow bytes).  Runs from the fatal report path only.
struct boot_context;
void arch_kasan_dump_shadow(uintptr_t va);
int arch_kasan_shadow_mapped(uintptr_t va, unsigned long size);
void arch_kasan_image_bounds(uintptr_t *lo, uintptr_t *hi);

#ifdef __cplusplus
}
#endif

#endif /* _ARCH_KASAN_H */
