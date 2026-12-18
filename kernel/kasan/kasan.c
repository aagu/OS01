// kernel/kasan/kasan.c — KASan runtime: poison helpers + report handlers
//
// Compiled WITHOUT instrumentation (object-specific rule in kernel/Makefile):
// every load/store here touches shadow memory, and an instrumented shadow
// access would page-fault (the shadow of the shadow window is unmapped).
// See kernel/include/kasan/kasan.h for the geometry contract.
//
// Handlers implement the clang kernel-address runtime ABI (probe-verified
// against clang 23.1.5, -O2, -mllvm -asan-globals=0):
//   __asan_report_{load,store}{1,2,4,8,16}{,_noabort}
//   __asan_report_{load,store}_n[_noabort]   (unusual sizes / misaligned)
//   __asan_handle_no_return                  (stack unpoison before noreturn)
//   __asan_alloca_poison / __asan_allocas_unpoison (dynamic allocas)
// Every report is fatal: log_err with the shadow-byte classification, then
// kpanic (the fatal path's exception trace then shows the backtrace).

#include <kasan/kasan.h>

#ifdef OS01_KASAN
// Everything below touches shadow memory and must only exist in
// instrumented builds; outside OS01_KASAN the file compiles to an empty
// TU so a stray compilation can never conflict with the header's
// static-inline no-op hooks.

#include <log/log.h>
#include <core/panic.h>
#include <memory/pmm.h>          /* PAGE_2M_SIZE (page-size clear span) */
#include <stddef.h>
#include <string.h>              /* memset for the set_shadow family */

// ── shadow translation ───────────────────────────────────────

static inline unsigned char *kasan_shadow_byte(unsigned long va)
{
    return (unsigned char *)((va >> 3) + KASAN_SHADOW_OFFSET);
}

// Poison gate: slab hooks stay no-ops until kasan_shadow_install() swaps
// the real writable shadow in.  Before that the shadow window is the
// phase-1 read-only zero frame — poison writes would #PF (and a shared
// writable frame would corrupt every other VA's shadow bytes instead).
// Pre-install allocations therefore stay unpoisoned (shadow reads 0 = all
// valid): no false positives, no lost post-install coverage.
static int kasan_poison_ready;

// Armed by kasan_shadow_install() after the real writable shadow is live.
void kasan_poison_arm(void)
{
    kasan_poison_ready = 1;
}

// ── poison helpers ───────────────────────────────────────────
//
// Granule model: shadow byte n in [1,7] means the first n bytes of the
// 8-byte granule are valid; 0 = fully valid; the poison values (0xfa/0xfb/
// 0xfc/0xf8/...) mean nothing in the granule is valid.  All heap call shapes
// are granule-aligned by construction (slab objects sit at cache_size
// stride from a 2 MiB-aligned slab base), so the helpers below only handle
// whole granules plus one exact partial tail for the requested-size case.

static void kasan_poison_aligned(unsigned long addr, unsigned long size,
                                 unsigned char value)
{
    unsigned long end = addr + size;
    while (addr + 8 <= end) {
        *kasan_shadow_byte(addr) = value;
        addr += 8;
    }
    if (addr < end)
        *kasan_shadow_byte(addr) = value; // callers keep size granule-aligned
}

// Unpoison a payload whose base is granule-aligned; the tail granule keeps
// `size & 7` valid bytes (0 → fully valid).
static void kasan_unpoison_payload(unsigned long addr, unsigned long size)
{
    unsigned long end = addr + size;
    while (addr + 8 <= end) {
        *kasan_shadow_byte(addr) = KASAN_SHADOW_VALID;
        addr += 8;
    }
    if (addr < end)
        *kasan_shadow_byte(addr) = (unsigned char)(end - addr);
}

void kasan_kmalloc(void *ptr, unsigned long req_size, unsigned long cache_size)
{
    unsigned long base = (unsigned long)ptr;

    if (!kasan_poison_ready)
        return;
    if (cache_size == 0 || cache_size < req_size)
        return; // unexpected cache geometry — never poison speculatively

    // Payload valid up to the exact requested size (partial tail granule
    // expresses req_size & 7); the boundary granule byte is exactly the
    // "first (req & 7) bytes valid" state the redzone must preserve.
    kasan_unpoison_payload(base, req_size);

    // Redzone between requested size and cache object size, starting at
    // the first fully-poisonable granule after the payload.
    unsigned long red_start = (base + req_size + 7UL) & ~7UL;
    if (base + cache_size > red_start)
        kasan_poison_aligned(red_start, base + cache_size - red_start,
                             KASAN_SHADOW_HEAP_RIGHT);
}

