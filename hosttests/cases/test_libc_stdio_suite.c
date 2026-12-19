/* @os01-test
 * id: test_libc_stdio_suite
 * layer: host
 * subsystem: libc
 * timing: strict
 * tier: nightly
 * link: libc-stdio-suite
 * scenarios: []
 */
/* Aggregated libc stdio host suite (vsprintf + fflush). */
#include "test_framework.h"

#include <string.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdlib.h>
#include <sys/types.h>
#include "stdio_test_shims.h"

extern int vsprintf(char *buf, const char *fmt, va_list args);
extern int sprintf(char *buf, const char *fmt, ...);
extern int snprintf(char *buf, unsigned long size, const char *fmt, ...);
extern int vsnprintf(char *buf, unsigned long size, const char *fmt, va_list args);

static int my_sprintf(char *buf, const char *fmt, ...) {
    va_list args;
    int ret;
    va_start(args, fmt);
    ret = vsprintf(buf, fmt, args);
    va_end(args);
    return ret;
}

static int my_vsnprintf(char *buf, unsigned long size, const char *fmt, ...) {
    va_list args;
    int ret;
    va_start(args, fmt);
    ret = vsnprintf(buf, size, fmt, args);
    va_end(args);
    return ret;
}

static void test_sprintf_strings(void) {
    char buf[256];
    int n = my_sprintf(buf, "hello %s", "world");
    assert_str_eq(buf, "hello world");
    assert_eq(n, 11);
}

static void test_sprintf_integers(void) {
    char buf[256];
    my_sprintf(buf, "%d", 42);
    assert_str_eq(buf, "42");
    my_sprintf(buf, "%d", -42);
    assert_str_eq(buf, "-42");
}

static void test_sprintf_hex(void) {
    char buf[256];
    my_sprintf(buf, "%x", 255);
    assert_str_eq(buf, "ff");
    my_sprintf(buf, "%X", 255);
    assert_str_eq(buf, "FF");
}

static void test_sprintf_multiple(void) {
    char buf[256];
    my_sprintf(buf, "%s=%d", "count", 10);
    assert_str_eq(buf, "count=10");
}

static void test_sprintf_char(void) {
    char buf[256];
    my_sprintf(buf, "char: %c", 'A');
    assert_str_eq(buf, "char: A");
}

static void test_sprintf_ptr(void) {
    char buf[256];
    int n = my_sprintf(buf, "%p", (void*)0x1234);
    assert_true(n > 0);
    assert_true(buf[0] != 0);
    // %p should produce hex output containing '1234'
    assert_true(strstr(buf, "1234") != NULL);
}

static void test_sprintf_percent(void) {
    char buf[256];
    my_sprintf(buf, "100%%");
    assert_str_eq(buf, "100%");
}

static void test_sprintf_unsigned(void) {
    char buf[256];
    my_sprintf(buf, "%u", 42u);
    assert_str_eq(buf, "42");
    my_sprintf(buf, "%lu", 42UL);
    assert_str_eq(buf, "42");
    my_sprintf(buf, "%llu", 123456789012345ULL);
    assert_str_eq(buf, "123456789012345");
}

static void test_sprintf_longlong(void) {
    char buf[256];
    /* Current vsprintf only consumes a single 'l' qualifier, so "%llu"/"%lld"
     * fall through to the default handler and print the literal "%lu"/"%lld". */
    my_sprintf(buf, "%llu", 123456789012345ULL);
    assert_str_eq(buf, "123456789012345");
    my_sprintf(buf, "%lld", -123456789012345LL);
    assert_str_eq(buf, "-123456789012345");
    my_sprintf(buf, "%llu", 0ULL);
    assert_str_eq(buf, "0");
}

/* The 'z' length modifier: %zu / %zd / %zi / %zx / %zX / %zo / %zn take
 * size_t (and its signed counterpart) — the argument type the C standard
 * mandates, NOT the unsigned long long the 'L'/'Z' spellings use.  The
 * value is the same on LP64, but the va_arg type has to be the real one
 * or a caller on a different data model silently reads the wrong slot. */
