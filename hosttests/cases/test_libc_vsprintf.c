/* @os01-test
 * id: test_libc_vsprintf
 * layer: host
 * subsystem: libc
 * timing: strict
 * tier: nightly
 * scenarios: []
 */
/*
 * test/cases/test_libc_vsprintf.c — vsprintf format string tests
 */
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

TEST_FUNC(test_sprintf_strings) {
    char buf[256];
    int n = my_sprintf(buf, "hello %s", "world");
    assert_str_eq(buf, "hello world");
    assert_eq(n, 11);
}

TEST_FUNC(test_sprintf_integers) {
    char buf[256];
    my_sprintf(buf, "%d", 42);
    assert_str_eq(buf, "42");
    my_sprintf(buf, "%d", -42);
    assert_str_eq(buf, "-42");
}

TEST_FUNC(test_sprintf_hex) {
    char buf[256];
    my_sprintf(buf, "%x", 255);
    assert_str_eq(buf, "ff");
    my_sprintf(buf, "%X", 255);
    assert_str_eq(buf, "FF");
}

TEST_FUNC(test_sprintf_multiple) {
    char buf[256];
    my_sprintf(buf, "%s=%d", "count", 10);
    assert_str_eq(buf, "count=10");
}

TEST_FUNC(test_sprintf_char) {
    char buf[256];
    my_sprintf(buf, "char: %c", 'A');
    assert_str_eq(buf, "char: A");
}

TEST_FUNC(test_sprintf_ptr) {
    char buf[256];
    int n = my_sprintf(buf, "%p", (void*)0x1234);
    assert_true(n > 0);
    assert_true(buf[0] != 0);
    // %p should produce hex output containing '1234'
    assert_true(strstr(buf, "1234") != NULL);
}

TEST_FUNC(test_sprintf_percent) {
    char buf[256];
    my_sprintf(buf, "100%%");
    assert_str_eq(buf, "100%");
}

TEST_FUNC(test_sprintf_unsigned) {
    char buf[256];
    my_sprintf(buf, "%u", 42u);
    assert_str_eq(buf, "42");
    my_sprintf(buf, "%lu", 42UL);
    assert_str_eq(buf, "42");
    my_sprintf(buf, "%llu", 123456789012345ULL);
    assert_str_eq(buf, "123456789012345");
}

TEST_FUNC(test_sprintf_longlong) {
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
TEST_FUNC(test_sprintf_size_t_modifier) {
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

TEST_FUNC(test_sprintf_z_modifier_rejects_non_integer) {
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

TEST_FUNC(test_snprintf_truncation) {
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

TEST_FUNC(test_snprintf_truncation_value) {
    char buf[16];
    /* snprintf must return the full would-be length, not size-1.
     * With size==1 only the NUL fits (cap-1 guard), so buf is empty. */
    assert_eq(snprintf(buf, 1, "abcd"), 4);
    assert_str_eq(buf, "");
}

TEST_FUNC(test_snprintf_null_zero) {
    /* snprintf(NULL, 0, ...) must return the would-be length */
    assert_eq(snprintf(NULL, 0, "hello"), 5);
}

TEST_FUNC(test_vsnprintf_basic) {
    char buf[16];
    int ret = my_vsnprintf(buf, sizeof(buf), "val=%d", 7);
    assert_eq(ret, 5);
    assert_str_eq(buf, "val=7");
}

TEST_FUNC(test_sprintf_float) {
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

TEST_FUNC(test_sprintf_wrappers) {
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
}

TEST_LIST_BEGIN
    TEST_ENTRY(test_sprintf_strings),
    TEST_ENTRY(test_sprintf_integers),
    TEST_ENTRY(test_sprintf_hex),
    TEST_ENTRY(test_sprintf_multiple),
    TEST_ENTRY(test_sprintf_char),
    TEST_ENTRY(test_sprintf_ptr),
    TEST_ENTRY(test_sprintf_percent),
    TEST_ENTRY(test_sprintf_unsigned),
    TEST_ENTRY(test_sprintf_longlong),
    TEST_ENTRY(test_sprintf_size_t_modifier),
    TEST_ENTRY(test_sprintf_z_modifier_rejects_non_integer),
    TEST_ENTRY(test_snprintf_truncation),
    TEST_ENTRY(test_snprintf_truncation_value),
    TEST_ENTRY(test_snprintf_null_zero),
    TEST_ENTRY(test_vsnprintf_basic),
    TEST_ENTRY(test_sprintf_float),
    TEST_ENTRY(test_sprintf_wrappers),
TEST_LIST_END

int main() {
    printf("=== Test Runner ===\n");
    int size = sizeof(__test_table) / sizeof(__test_table[0]);
    for (int i = 0; i < size; i++) {
        printf("\n--- %s ---\n", __test_table[i].name);
        __test_table[i].fn();
    }
    int failed = __test_stats.failed;
    printf("\n  ---\n");
    printf("  Total: %d | Passed: %d | Failed: %d\n",
           __test_stats.total, __test_stats.passed, failed);
    if (failed > 0)
        printf("  >>> SOME TESTS FAILED <<<\n");
    else
        printf("  >>> ALL TESTS PASSED <<<\n");
    return failed > 0 ? 1 : 0;
}
