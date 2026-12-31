/* @os01-test
 * id: test_libc_stdio_suite
 * layer: host
 * subsystem: libc
 * timing: strict
 * tier: nightly
 * link: libc-stdio-suite
 * scenarios: [libc.libc.fflush, libc.libc.vsprintf]
 */
/* Aggregated libc stdio host suite (vsprintf + fflush + stdio_registry + fread_fwrite_validate). */
#define _GNU_SOURCE
#include "test_framework.h"

#include <string.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdlib.h>
#include <sys/types.h>
#include "stdio_test_shims.h"
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
extern ssize_t pwrite(int fd, const void *buf, size_t count, off_t offset);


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

/* GNU %m: emits strerror(errno) and consumes no argument.  busybox is
 * built with STRERROR_FMT="%m" (see include/libbb.h), so ash's error
 * paths (e.g. `cd` to a missing directory) depend on it. */
static void test_sprintf_errno_modifier(void) {
    char buf[256];

    errno = ENOENT;
    my_sprintf(buf, "can't cd to nope: %m");
    assert_str_eq(buf, "can't cd to nope: No such file or directory");

    errno = EACCES;
    my_sprintf(buf, "[%m]");
    assert_str_eq(buf, "[Permission denied]");

    /* %m must not consume a va_list slot: the %d after it sees its own arg. */
    errno = EINVAL;
    my_sprintf(buf, "%m|%d", 7);
    assert_str_eq(buf, "Invalid argument|7");

    /* flags/width/precision behave as they do for %s. */
    errno = EIO;
    my_sprintf(buf, "[%12m]");
    assert_str_eq(buf, "[   I/O error]");
    my_sprintf(buf, "[%-12m]");
    assert_str_eq(buf, "[I/O error   ]");
    my_sprintf(buf, "[%.6m]");
    assert_str_eq(buf, "[I/O er]");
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
HOST_CASE(libc_stdio_suite, test_sprintf_errno_modifier, NULL, test_sprintf_errno_modifier, NULL);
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


/* ==== Folded from test_libc_stdio_registry.c ==== */
/* OPEN_FILES_MAX is a private #define in libc/stdio/stdio_file.c — the
 * hosttest must agree on the cap, so mirror it here. If the upstream
 * value changes, this constant must change with it; the test_libc_fflush
 * suite already does this same kind of mirroring. */
#define OPEN_FILES_MAX_MIRROR  32

/* Make a unique temp file, return its path. Uses mkstemp for the fd,
 * then transfers ownership to fopen() via path-based fopen+fclose of
 * a throwaway probe to keep the test driver happy on cleanup. The
 * returned path is malloc'd; caller frees. */
static char *make_tmpfile(void)
{
    char tmpl[] = "/tmp/test_stdio_registry_XXXXXX";
    int fd = mkstemp(tmpl);
    assert_true(fd >= 0);
    close(fd);    /* fopen() will reopen by path */
    return strdup(tmpl);
}

static void test_open_files_max_exhaustion_returns_null_enomem(void) {
    /* Open OPEN_FILES_MAX_MIRROR files, all distinct paths. The 33rd
     * fopen() must fail with NULL and errno=ENOMEM. */
    char *paths[OPEN_FILES_MAX_MIRROR + 2];
    void *fps   [OPEN_FILES_MAX_MIRROR + 2];

    for (int i = 0; i < OPEN_FILES_MAX_MIRROR; i++) {
        paths[i] = make_tmpfile();
        fps[i] = fopen(paths[i], "w");
        assert_not_null(fps[i]);    /* sanity: should fit in cap */
    }

    /* One over the cap — must fail. */
    paths[OPEN_FILES_MAX_MIRROR] = make_tmpfile();
    errno = 0;
    fps[OPEN_FILES_MAX_MIRROR] = fopen(paths[OPEN_FILES_MAX_MIRROR], "w");
    assert_null(fps[OPEN_FILES_MAX_MIRROR]);
    assert_eq(errno, ENOMEM);

    /* Cleanup. */
    for (int i = 0; i < OPEN_FILES_MAX_MIRROR; i++) {
        int rc = fclose(fps[i]);
        assert_eq(rc, 0);
        unlink(paths[i]);
        free(paths[i]);
    }
    unlink(paths[OPEN_FILES_MAX_MIRROR]);
    free(paths[OPEN_FILES_MAX_MIRROR]);
}

static void test_fdopen_registers_file(void) {
    /* fdopen() wraps an existing fd and must register the FILE so the
     * registry accepts it for fwrite/fread/fflush. Pre-fix fwrite and
     * fread had explicit is_open_file() checks; the contract under test
     * here is that fdopen's output satisfies that check. */
    char tmpl[] = "/tmp/test_fdopen_XXXXXX";
    int fd = mkstemp(tmpl);
    assert_true(fd >= 0);

    void *fp = fdopen(fd, "w");
    assert_not_null(fp);

    /* fwrite on the registered FILE must succeed (return 1 = one
     * element written). Pre-fix fwrite's sentinel check rejected fd 1/2
     * (stdout/stderr) but accepted arbitrary registered FILEs — fdopen
     * must hit the latter path. */
    size_t n = fwrite("x", 1, 1, fp);
    assert_eq(n, 1);

    /* fflush must accept it (returns 0; pre-fix returned -1 for
     * unregistered FILEs but accepted registered ones). */
    int rc = fflush(fp);
    assert_eq(rc, 0);

    /* fclose must succeed. */
    rc = fclose(fp);
    assert_eq(rc, 0);

    unlink(tmpl);
}

static void test_fclose_releases_slot_for_reuse(void) {
    /* Slot reuse: open a FILE, close it, open another — the second
     * fopen must succeed (i.e. the registry slot was released by the
     * close, not leaked). Without this guarantee the 32-slot cap
     * would behave like a per-process leak that eventually freezes
     * the workload. */
    char *path1 = make_tmpfile();
    char *path2 = make_tmpfile();

    void *fp1 = fopen(path1, "w");
    assert_not_null(fp1);
    int rc = fclose(fp1);
    assert_eq(rc, 0);

    /* fp1 is now invalid; fflush must reject it. */
    assert_eq(fflush(fp1), -1);

    /* The slot fp1 occupied must be reusable. */
    void *fp2 = fopen(path2, "w");
    assert_not_null(fp2);

    /* Sanity: fp2 must be registered in the open_files registry (stdio_file.c
     * allocates FILE via calloc/free, so pointer identity with fp1 depends on
     * glibc tcache fill state rather than registry slot reuse). */
    assert_eq(fflush(fp2), 0);

    rc = fclose(fp2);
    assert_eq(rc, 0);

    unlink(path1); free(path1);
    unlink(path2); free(path2);
}

static void test_fread_fwrite_on_unregistered_stream_is_rejected(void) {
    /* Regression guard for the P1-5 cleanup: a mini_file_t that was
     * NOT registered via fopen()/fdopen() must be rejected by both
     * fread and fwrite (return 0). Pre-fix fread/fwrite dereferenced
     * any non-sentinel pointer, including arbitrary struct addresses,
     * which produced arbitrary fd reads/writes — a real footgun.
     *
     * Mirrors test_libc_fread_fwrite_validate's two RED→GREEN cases
     * but co-locates them with the new registry tests for the cleanup
     * batch. */
    char tmpl[] = "/tmp/test_unreg_XXXXXX";
    int fd = mkstemp(tmpl);
    assert_true(fd >= 0);
    pwrite(fd, "x", 1, 0);   /* host syscall; bypasses stdio shims */

    /* A stream-shaped object that the libc never handed out.  The
     * public header no longer publishes a stream layout, so the test
     * builds its own; the point is that the libc must reject it
     * instead of reading a descriptor out of it. */
    struct { int fd; int mode; } fake = { .fd = fd, .mode = 0 };
    char buf[4] = {0};
    assert_eq(fread(buf, 1, sizeof buf, (FILE *)&fake), 0);

    fake.mode = 1;
    assert_eq(fwrite("x", 1, 1, (FILE *)&fake), 0);

    close(fd);
    unlink(tmpl);
}

static void test_fileno_getc_putc_fgets_fputc_fputs_unregistered_rejected(void) {
    /* P1-5 review round 2: every FILE consumer must reject unknown /
     * unregistered FILE*. Before this commit, fileno_unlocked()
     * dereferenced any non-NULL pointer as a mini_file_t and returned
     * the struct's fd field — an arbitrary value. getc_unlocked /
     * putc_unlocked / fgets_unlocked all called into fileno_unlocked,
     * so they inherited the bug. fputc / fputs in stdio_file.c had the
     * same root cause. The fix routes every consumer through
     * file_to_fd(); these assertions pin the contract. */
    void *bogus = (void *)0xdeadbeef;

    /* fileno_unlocked must return -1 (registry rejects). */
    assert_eq(fileno_unlocked(bogus), -1);

    /* getc_unlocked must return EOF on unregistered stream. */
    assert_eq(getc_unlocked(bogus), EOF);

    /* putc_unlocked must return EOF (the pre-fix version returned 'c'
     * on success — it never failed even when it shouldn't have run). */
    assert_eq(putc_unlocked('x', bogus), EOF);

    /* fgets_unlocked must return NULL on unregistered stream. */
    char buf[8] = {0};
    assert_null(fgets_unlocked(buf, sizeof buf, bogus));

    /* fputc / fputs in stdio_file.c: same contract — EOF on
     * unregistered stream, no arbitrary-fd write. */
    assert_eq(fputc('x', bogus), EOF);
    assert_eq(fputs("hello", bogus), EOF);

    /* Sanity: file_to_fd() on a registered FILE returns the real fd.
     * We don't push a real byte through getc/putc/fgets here because
     * OS01's libc `syscall()` inline uses int $0x80 (32-bit ABI),
     * which doesn't work in the host glibc 64-bit environment the
     * test runs under. The P0-3 _Static_assert + the registered-FAINK
     * check below exercise file_to_fd's contract independently of the
     * syscall path; the I/O success-path is exercised by QEMU systest
     * (test-syscall) which boots the real OS01 kernel. */
    char tmpl[] = "/tmp/test_unreg_consumers_XXXXXX";
    int fd = mkstemp(tmpl);
    assert_true(fd >= 0);
    pwrite(fd, "x", 1, 0);
    off_t off = lseek(fd, 0, 0);
    assert_eq(off, 0);

    void *fp = fdopen(fd, "w");
    assert_not_null(fp);

    /* fileno_unlocked must return the real fd — this exercises the
     * file_to_fd path end-to-end (sentinel check, registry check,
     * mini_file_t deref) without invoking the broken int $0x80
     * syscall path. A pre-fix regression where fileno_unlocked went
     * straight to mini_file_t->fd would still pass this assertion
     * (the fd is correct), but the unregistered-rejection assertions
     * above would fail. Both together pin the contract. */
    int got_fd = fileno_unlocked(fp);
    assert_eq(got_fd, fd);

    int rc = fclose(fp);
    assert_eq(rc, 0);
    unlink(tmpl);
}

static void test_rapid_fopen_fclose_interleave_no_slot_leak(void) {
    /* P2-8 review round 2 stress test: rapidly interleave fopen / fclose
     * across a small set of paths to exercise the scan-on-register path
     * under load. Without this, the sequential exhaustion test could
     * pass even if the slot bookkeeping drifted on rapid reuse.
     *
     * Note: this is a STRESS test on the slot-reuse algorithm, NOT a
     * concurrent test. OS01's libc targets single-threaded userspace
     * (per-process single thread — see file_to_fd's contract in
     * stdio_internal.h), so multi-threaded synchronization is not in
     * scope for this libc. The interleaving here exercises:
     *   - scan-on-register finding the freshly-freed slot
     *   - open_files_count not drifting across many fopen/fclose pairs
     *   - no double-free or stale-pointer reuse
     * If any of those drift, this loop would either run out of slots
     * prematurely (false ENOMEM) or produce a corrupt file_to_fd()
     * return on a later fopen's FILE*. */
    enum { N_PATHS = 8, N_CYCLES = 256 };
    char *paths[N_PATHS];
    void *fps[N_PATHS];

    for (int i = 0; i < N_PATHS; i++) {
        paths[i] = make_tmpfile();
        assert_not_null(paths[i]);
    }

    for (int cycle = 0; cycle < N_CYCLES; cycle++) {
        /* Open all N_PATHS files. */
        for (int i = 0; i < N_PATHS; i++) {
            fps[i] = fopen(paths[i], "w");
            assert_not_null(fps[i]);
        }
        /* Close them in reverse order to exercise slot reuse from
         * different positions in the registry array. */
        for (int i = N_PATHS - 1; i >= 0; i--) {
            int rc = fclose(fps[i]);
            assert_eq(rc, 0);
            /* After close, the slot must be reusable — fflush must
             * reject the now-stale pointer. */
            assert_eq(fflush(fps[i]), -1);
        }
    }

    /* After N_PATHS * N_CYCLES = 2048 fopen/fclose pairs, the registry
     * should still have plenty of slots left (no leak). One more round
     * must succeed. */
    for (int i = 0; i < N_PATHS; i++) {
        fps[i] = fopen(paths[i], "w");
        assert_not_null(fps[i]);
        int rc = fclose(fps[i]);
        assert_eq(rc, 0);
    }

    for (int i = 0; i < N_PATHS; i++) {
        unlink(paths[i]);
        free(paths[i]);
    }
}


HOST_CASE(libc_stdio_suite, test_open_files_max_exhaustion_returns_null_enomem, NULL, test_open_files_max_exhaustion_returns_null_enomem, NULL);
HOST_CASE(libc_stdio_suite, test_fdopen_registers_file, NULL, test_fdopen_registers_file, NULL);
HOST_CASE(libc_stdio_suite, test_fclose_releases_slot_for_reuse, NULL, test_fclose_releases_slot_for_reuse, NULL);
HOST_CASE(libc_stdio_suite, test_fread_fwrite_on_unregistered_stream_is_rejected, NULL, test_fread_fwrite_on_unregistered_stream_is_rejected, NULL);
HOST_CASE(libc_stdio_suite, test_fileno_getc_putc_fgets_fputc_fputs_unregistered_rejected, NULL, test_fileno_getc_putc_fgets_fputc_fputs_unregistered_rejected, NULL);
HOST_CASE(libc_stdio_suite, test_rapid_fopen_fclose_interleave_no_slot_leak, NULL, test_rapid_fopen_fclose_interleave_no_slot_leak, NULL);

/* ==== Folded from test_libc_fread_fwrite_validate.c ==== */
static void test_fread_unregistered_stream_returns_zero(void) {
    /* Pre-fix: fread dereferences fake->fd, reads 1 byte from file, returns 1.
     * Post-fix: fread checks is_open_file(fake), not registered, returns 0. */
    char tmpl[] = "/tmp/test_fread_validate_XXXXXX";
    int fd = mkstemp(tmpl);
    assert_true(fd >= 0);

    /* Populate the file via pwrite (bypasses the host shim's write override). */
    ssize_t w = pwrite(fd, "x", 1, 0);
    assert_eq(w, 1);
    off_t off = lseek(fd, 0, 0);  /* 0 == SEEK_SET */
    assert_eq(off, 0);

    /* A stream-shaped object the libc never handed out: the public
     * header keeps FILE opaque, so the test builds its own.  The libc
     * must reject it instead of reading a descriptor out of it. */
    struct { int fd; int mode; } fake = { .fd = fd, .mode = 0 };
    char buf[4] = {0};
    size_t n = fread(buf, 1, sizeof buf, (FILE *)&fake);
    /* Post-fix expectation: unregistered stream → 0 bytes read. */
    assert_eq(n, 0);

    close(fd);
    unlink(tmpl);
}

static void test_fwrite_unregistered_stream_returns_zero(void) {
    /* Pre-fix: fwrite calls write(mf->fd, ...). For an unregistered stream
     * the shim still returns count → fwrite returns 1.
     * Post-fix: fwrite checks is_open_file, returns 0.
     * The shim never forwards non-1/2 fds to the kernel, so no SIGPIPE
     * risk; the read end is irrelevant since this is a regular file. */
    char tmpl[] = "/tmp/test_fwrite_validate_XXXXXX";
    int fd = mkstemp(tmpl);
    assert_true(fd >= 0);

    struct { int fd; int mode; } fake = { .fd = fd, .mode = 1 };
    size_t n = fwrite("x", 1, 1, (FILE *)&fake);
    assert_eq(n, 0);    /* post-fix: not registered */

    close(fd);
    unlink(tmpl);
}

/* T7: a size*nmemb multiplication overflow must answer 0 without a
 * syscall — proven with a REAL populated file: the byte must still be
 * there for the following well-formed read. */
static void test_fread_overflow_returns_zero_no_consumption(void) {
    char tmpl[] = "/tmp/test_fread_ovf_XXXXXX";
    int fd = mkstemp(tmpl);
    assert_true(fd >= 0);
    assert_eq(1, (ssize_t)pwrite(fd, "x", 1, 0));
    assert_eq(0, (off_t)lseek(fd, 0, 0));

    FILE *f = fdopen(fd, "r");
    assert_not_null(f);
    char buf[4];
    size_t huge = (size_t)-1 / 2;
    assert_eq(0, (int)fread(buf, huge, 3, f));   /* 3 > SIZE_MAX/huge */
    assert_eq(0, feof(f));                       /* nothing was read */
    assert_eq(1, (int)fread(buf, 1, 1, f));      /* file position intact */
    assert_eq('x', buf[0]);
    fclose(f);
    unlink(tmpl);
}

/* T7: a partial item at EOF returns the FULL-item count and sets EOF. */
static void test_fread_partial_item_eof(void) {
    char tmpl[] = "/tmp/test_fread_partial_XXXXXX";
    int fd = mkstemp(tmpl);
    assert_true(fd >= 0);
    assert_eq(10, (ssize_t)pwrite(fd, "0123456789", 10, 0));
    assert_eq(0, (off_t)lseek(fd, 0, 0));

    FILE *f = fdopen(fd, "r");
    assert_not_null(f);
    char buf[16];
    /* 3 items of 4 requested, 10 bytes exist: 2 full items. */
    assert_eq(2, (int)fread(buf, 4, 3, f));
    assert_eq(1, feof(f));
    fclose(f);
    unlink(tmpl);
}


HOST_CASE(libc_stdio_suite, test_fread_unregistered_stream_returns_zero, NULL, test_fread_unregistered_stream_returns_zero, NULL);
HOST_CASE(libc_stdio_suite, test_fwrite_unregistered_stream_returns_zero, NULL, test_fwrite_unregistered_stream_returns_zero, NULL);
HOST_CASE(libc_stdio_suite, test_fread_overflow_returns_zero_no_consumption, NULL, test_fread_overflow_returns_zero_no_consumption, NULL);
HOST_CASE(libc_stdio_suite, test_fread_partial_item_eof, NULL, test_fread_partial_item_eof, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
