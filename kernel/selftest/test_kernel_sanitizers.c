// kernel/selftest/test_kernel_sanitizers.c — sanitizer probe fixture
//
// Compiled ONLY when KERNEL_SANITIZER_TEST=ubsan|kasan (see kernel/Makefile:
// source gated like the fault_probe fixtures, no symbols in the normal
// build).  Called from kernel_main after device bring-up via the same
// pattern the CAPACITY_TEST fixture uses.
//
// Each case logs a distinctive armed-marker on serial, then triggers ONE
// genuine compiler-instrumented violation and lets the runtime report +
// kpanic.  The QEMU E2E suite (qemutests/test_kernel_sanitizers.py) asserts
// the marker AND the runtime's report line on the serial log.

#include <kasan/kasan.h>
#include <memory/slab.h>
#include <log/log.h>

// ── UBSan case: signed integer overflow ──────────────────────
// volatile defeats constant folding, so clang -fsanitize=undefined emits a
// real __ubsan_handle_sub_overflow call.  The handler (kernel/ubsan/ubsan.c)
// logs "ubsan: signed integer sub overflow at <file>:<line>" and kpanics.
static void sanitizer_probe_ubsan(void)
{
    volatile int value = 0x7fffffff;

    log_info("[san-probe] armed:ubsan\n");
    value = value + 1; // UB: INT_MAX + 1 signed overflow
    // Unreached: the UBSan handler panics.
    log_info("[san-probe] ubsan did not trip (value=%d)\n", (int)value);
}

// ── KASan case: heap redzone write ───────────────────────────
// kmalloc(24) lands in the 32-byte cache; the payload redzone [24, 32) is
// poisoned 0xfc by the slab hook, so the volatile write below trips an
// inline shadow check → __asan_report_store1_noabort → kasan_report_access
// logs "kasan: WRITE of 1 byte(s) at ..." and kpanics.
static void sanitizer_probe_kasan(void)
{
    unsigned char *ptr = (unsigned char *)kmalloc(24);

    if (ptr == NULL) {
        log_err("[san-probe] kasan arm failed: kmalloc(24) == NULL\n");
        return;
    }

    log_info("[san-probe] armed:kasan ptr=%#lx\n", (unsigned long)ptr);
    volatile unsigned char *q = ptr;
    q[28] = 0x41; // 4 bytes past the requested size, inside the redzone
    // Unreached: the KASan report panics.
    log_info("[san-probe] kasan did not trip\n");
}

#if defined(KERNEL_SANITIZER_TEST_KASAN) && defined(KASAN_GP_PROBE)
// ── KASan case: non-canonical shadow read (#GP probe) ─────────
// The wild pointer below makes the inline shadow check compute the
// non-canonical shadow address from the 2026-11-29 report
// (0xe01ffbf00000ec41).  The B3 diagnostic in
// x86_handle_general_protection() must decode the faulting cmpb and report
// the shadow address instead of recursing into #DF.
static void sanitizer_probe_kasan_gp(void)
{
    volatile unsigned long wild = 0x00ffff8000076200UL;

    log_info("[san-probe] armed:kasan-gp\n");
    unsigned long value = *(volatile unsigned long *)(wild + 8);
    log_info("[san-probe] kasan-gp did not trip (value=%#lx)\n", value);
}
#endif

#if defined(KERNEL_SANITIZER_TEST_KASAN_STACK)
__attribute__((noinline))
static int alloca_probe_once(volatile unsigned long len,
                             uintptr_t *out_addr, unsigned long *out_size)
{
    unsigned long n = len;
    volatile unsigned char *p = (volatile unsigned char *)__builtin_alloca(n);
    p[n - 1] = 0x5a;
    if (p[n - 1] != 0x5a)
        return -1;
    if (kasan_verify_alloca_shadow((uintptr_t)p, n) != 0)
        return -1;
    *out_addr = (uintptr_t)p;
    *out_size = n;
    return 0;
}

__attribute__((noinline))
static void stack_oob_trigger(volatile unsigned long idx)
{
    volatile unsigned char buf[16];
    buf[0] = 0x11;
    buf[idx] = 0x41; // OOB into stack right redzone
}

static void sanitizer_probe_stack(void)
{
    static const unsigned long lens[3] = { 1, 8, 9 };
    for (unsigned long i = 0; i < 3; i++) {
        uintptr_t addr = 0;
        unsigned long size = 0;
        if (alloca_probe_once(lens[i], &addr, &size) != 0) {
            log_err("[san-probe] alloca check failed (len=%lu)\n", lens[i]);
            return;
        }
        if (kasan_verify_shadow_zero(addr, size) != 0) {
            log_err("[san-probe] alloca unpoison failed (len=%lu)\n", lens[i]);
            return;
        }
    }
    log_info("[san-probe] alloca-ok\n");
    log_info("[san-probe] armed:kasan-stack\n");
    stack_oob_trigger(20);
    log_info("[san-probe] kasan-stack did not trip\n");
}
#endif

#if defined(KERNEL_SANITIZER_TEST_KASAN_GLOBAL)
static volatile unsigned char g_san_probe_buf[16] = { 1 };

static void sanitizer_probe_global(void)
{
    volatile unsigned long valid_idx = 15;
    g_san_probe_buf[valid_idx] = 0x55;
    if (g_san_probe_buf[valid_idx] != 0x55) {
        log_err("[san-probe] kasan-global valid tail mismatch\n");
        return;
    }
    log_info("[san-probe] armed:kasan-global\n");
    volatile unsigned long oob_idx = 20;
    g_san_probe_buf[oob_idx] = 0x41; // global right redzone (0xf9)
    log_info("[san-probe] kasan-global did not trip\n");
}
#endif

// Dispatched from kernel_main under the KERNEL_SANITIZER_TEST_* macros.
void sanitizer_probe_run(void)
{
#if defined(KERNEL_SANITIZER_TEST_UBSAN)
    sanitizer_probe_ubsan();
#endif
#if defined(KERNEL_SANITIZER_TEST_KASAN)
#if defined(KASAN_GP_PROBE)
    sanitizer_probe_kasan_gp();
#else
    sanitizer_probe_kasan();
#endif
#endif
#if defined(KERNEL_SANITIZER_TEST_KASAN_STACK)
    sanitizer_probe_stack();
#endif
#if defined(KERNEL_SANITIZER_TEST_KASAN_GLOBAL)
    sanitizer_probe_global();
#endif
}
