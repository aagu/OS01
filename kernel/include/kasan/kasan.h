// kernel/include/kasan/kasan.h — KASan runtime ABI (clang kernel-address)
//
// Architecture-neutral runtime ABI: shadow byte vocabulary, allocator
// hooks, mapping hook, report path.  The shadow geometry (offset
// constant, window indices, phase-1 sizes) is ARCHITECTURE state and
// lives in <arch/kasan.h>, which this header pulls in — with
// -fsanitize=kernel-address clang emits inline shadow checks of the form
//     shadow = (addr >> 3) + KASAN_SHADOW_OFFSET
// and the constant there MUST match the build's -asan-mapping-offset (if
// any).  Changing one without the other breaks every check.
//
// ⚠ Shadow memory must only be touched from uninstrumented code: any
// load/store in an instrumented TU is itself shadow-checked, and the shadow
// of the shadow window is unmapped — an instrumented shadow access would
// page-fault before the check even completes.  All shadow-touching helpers
// therefore live in kernel/kasan/kasan.c and the arch
// kernel/arch/<arch>/memory/kasan_shadow.c, which kernel/Makefile's
// exclusion manifest compiles with the enabled checks turned off.
//
// Two-phase shadow (both arches, shapes differ per arch):
//   1. head.S static tables map the shadow window to read-only pages all
//      pointing at one reserved zero frame — every check passes until the
//      kernel installs real shadow.
//   2. kasan_shadow_install() (called from the arch boot memory path once
//      the direct map is up) builds real per-frame shadow off-line and
//      swaps it in atomically, then flushes TLBs.  Poisoning (slab hooks)
//      only starts after that.
#ifndef _KERNEL_KASAN_H
#define _KERNEL_KASAN_H

#include <stdint.h>
#include <arch/kasan.h>

struct boot_context;

#ifdef __cplusplus
extern "C" {
#endif

// Shadow byte vocabulary (compiler-rt kasan values; arch-neutral encoding).
#define KASAN_SHADOW_VALID        0x00
#define KASAN_SHADOW_PARTIAL_MAX  0x07
#define KASAN_SHADOW_STACK_MID    0xf2
#define KASAN_SHADOW_STACK_RIGHT  0xf3
#define KASAN_SHADOW_STACK        0xf8
#define KASAN_SHADOW_ALLOCA_LEFT  0xca
#define KASAN_SHADOW_ALLOCA_RIGHT 0xcb
#define KASAN_SHADOW_HEAP_LEFT    0xfa
#define KASAN_SHADOW_HEAP_FREED   0xfb
#define KASAN_SHADOW_HEAP_RIGHT   0xfc
#define KASAN_SHADOW_GLOBAL_RIGHT 0xf9

#ifdef OS01_KASAN

// Slab hooks — called from kernel/memory/slab.c only.  req_size is the
// caller's requested size; cache_size is the owning kmalloc cache's object
// size (kmalloc_cache_size[i].size).  kmalloc: unpoison [ptr, ptr+req),
// redzone [ptr+req, ptr+cache).  kfree: poison the whole object 0xfb.
void kasan_kmalloc(void *ptr, unsigned long req_size, unsigned long cache_size);
void kasan_kfree(void *ptr, unsigned long cache_size);

// Whole-page unpoison when a page-size slab frame returns to the PMM (the
// shadow of reused RAM must read 0 or every later user of the frame
// trips on stale 0xfb).
void kasan_kunpoison_page(void *va);

// Phase-2 real shadow installation (arch/<arch>/memory/kasan_shadow.c).
// bootctx supplies the framebuffer / early-MMIO physical spans instrumented
// code writes through.
void kasan_shadow_install(const struct boot_context *bootctx);

// Arms the slab poison hooks once the real shadow is live (called by
// kasan_shadow_install after the TLB flush).
void kasan_poison_arm(void);

// Runtime mapping hooks:
// kasan_shadow_prepare: called from arch mapping paths BEFORE publishing
// a kernel leaf PTE/PMD.  Returns 0 on success, -EINVAL on invalid range
// or unsupported window, -ENOMEM on shadow page/table allocation failure.
int kasan_shadow_prepare(uintptr_t va, unsigned long size);

// kasan_shadow_release: zero only the shadow bytes covering [va, va + size)
// after the target mapping has been torn down and TLB-synchronized.
void kasan_shadow_release(uintptr_t va, unsigned long size);

// kasan_stack_release: clear stack/alloca redzones over [base, base + size)
// after leaving the stack and before freeing or reusing it.
void kasan_stack_release(uintptr_t base, unsigned long size);

// Uninstrumented shadow inspection helpers for the alloca stack probe.
int kasan_verify_alloca_shadow(uintptr_t addr, unsigned long size);
int kasan_verify_shadow_zero(uintptr_t addr, unsigned long size);

// Register compiler-emitted global redzones (.init_array.1) after the
// writable shadow is installed and before kasan_poison_arm().
void kasan_register_image_globals(void);

#ifdef OS01_HOST_TEST
void kasan_shadow_mark_installed_for_test(void);
void kasan_globals_set_image_bounds_for_test(uintptr_t lo, uintptr_t hi);
#endif

// Report path — also used by the sanitizer probe fixture.  Always fatal.
void kasan_report_access(unsigned long addr, unsigned long size, int is_write);

#else /* !OS01_KASAN — byte-identical no-ops for the normal build */

static inline void kasan_kmalloc(void *ptr, unsigned long req_size,
                                 unsigned long cache_size)
{
    (void)ptr; (void)req_size; (void)cache_size;
}
static inline void kasan_kfree(void *ptr, unsigned long cache_size)
{
    (void)ptr; (void)cache_size;
}
static inline void kasan_kunpoison_page(void *va)
{
    (void)va;
}
static inline void kasan_shadow_install(const struct boot_context *bootctx)
{
    (void)bootctx;
}
static inline int kasan_shadow_prepare(uintptr_t va, unsigned long size)
{
    (void)va; (void)size;
    return 0;
}
static inline void kasan_shadow_release(uintptr_t va, unsigned long size)
{
    (void)va; (void)size;
}
static inline void kasan_stack_release(uintptr_t base, unsigned long size)
{
    (void)base; (void)size;
}
static inline void kasan_register_image_globals(void)
{
}

#endif /* OS01_KASAN */

#ifdef __cplusplus
}
#endif

#endif /* _KERNEL_KASAN_H */