void kasan_kfree(void *ptr, unsigned long cache_size)
{
    if (!kasan_poison_ready || cache_size == 0)
        return;
    kasan_poison_aligned((unsigned long)ptr, cache_size,
                         KASAN_SHADOW_HEAP_FREED);
}

void kasan_kunpoison_page(void *va)
{
    // A whole page-size frame is granule aligned — straight 0 sweep.
    kasan_poison_aligned((unsigned long)va, PAGE_2M_SIZE, KASAN_SHADOW_VALID);
}

// ── report path ──────────────────────────────────────────────

static const char *kasan_classify(unsigned char shadow)
{
    switch (shadow) {
    case KASAN_SHADOW_HEAP_LEFT:
        return "heap left redzone (before object)";
    case KASAN_SHADOW_HEAP_FREED:
        return "freed heap object (use-after-free)";
    case KASAN_SHADOW_HEAP_RIGHT:
        return "heap redzone (past requested size)";
    case KASAN_SHADOW_STACK:
    case KASAN_SHADOW_STACK_MID:
    case KASAN_SHADOW_STACK_RIGHT:
    case KASAN_SHADOW_ALLOCA_LEFT:
    case KASAN_SHADOW_ALLOCA_RIGHT:
        return "stack/alloca redzone";
    case KASAN_SHADOW_GLOBAL_RIGHT:
        return "global redzone (past object end)";
    default:
        if (shadow >= 1 && shadow <= KASAN_SHADOW_PARTIAL_MAX)
            return "partial granule (past valid bytes)";
        return "invalid shadow state";
    }
}

void kasan_report_access(unsigned long addr, unsigned long size, int is_write)
{
    unsigned char shadow = *kasan_shadow_byte(addr);
    log_err("kasan: %s of %lu byte(s) at %#lx: shadow=%#02x (%s)\n",
            is_write ? "WRITE" : "READ", size, addr, shadow,
            kasan_classify(shadow));
    // Architecture diagnostic: page-table walk, backing frame and
    // neighbouring shadow bytes — identifies who poisoned the page.
    arch_kasan_dump_shadow(addr);
    kpanic("kasan: invalid memory access detected\n");
}

// ── handler ABI ──────────────────────────────────────────────
// The inline checks call the _noabort spelling (kernel mode is recoverable
// by default and -fno-sanitize-recover=kernel-address is driver-rejected);
// the plain spellings are aliases so an abort-style build links unchanged.

#define KASAN_REPORT_FIXED(name, size, is_write)                            \
    void __asan_report_##name(unsigned long addr)                           \
    {                                                                       \
        kasan_report_access(addr, (size), (is_write));                      \
    }

KASAN_REPORT_FIXED(load1_noabort,  1, 0)
KASAN_REPORT_FIXED(load2_noabort,  2, 0)
KASAN_REPORT_FIXED(load4_noabort,  4, 0)
KASAN_REPORT_FIXED(load8_noabort,  8, 0)
KASAN_REPORT_FIXED(load16_noabort, 16, 0)
KASAN_REPORT_FIXED(store1_noabort,  1, 1)
KASAN_REPORT_FIXED(store2_noabort,  2, 1)
KASAN_REPORT_FIXED(store4_noabort,  4, 1)
KASAN_REPORT_FIXED(store8_noabort,  8, 1)
KASAN_REPORT_FIXED(store16_noabort, 16, 1)

KASAN_REPORT_FIXED(load1,  1, 0)
KASAN_REPORT_FIXED(load2,  2, 0)
KASAN_REPORT_FIXED(load4,  4, 0)
KASAN_REPORT_FIXED(load8,  8, 0)
KASAN_REPORT_FIXED(load16, 16, 0)
KASAN_REPORT_FIXED(store1,  1, 1)
KASAN_REPORT_FIXED(store2,  2, 1)
KASAN_REPORT_FIXED(store4,  4, 1)
KASAN_REPORT_FIXED(store8,  8, 1)
KASAN_REPORT_FIXED(store16, 16, 1)

void __asan_report_load_n_noabort(unsigned long addr, unsigned long size)
{
    kasan_report_access(addr, size, 0);
}

