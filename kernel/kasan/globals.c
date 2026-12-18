// kernel/kasan/globals.c — KASan global redzone registration
//
// Compiled WITHOUT instrumentation (SAN_RUNTIME_LIST in sanitizer-exclude.mk).
// Invoked once from kasan_shadow_install() after the writable shadow is live
// and before kasan_poison_arm().

#include <kasan/kasan.h>

#ifdef OS01_KASAN

#include <arch/kasan.h>
#include <core/panic.h>
#include <log/log.h>
#include <limits.h>
#include <stddef.h>
#include <stdint.h>

// Clang kernel-address global descriptor (8 x i64 = 64 bytes).
struct kasan_global {
    uintptr_t beg;
    uintptr_t size;
    uintptr_t size_with_redzone;
    uintptr_t name;
    uintptr_t module_name;
    uintptr_t has_dynamic_init;
    uintptr_t location;
    uintptr_t odr_indicator;
};

_Static_assert(sizeof(struct kasan_global) == 64,
               "kasan_global ABI must match clang 64-byte descriptor");

#ifdef OS01_HOST_TEST
static uintptr_t g_test_image_lo;
static uintptr_t g_test_image_hi;

void kasan_globals_set_image_bounds_for_test(uintptr_t lo, uintptr_t hi)
{
    g_test_image_lo = lo;
    g_test_image_hi = hi;
}

static void kasan_image_bounds(uintptr_t *lo, uintptr_t *hi)
{
    *lo = g_test_image_lo;
    *hi = g_test_image_hi;
}
#elif defined(__aarch64__)
extern char _text_start[];
extern char _kernel_end[];

static void kasan_image_bounds(uintptr_t *lo, uintptr_t *hi)
{
    *lo = (uintptr_t)_text_start;
    *hi = (uintptr_t)_kernel_end;
}
#else
extern char _text[];
extern char _end[];

static void kasan_image_bounds(uintptr_t *lo, uintptr_t *hi)
{
    *lo = (uintptr_t)_text;
    *hi = (uintptr_t)_end;
}
#endif

static inline unsigned char *kasan_global_shadow_byte(uintptr_t va)
{
    return (unsigned char *)((va >> 3) + KASAN_SHADOW_OFFSET);
}

static void kasan_poison_global(const struct kasan_global *g)
{
    uintptr_t addr = g->beg;
    uintptr_t end = g->beg + g->size;
    while (addr + 8 <= end) {
        *kasan_global_shadow_byte(addr) = KASAN_SHADOW_VALID;
        addr += 8;
    }
    if (addr < end)
        *kasan_global_shadow_byte(addr) = (unsigned char)(end - addr);

    uintptr_t red_start = (g->beg + g->size + 7UL) & ~7UL;
    uintptr_t red_end = g->beg + g->size_with_redzone;
    while (red_start < red_end) {
        *kasan_global_shadow_byte(red_start) = KASAN_SHADOW_GLOBAL_RIGHT;
        red_start += 8;
    }
}

void __asan_register_globals(void *table, unsigned long count)
{
    if (count == 0)
        return;

    uintptr_t img_lo = 0;
    uintptr_t img_hi = 0;
    kasan_image_bounds(&img_lo, &img_hi);

    if (table == NULL || ((uintptr_t)table & 7UL) != 0)
        kpanic("kasan: invalid global descriptor table=%#lx\n",
               (unsigned long)(uintptr_t)table);

    if (count > ULONG_MAX / sizeof(struct kasan_global))
        kpanic("kasan: global descriptor count overflow (%lu)\n", count);

    unsigned long table_bytes = count * sizeof(struct kasan_global);
    uintptr_t tbl_start = (uintptr_t)table;
    if (tbl_start > UINTPTR_MAX - table_bytes)
        kpanic("kasan: global descriptor table address overflow\n");

    uintptr_t tbl_end = tbl_start + table_bytes;
    if (img_lo >= img_hi || tbl_start < img_lo || tbl_end > img_hi)
        kpanic("kasan: global descriptor table [%#lx, %#lx) outside image [%#lx, %#lx)\n",
               (unsigned long)tbl_start, (unsigned long)tbl_end,
               (unsigned long)img_lo, (unsigned long)img_hi);

    const struct kasan_global *globals = (const struct kasan_global *)table;

    // Pass 1: validate every descriptor before writing any shadow bytes.
    for (unsigned long i = 0; i < count; i++) {
        const struct kasan_global *g = &globals[i];
        if (g->beg == 0 || (g->beg & 7UL) != 0 || g->size == 0 ||
            g->size_with_redzone < g->size || (g->size_with_redzone & 7UL) != 0)
            kpanic("kasan: malformed global descriptor[%lu] beg=%#lx size=%lu swr=%lu\n",
                   i, (unsigned long)g->beg, (unsigned long)g->size,
                   (unsigned long)g->size_with_redzone);

        if (g->beg > UINTPTR_MAX - g->size_with_redzone)
            kpanic("kasan: global[%lu] range overflow\n", i);

        uintptr_t g_end = g->beg + g->size_with_redzone;
        if (g->beg < img_lo || g_end > img_hi)
            kpanic("kasan: global[%lu] [%#lx, %#lx) outside image [%#lx, %#lx)\n",
                   i, (unsigned long)g->beg, (unsigned long)g_end,
                   (unsigned long)img_lo, (unsigned long)img_hi);

        if (!arch_kasan_shadow_mapped(g->beg, (unsigned long)g->size_with_redzone))
            kpanic("kasan: global[%lu] [%#lx, %#lx) has unmapped shadow\n",
                   i, (unsigned long)g->beg, (unsigned long)g_end);
    }

    // Pass 2: all descriptors validated; write shadow prefixes and redzones.
    for (unsigned long i = 0; i < count; i++)
        kasan_poison_global(&globals[i]);
}

void __asan_unregister_globals(void *table, unsigned long count)
{
    (void)table;
    (void)count;
}

#ifndef OS01_HOST_TEST
typedef void (*kasan_ctor_fn_t)(void);
extern kasan_ctor_fn_t __kasan_init_start[];
extern kasan_ctor_fn_t __kasan_init_end[];

void kasan_register_image_globals(void)
{
    static int registered;
    if (registered)
        return;
    registered = 1;
    for (kasan_ctor_fn_t *fn = __kasan_init_start; fn < __kasan_init_end; fn++) {
        if (*fn != NULL)
            (*fn)();
    }
}
#endif

#endif /* OS01_KASAN */