static void test_sprintf_size_t_modifier(void) {
    char buf[256];

    /* the unsigned spelling, including the full size_t range */
    my_sprintf(buf, "%zu", (size_t)0);
    assert_str_eq(buf, "0");
    my_sprintf(buf, "%zu", (size_t)42);
    assert_str_eq(buf, "42");
    my_sprintf(buf, "%zu", (size_t)-1);
    assert_str_eq(buf, "18446744073709551615");
    my_sprintf(buf, "%zu", (size_t)123456789012345ULL);
    assert_str_eq(buf, "123456789012345");

    /* the signed spelling takes the signed counterpart of size_t */
    my_sprintf(buf, "%zd", (ssize_t)-5);
    assert_str_eq(buf, "-5");
    my_sprintf(buf, "%zi", (ssize_t)-5);
    assert_str_eq(buf, "-5");
    my_sprintf(buf, "%zd", (ssize_t)0);
    assert_str_eq(buf, "0");

    /* the radix spellings */
    my_sprintf(buf, "%zx", (size_t)255);
    assert_str_eq(buf, "ff");
    my_sprintf(buf, "%zX", (size_t)255);
    assert_str_eq(buf, "FF");
    my_sprintf(buf, "%zo", (size_t)8);
    assert_str_eq(buf, "10");

    /* flags / width / precision go through the ordinary number path */
    my_sprintf(buf, "[%8zu]", (size_t)42);
    assert_str_eq(buf, "[      42]");
    my_sprintf(buf, "[%-8zu]", (size_t)42);
    assert_str_eq(buf, "[42      ]");
    my_sprintf(buf, "[%08zu]", (size_t)42);
    assert_str_eq(buf, "[00000042]");
    my_sprintf(buf, "[%.5zu]", (size_t)42);
    assert_str_eq(buf, "[00042]");
    my_sprintf(buf, "[%#zx]", (size_t)255);
    assert_str_eq(buf, "[0xff]");

    /* %zn stores the running total into a size_t */
    size_t n = (size_t)-1;
    int ret = my_sprintf(buf, "abc%zn", &n);
    assert_eq(ret, 3);
    assert_eq((long)n, 3);

    /* va_arg alignment: a 'z' conversion must consume exactly one slot, so
     * the conversions after it still see their own arguments. */
    my_sprintf(buf, "%zu|%u|%zu|%s", (size_t)1, 2u, (size_t)3, "end");
    assert_str_eq(buf, "1|2|3|end");
}

static void test_sprintf_z_modifier_rejects_non_integer(void) {
    char buf[256];

    /* 'z' is only defined for d/i/o/u/x/X/n.  An invalid spelling must
     * NOT consume an argument — otherwise every later conversion reads
     * the wrong slot.  The spec is emitted literally instead.
     *
     * Each case passes ONE argument (the 7 the %d must print).  If the
     * invalid conversion consumed a slot, %d would read past the end of
     * the argument list and print something other than 7. */
    my_sprintf(buf, "%zs|%d", 7);
    assert_str_eq(buf, "%zs|7");
    my_sprintf(buf, "%zc|%d", 7);
    assert_str_eq(buf, "%zc|7");
    my_sprintf(buf, "%zf|%d", 7);
    assert_str_eq(buf, "%zf|7");

    /* a trailing "%z" still prints both characters */
    my_sprintf(buf, "tail%z");
    assert_str_eq(buf, "tail%z");
}

static void test_snprintf_truncation(void) {
    char buf[16];
    int n = -1;
    int r1 = snprintf(buf, 3, "ab%ncd", &n);
    assert_eq(r1, 4);
    assert_eq(n, 2);
    assert_str_eq(buf, "ab");

    int late_n = -1;
    int r2 = snprintf(buf, 3, "abcd%nef", &late_n);
    assert_eq(r2, 6);
    assert_eq(late_n, 4);
    assert_str_eq(buf, "ab");
}

static void test_snprintf_truncation_value(void) {
    char buf[16];
    /* snprintf must return the full would-be length, not size-1.
     * With size==1 only the NUL fits (cap-1 guard), so buf is empty. */
    assert_eq(snprintf(buf, 1, "abcd"), 4);
    assert_str_eq(buf, "");
}

static void test_snprintf_null_zero(void) {
    /* snprintf(NULL, 0, ...) must return the would-be length */
    assert_eq(snprintf(NULL, 0, "hello"), 5);
}

static void test_vsnprintf_basic(void) {
    char buf[16];
    int ret = my_vsnprintf(buf, sizeof(buf), "val=%d", 7);
    assert_eq(ret, 5);
    assert_str_eq(buf, "val=7");
}