void __asan_report_store_n_noabort(unsigned long addr, unsigned long size)
{
    kasan_report_access(addr, size, 1);
}

void __asan_report_load_n(unsigned long addr, unsigned long size)
{
    kasan_report_access(addr, size, 0);
}

void __asan_report_store_n(unsigned long addr, unsigned long size)
{
    kasan_report_access(addr, size, 1);
}

// Emitted before noreturn calls: unpoison the current frame's stack
// redzones.  The kernel does not use fake stacks (detect_stack_use_after_
// return off by default), so the real shadow stays valid — a no-op.
void __asan_handle_no_return(void)
{
}

// Dynamic allocas (VLAs): poison the left/right redzones and unpoison the
// active payload including its partial tail granule.
void __asan_alloca_poison(unsigned long addr, unsigned long size)
{
    // Left redzone: 32 bytes before the (32-aligned) VLA.
    if (addr >= 32)
        kasan_poison_aligned(addr - 32, 32, KASAN_SHADOW_ALLOCA_LEFT);
    // Active payload: 0 for full granules, (size & 7) for partial tail granule.
    kasan_unpoison_payload(addr, size);
    // Right redzone: from the first granule past the end, padded to 32-byte
    // alignment plus 32 bytes of right redzone.
    unsigned long end = addr + size;
    unsigned long right = (end + 7UL) & ~7UL;
    unsigned long right_end = ((end + 31UL) & ~31UL) + 32UL;
    kasan_poison_aligned(right, right_end - right, KASAN_SHADOW_ALLOCA_RIGHT);
}

void __asan_allocas_unpoison(unsigned long top, unsigned long bottom)
{
    if (bottom > top)
        kasan_poison_aligned(top, (bottom - top + 7UL) & ~7UL,
                             KASAN_SHADOW_VALID);
}

void kasan_stack_release(uintptr_t base, unsigned long size)
{
    if (!kasan_poison_ready || base == 0 || size == 0)
        return;
    kasan_shadow_release(base, size);
}

int kasan_verify_alloca_shadow(uintptr_t addr, unsigned long size)
{
    if (addr < 32 || size == 0)
        return -1;
    for (unsigned long off = 0; off < 32; off += 8) {
        if (*kasan_shadow_byte(addr - 32 + off) != KASAN_SHADOW_ALLOCA_LEFT)
            return -1;
    }
    unsigned long tail_addr = addr + ((size - 1UL) & ~7UL);
    unsigned char expected_tail = (unsigned char)(size & 7UL);
    if (*kasan_shadow_byte(tail_addr) != expected_tail)
        return -1;
    unsigned long right = (addr + size + 7UL) & ~7UL;
    if (*kasan_shadow_byte(right) != KASAN_SHADOW_ALLOCA_RIGHT)
        return -1;
    return 0;
}

int kasan_verify_shadow_zero(uintptr_t addr, unsigned long size)
{
    if (addr == 0 || size == 0)
        return -1;
    unsigned long cur = addr & ~7UL;
    unsigned long end = (addr + size + 7UL) & ~7UL;
    while (cur < end) {
        if (*kasan_shadow_byte(cur) != KASAN_SHADOW_VALID)
            return -1;
        cur += 8;
    }
    return 0;
}

// ── fast constant poisoning ──────────────────────────────────
// For larger stack frames clang emits calls to __asan_set_shadow_<pat>
// instead of inline stores: the arguments are the ALREADY-TRANSLATED
// shadow address and a size in shadow bytes, so the handler is a raw
// memset with the pattern byte (compiler-rt asan_poisoning.cpp).

#define KASAN_SET_SHADOW_FUNC(name, byte)                                   \
    void __asan_set_shadow_##name(unsigned long addr, unsigned long size)   \
    {                                                                       \
        memset((void *)addr, (byte), size);                                 \
    }

KASAN_SET_SHADOW_FUNC(00, 0x00)
KASAN_SET_SHADOW_FUNC(f1, 0xf1)
KASAN_SET_SHADOW_FUNC(f2, 0xf2)
KASAN_SET_SHADOW_FUNC(f3, 0xf3)
KASAN_SET_SHADOW_FUNC(f5, 0xf5)
KASAN_SET_SHADOW_FUNC(f8, 0xf8)
KASAN_SET_SHADOW_FUNC(ca, 0xca)
KASAN_SET_SHADOW_FUNC(cb, 0xcb)

#endif /* OS01_KASAN */