static void test_sprintf_float(void) {
    char b[128];
    /* defaults and integerization */
    my_sprintf(b, "%.0f", 2.5);      assert_str_eq(b, "2");
    my_sprintf(b, "%#.5g", 1.0);    assert_str_eq(b, "1.0000");
    my_sprintf(b, "%.*f", -1, 1.0); assert_str_eq(b, "1.000000");
    my_sprintf(b, "%.0f", -0.0);    assert_str_eq(b, "-0");
    my_sprintf(b, "%f", -0.0);      assert_str_eq(b, "-0.000000");
    my_sprintf(b, "%+.1f", -0.0);   assert_str_eq(b, "-0.0");
    /* %e / %E exponent normalization */
    my_sprintf(b, "%e", 1.5);       assert_str_eq(b, "1.500000e+00");
    my_sprintf(b, "%e", 0.0015);    assert_str_eq(b, "1.500000e-03");
    my_sprintf(b, "%E", 1.5);       assert_str_eq(b, "1.500000E+00");
    /* %g / %G switching + trailing-zero strip */
    my_sprintf(b, "%g", 1e7);       assert_str_eq(b, "1e+07");
    my_sprintf(b, "%g", 0.0001);    assert_str_eq(b, "0.0001");
    /* non-finite, case-sensitive */
    my_sprintf(b, "%f", __builtin_inf()); assert_str_eq(b, "inf");
    my_sprintf(b, "%F", __builtin_inf()); assert_str_eq(b, "INF");
    my_sprintf(b, "%e", __builtin_nan("")); assert_str_eq(b, "nan");
    my_sprintf(b, "%E", __builtin_nan("")); assert_str_eq(b, "NAN");
}

static int my_vasprintf(char **out, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = vasprintf(out, fmt, ap);
    va_end(ap);
    return r;
}

static void test_sprintf_wrappers(void) {
    /* vasprintf: allocate + render via the two-pass core */
    char *s = NULL;
    int n = my_vasprintf(&s, "%d-%s", 42, "x");
    assert_eq(n, 4);
    assert_str_eq(s ? s : "", "42-x");
    free(s);

    /* 5000-byte payload for the write_all paths */
    char big[5001];
    for (int i = 0; i < 5000; i++) big[i] = 'A';
    big[5000] = '\0';

    shim_write_reset();
    n = printf("%s", big);
    assert_eq(n, 5000);
    assert_eq((int)shim_write_total_bytes(), 5000);

    /* short write: write_all must loop until everything is out */
    shim_write_reset();
    shim_write_push(WRITE_MODE_SHORT, 100);
    n = printf("%s", big);
    assert_eq(n, 5000);
    assert_eq((int)shim_write_total_bytes(), 5000);

    /* EINTR: write_all must retry and succeed */
    shim_write_reset();
    shim_write_push(WRITE_MODE_EINTR, 0);
    n = printf("%s", big);
    assert_eq(n, 5000);
    assert_eq((int)shim_write_total_bytes(), 5000);

    /* zero write while bytes remain -> failure */
    shim_write_reset();
    shim_write_push(WRITE_MODE_ZERO, 0);
    n = printf("%s", big);
    assert_eq(n, -1);

    /* normal write error -> failure */
    shim_write_reset();
    shim_write_push(WRITE_MODE_ERROR, 0);
    n = printf("%s", big);
    assert_eq(n, -1);

    /* %n is assigned only in the render pass */
    shim_write_reset();
    int k = -1;
    n = printf("abc%n", &k);
    assert_eq(k, 3);
    assert_eq(n, 3);
    printf("\n");
}


HOST_CASE(libc_stdio_suite, test_sprintf_strings, NULL, test_sprintf_strings, NULL);
HOST_CASE(libc_stdio_suite, test_sprintf_integers, NULL, test_sprintf_integers, NULL);
HOST_CASE(libc_stdio_suite, test_sprintf_hex, NULL, test_sprintf_hex, NULL);
HOST_CASE(libc_stdio_suite, test_sprintf_multiple, NULL, test_sprintf_multiple, NULL);
HOST_CASE(libc_stdio_suite, test_sprintf_char, NULL, test_sprintf_char, NULL);
HOST_CASE(libc_stdio_suite, test_sprintf_ptr, NULL, test_sprintf_ptr, NULL);
HOST_CASE(libc_stdio_suite, test_sprintf_percent, NULL, test_sprintf_percent, NULL);
HOST_CASE(libc_stdio_suite, test_sprintf_unsigned, NULL, test_sprintf_unsigned, NULL);
HOST_CASE(libc_stdio_suite, test_sprintf_longlong, NULL, test_sprintf_longlong, NULL);
HOST_CASE(libc_stdio_suite, test_sprintf_size_t_modifier, NULL, test_sprintf_size_t_modifier, NULL);
HOST_CASE(libc_stdio_suite, test_sprintf_z_modifier_rejects_non_integer, NULL, test_sprintf_z_modifier_rejects_non_integer, NULL);
HOST_CASE(libc_stdio_suite, test_snprintf_truncation, NULL, test_snprintf_truncation, NULL);
HOST_CASE(libc_stdio_suite, test_snprintf_truncation_value, NULL, test_snprintf_truncation_value, NULL);
HOST_CASE(libc_stdio_suite, test_snprintf_null_zero, NULL, test_snprintf_null_zero, NULL);
HOST_CASE(libc_stdio_suite, test_vsnprintf_basic, NULL, test_vsnprintf_basic, NULL);
HOST_CASE(libc_stdio_suite, test_sprintf_float, NULL, test_sprintf_float, NULL);
HOST_CASE(libc_stdio_suite, test_sprintf_wrappers, NULL, test_sprintf_wrappers, NULL);

/* ── fflush cases (from test_libc_fflush.c) ── */

#include <stdio.h>

/* The stream interface is declared by <stdio.h> (FILE has been opaque
 * since T5: the public header no longer publishes a stream layout), so
 * this test calls the declared prototypes directly.  fopen()/fclose() are
 * the real ones, linked from libc_stdio_file.o. */

static void test_fflush_null_returns_zero(void) {
    /* POSIX: fflush(NULL) flushes ALL streams. With no streams to flush
     * (and no per-stream buffer state in our libc), the contract is 0. */
    int rc = fflush(NULL);
    assert_eq(rc, 0);
}

static void test_fflush_stdout_returns_zero(void) {
    /* stdout is a sentinel ((FILE*)2) that the resolver maps onto a real
     * stream state. */
    int rc = fflush(stdout);
    assert_eq(rc, 0);
}

static void test_fflush_stderr_returns_zero(void) {
    int rc = fflush(stderr);
    assert_eq(rc, 0);
}

static void test_fflush_does_not_emit_extra_writes(void) {
    /* Regression guard: with libc unbuffered, fflush must not cause an
     * additional write(1, ...) call beyond what printf already issued.
     * Captures the current "fflush is a no-op beyond validation" contract. */
    shim_write_reset();
    int n = printf("X");
    assert_eq(n, 1);
    int writes_before = shim_write_count();
    int rc = fflush(stdout);
    int writes_after  = shim_write_count();
    assert_eq(rc, 0);
    assert_eq(writes_after, writes_before);
    printf("\n");
}

static void test_fflush_unknown_pointer_returns_eof(void) {
    /* RED test: today fflush returns 0 for ANY void* — including
     * clearly invalid pointers. POSIX says fflush returns EOF on error
     * (including invalid stream argument). Once fflush tracks the
     * fopen'd FILE list, this should return -1 for unregistered
     * pointers. */
    void *bogus = (void *)0xdeadbeef;
    int rc = fflush(bogus);
    assert_eq(rc, -1);
}

static void test_fflush_fopen_then_fflush_returns_zero(void) {
    /* Companion to test_fflush_unknown_pointer_returns_eof: a stream
     * that WAS registered via fopen() must be accepted by fflush(). */
    void *fp = fopen("/dev/null", "w");
    assert_not_null(fp);
    int rc = fflush(fp);
    assert_eq(rc, 0);
    fclose(fp);
}

static void test_fflush_after_fclose_returns_eof(void) {
    /* Once fclose()'d, the FILE* slot must be unregistered. A stale
     * pointer (use-after-free) must be rejected by fflush(). */
    void *fp = fopen("/dev/null", "w");
    assert_not_null(fp);
    fclose(fp);
    int rc = fflush(fp);   /* stale pointer — must be rejected */
    assert_eq(rc, -1);
}


HOST_CASE(libc_stdio_suite, test_fflush_null_returns_zero, NULL, test_fflush_null_returns_zero, NULL);
HOST_CASE(libc_stdio_suite, test_fflush_stdout_returns_zero, NULL, test_fflush_stdout_returns_zero, NULL);
HOST_CASE(libc_stdio_suite, test_fflush_stderr_returns_zero, NULL, test_fflush_stderr_returns_zero, NULL);
HOST_CASE(libc_stdio_suite, test_fflush_does_not_emit_extra_writes, NULL, test_fflush_does_not_emit_extra_writes, NULL);
HOST_CASE(libc_stdio_suite, test_fflush_unknown_pointer_returns_eof, NULL, test_fflush_unknown_pointer_returns_eof, NULL);
HOST_CASE(libc_stdio_suite, test_fflush_fopen_then_fflush_returns_zero, NULL, test_fflush_fopen_then_fflush_returns_zero, NULL);
HOST_CASE(libc_stdio_suite, test_fflush_after_fclose_returns_eof, NULL, test_fflush_after_fclose_returns_eof, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
