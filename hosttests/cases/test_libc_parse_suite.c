/* @os01-test
 * id: test_libc_parse_suite
 * layer: host
 * subsystem: libc
 * timing: strict
 * tier: nightly
 * link: libc-parse-suite
 * framework: none
 * scenarios: [libc.stdlib.integer_conversions, libc.stdlib.float_parse, libc.stdio.scan_parse]
 */
/* Aggregated libc parse host suite (integer + float_parse + scan). */
#define HOSTTEST_SUITE_ID libc_parse_suite
#include "test_framework.h"
#include <math.h>

#ifdef OS01_FABS_PROBE_TU

/* ── the second translation unit of the fabs probe ──────────────────
 *
 * The SAME source, compiled with -DOS01_FABS_PROBE_TU, carries nothing
 * but this function: it includes <math.h> and calls fabs() exactly like
 * the test translation unit does.  It is compiled with -fno-builtin, so
 * the compiler's builtin cannot answer the call either — the header's
 * implementation is the only possible answer.
 *
 * Two translation units, one header, one definition: the link proves
 * that the header carries no duplicate definition, and it proves that
 * the implementation really lives in the header. */
int os01_fabs_probe_value(void)
{
    return (fabs(-3.5) == 3.5 && fabs(-0.0) == 0.0) ? 42 : 0;
}
#else

/* ══ Section 1: libc_integer ══ */
/*
 * test_libc_integer.c — libc-completion Task T10: integer conversion
 * boundaries and the intmax APIs.
 *
 * Two layers of evidence:
 *
 *  1. THE ORACLE TABLE — the shared table (hosttests/data/
 *     strtox_cases.h) is evaluated by the standalone glibc oracle
 *     (hosttests/oracle/strtox_oracle.c, a SEPARATE process compiled
 *     with no OS01 include paths, launched with popen()) and by THIS
 *     binary against the OS01 implementations.  Every line of the
 *     oracle's output must come back byte-identical from ours: values,
 *     endptr offsets and post-call errno for strtol / strtoull /
 *     strtoll / strtoumax.
 *
 *  2. TARGETED RED PROBES — the defects the old implementation had:
 *     strtoul("-1") was 1 (sign parsed but never applied); an
 *     overflowing run stopped scanning at the overflow point (endptr
 *     mid-digits); errno was polluted with EINVAL on no-conversion;
 *     strtoll was a truncation cast of strtol (LLONG boundary wrong).
 *     Each is asserted directly with exact endptr consumption, not
 *     just return values.
 *
 * The PRI macro compile-check: this file formats an intmax_t with
 * PRIdMAX — a type mismatch in the macros fails the build.
 */

#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <sys/wait.h>

#include "../data/strtox_cases.h"

/* PRI macros must format the intmax width (compile-time type check). */
_Static_assert(sizeof(intmax_t) == sizeof(long long),
               "PRIdMAX spells long long; intmax_t must match");
_Static_assert(sizeof(uintmax_t) == sizeof(unsigned long long),
               "PRIuMAX spells unsigned long long; uintmax_t must match");

/* ── oracle comparison ─────────────────────────────────────────────── */

/* One result tuple as text: L=<ld>/<errno> ULL=<llu>/<errno>
 * LL=<lld>/<off>/<errno> UM=<ju>/<off>/<errno> — the exact shape the
 * oracle prints (modulo the leading idx column). */
static void format_row(char *out, size_t cap, int i)
{
    int base = strtox_cases[i].base;
    const char *s = strtox_cases[i].input;

    errno = 0;
    long l = strtol(s, NULL, base);
    int el = errno;
    errno = 0;
    unsigned long long ull = strtoull(s, NULL, base);
    int eull = errno;

    char *e = NULL;
    errno = 0;
    long long ll = strtoll(s, &e, base);
    int ell = errno;
    long off_ll = e ? (long)(e - s) : -1;
    e = NULL;
    errno = 0;
    uintmax_t um = strtoumax(s, &e, base);
    int eum = errno;
    long off_um = e ? (long)(e - s) : -1;

    /* %llu with an explicit cast: the OS01 formatter does not speak
     * the %j length modifier yet (recorded as a vformatter gap), and
     * uintmax_t is long long wide here (static-asserted above). */
    snprintf(out, cap,
             "%d\tL=%ld/%d\tULL=%llu/%d\tLL=%lld/%ld/%d\tUM=%llu/%ld/%d\n",
             i, l, el, ull, eull, ll, off_ll, ell,
             (unsigned long long)um, off_um, eum);
}

static void test_oracle_table_agreement(void) {
    /* The oracle: a SEPARATE process, host glibc only (the make rule
     * compiles it with no OS01 include paths; the path is baked in by
     * -DSTRTOX_ORACLE_PATH=... and stays inside the build directory).
     * The pipe is read with the HOST's read() — our stdio must not
     * touch a glibc FILE, and this binary deliberately links no
     * descriptor mock, so plain fork/execv/read is the cleanest
     * boundary. */
#ifndef STRTOX_ORACLE_PATH
#define STRTOX_ORACLE_PATH "strtox_oracle-missing"
#endif
    static char out[16 * 1024];

    int fds[2];
    assert_eq(0, pipe(fds));
    int64_t pid = fork();
    if (pid == 0) {
        close(fds[0]);
        dup2(fds[1], 1);
        close(fds[1]);
        char *argv[2] = { STRTOX_ORACLE_PATH, NULL };
        execv(STRTOX_ORACLE_PATH, argv);
        _exit(127);
    }
    close(fds[1]);
    size_t total = 0;
    for (;;) {
        if (total + 1 >= sizeof(out)) break;
        ssize_t n = read(fds[0], out + total, sizeof(out) - 1 - total);
        if (n <= 0) break;
        total += (size_t)n;
    }
    close(fds[0]);
    out[total] = '\0';
    int st = -1;
    int64_t w = waitpid(pid, &st, 0);
    assert_true(w == pid && st == 0);            /* oracle exited 0 */
    assert_true(total > 0);                       /* oracle said something */

    /* compare row by row */
    char want[256], got[256];
    int mismatches = 0;
    const char *cursor = out;
    for (int i = 0; i < STRTOX_CASE_COUNT; i++) {
        format_row(got, sizeof(got), i);
        const char *nl = strchr(cursor, '\n');
        if (!nl) {
            printf("  [FAIL] oracle produced only %d of %d rows\n",
                   i, STRTOX_CASE_COUNT);
            mismatches++;
            break;
        }
        size_t len = (size_t)(nl - cursor) + 1;
        if (len >= sizeof(want)) len = sizeof(want) - 1;
        memcpy(want, cursor, len);
        want[len] = '\0';
        cursor = nl + 1;
        if (strcmp(want, got) != 0) {
            printf("  [FAIL] row %d (base=%d input=\"%s\")\n"
                   "         oracle: %s"
                   "         os01:   %s",
                   i, strtox_cases[i].base, strtox_cases[i].input,
                   want, got);
            mismatches++;
        }
    }
    if (*cursor != '\0') {
        printf("  [FAIL] oracle produced MORE rows than the table\n");
        mismatches++;
    }
    assert_eq(0, mismatches);
}

/* ── targeted probes of the old defects ────────────────────────────── */

static void test_strtoul_sign_wraps(void) {
    /* strtoul("-1") is ULONG_MAX by POSIX (the old code returned 1) */
    char *e = NULL;
    unsigned long v = strtoul("-1", &e, 10);
    assert_eq(ULONG_MAX, v);
    assert_eq(2, (long)(e - "-1"));
    v = strtoul("-18446744073709551615", NULL, 10);
    assert_eq(1, v);                    /* -(ULLONG_MAX-1) wraps to 1 */
}

static void test_overflow_scans_to_tail(void) {
    /* ERANGE, but endptr is the LAST possible position (the old code
     * stopped at the overflow point). */
    char *e = NULL;
    errno = 0;
    long v = strtol("922337203685477580842", &e, 10);
    assert_eq(LONG_MAX, v);
    assert_eq(ERANGE, errno);
    assert_eq(21, (long)(e - "922337203685477580842"));  /* every digit */

    e = NULL;
    errno = 0;
    v = strtol("123abc", &e, 10);
    assert_eq(123, v);
    assert_eq(0, errno);
    assert_eq(3, (long)(e - "123abc"));
}

static void test_errno_preserved_on_success_and_no_conversion(void) {
    /* no-conversion must leave errno alone (the old code set EINVAL) */
    errno = 7;
    assert_eq(0, strtol("abc", NULL, 10));
    assert_eq(7, errno);

    errno = 7;
    assert_eq(42, strtol("42", NULL, 10));
    assert_eq(7, errno);                /* success preserves it too */

    errno = 0;
    assert_eq(LONG_MAX, strtol("99999999999999999999", NULL, 10));
    assert_eq(ERANGE, errno);           /* overflow DOES set it */
}

static void test_strtoll_is_not_a_truncation_cast(void) {
    /* the old strtoll was (long long)strtol(...): the LLONG boundary
     * saturated at LONG_MAX first. */
    char *e = NULL;
    errno = 0;
    long long v = strtoll("9223372036854775807", &e, 10);
    assert_eq(LLONG_MAX, v);
    assert_eq(0, errno);
    assert_eq(19, (long)(e - "9223372036854775807"));

    errno = 0;
    v = strtoll("9223372036854775808", &e, 10);
    assert_eq(LLONG_MAX, v);
    assert_eq(ERANGE, errno);

    errno = 0;
    v = strtoll("-9223372036854775808", &e, 10);
    assert_eq(LLONG_MIN, v);
    assert_eq(0, errno);

    errno = 0;
    unsigned long long u = strtoull("18446744073709551615", &e, 10);
    assert_eq(ULLONG_MAX, u);
    assert_eq(0, errno);
    assert_eq(20, (long)(e - "18446744073709551615"));
}

static void test_0x_commit_rule_and_invalid_base(void) {
    /* "0xg" parses the "0" and leaves endptr at the 'x' (the old code
     * consumed both and reported full failure) */
    char *e = NULL;
    long v = strtol("0xg", &e, 16);
    assert_eq(0, v);
    assert_eq(1, (long)(e - "0xg"));

    v = strtol("0x", &e, 16);
    assert_eq(0, v);
    assert_eq(1, (long)(e - "0x"));

    v = strtol("0x1f", &e, 16);
    assert_eq(31, v);
    assert_eq(4, (long)(e - "0x1f"));

    /* invalid bases: 0 answer, EINVAL, and the caller's endptr is
     * left UNTOUCHED (glibc contract) — and no divide by zero (the
     * old code divided cutoff by base unchecked) */
    errno = 0;
    e = (char *)0x1234;
    v = strtol("12", &e, 1);
    assert_eq(0, v);
    assert_eq(EINVAL, errno);
    assert_eq((char *)0x1234, e);            /* untouched */

    errno = 0;
    v = strtol("12", &e, 37);
    assert_eq(0, v);
    assert_eq(EINVAL, errno);

    /* base 36 is legal and case-insensitive */
    assert_eq(1295, (long)strtol("zz", &e, 36));
    assert_eq(2, (long)(e - "zz"));
}

static void test_long_min_no_ub_and_intmax(void) {
    /* LONG_MIN via unsigned arithmetic (the old signed cutoff dance) */
    char *e = NULL;
    assert_eq(LONG_MIN, strtol("-9223372036854775808", &e, 10));
    assert_eq(20, (long)(e - "-9223372036854775808"));

    /* the intmax spellings (POSIX home <inttypes.h>) */
    errno = 0;
    intmax_t m = strtoimax("9223372036854775807", &e, 10);
    assert_eq(INTMAX_MAX, m);
    assert_eq(0, errno);

    errno = 0;
    m = strtoimax("-9223372036854775808", &e, 10);
    assert_eq(INTMAX_MIN, m);
    assert_eq(0, errno);

    errno = 0;
    uintmax_t u = strtoumax("18446744073709551615", &e, 10);
    assert_eq(UINTMAX_MAX, u);
    assert_eq(0, errno);
    assert_eq(20, (long)(e - "18446744073709551615"));

    /* atoll: the no-endptr convenience, LLONG range for real */
    assert_eq(-42, atoll("  -42xyz"));
    assert_eq(LLONG_MIN, atoll("-9223372036854775808"));
}

/* ── the absolute-value family ───────────────────────────────────── */

/* abs/labs/llabs are the PRODUCTION implementations of libc/stdlib/abs.c,
 * linked under the os01_ prefix (see the make rule): the host libc's
 * abs can never answer for them, and the link fails if the production
 * file did not define them at all.
 *
 * The values checked are the ordinary ones; the most negative value of
 * each type is deliberately NOT asserted, because C leaves its absolute
 * value undefined and this libc adds no saturating behaviour of its own. */
static void integer_abs_values(void)
{
    /* int */
    assert_eq(7, os01_abs(-7));
    assert_eq(0, os01_abs(0));
    assert_eq(7, os01_abs(7));

    /* long */
    assert_eq(7L, os01_labs(-7L));
    assert_eq(0L, os01_labs(0L));
    assert_eq(7L, os01_labs(7L));

    /* long long */
    assert_eq(7LL, os01_llabs(-7LL));
    assert_eq(0LL, os01_llabs(0LL));
    assert_eq(7LL, os01_llabs(7LL));

    /* the magnitude, not the sign: the result is never negative. */
    assert_true(os01_abs(-1) > 0);
    assert_true(os01_labs(-1L) > 0L);
    assert_true(os01_llabs(-1LL) > 0LL);
}

/* ══ Section 2: libc_float_parse ══ */
#include "../data/floatscan_cases.h"


/* baked in by the make rule; stays inside the profile build dir */
#ifndef FLOATSCAN_ORACLE_PATH
#define FLOATSCAN_ORACLE_PATH "floatscan_oracle-missing"
#endif

/* hex dump of a value's significant bytes (padding excluded) */
static void dump_hex(char *out, const void *v, int bytes)
{
    const unsigned char *p = v;
    for (int i = 0; i < bytes; i++)
        sprintf(out + 2 * i, "%02x", p[i]);
    out[2 * bytes] = '\0';
}

/* Run the row through OUR strtod/strtof/strtold and format the same
 * tuple shape the oracle prints. */
static void float_format_row(char *out, size_t cap, int i)
{
    const char *s = float_cases[i].input;

    errno = 0;
    float f = strtof(s, NULL);
    int ef = errno;

    errno = 0;
    double d = strtod(s, NULL);
    int ed = errno;

    char *e = NULL;
    errno = 0;
    long double ld = strtold(s, &e);
    int eld = errno;
    long off = e ? (long)(e - s) : -1;

    char hf[16], hd[32], hld[32];
    dump_hex(hf, &f, 4);
    dump_hex(hd, &d, 8);
    dump_hex(hld, &ld, 10);

    snprintf(out, cap,
             "%d\tf=%s/%d\td=%s/%d\tld=%s/%d\tof=%ld\n",
             i, hf, ef, hd, ed, hld, eld, off);
}

static void test_oracle_bit_pattern_agreement(void) {
    static char out[16 * 1024];

    int fds[2];
    assert_eq(0, pipe(fds));
    int64_t pid = fork();
    if (pid == 0) {
        close(fds[0]);
        dup2(fds[1], 1);
        close(fds[1]);
        char *argv[2] = { FLOATSCAN_ORACLE_PATH, NULL };
        execv(FLOATSCAN_ORACLE_PATH, argv);
        _exit(127);
    }
    close(fds[1]);
    size_t total = 0;
    for (;;) {
        if (total + 1 >= sizeof(out)) break;
        ssize_t n = read(fds[0], out + total, sizeof(out) - 1 - total);
        if (n <= 0) break;
        total += (size_t)n;
    }
    close(fds[0]);
    out[total] = '\0';
    int st = -1;
    int64_t w = waitpid(pid, &st, 0);
    assert_true(w == pid && st == 0);
    assert_true(total > 0);

    char want[256], got[256];
    int mismatches = 0;
    const char *cursor = out;
    for (int i = 0; i < FLOAT_CASE_COUNT; i++) {
        float_format_row(got, sizeof(got), i);
        const char *nl = strchr(cursor, '\n');
        if (!nl) {
            printf("  [FAIL] oracle produced only %d of %d rows\n",
                   i, FLOAT_CASE_COUNT);
            mismatches++;
            break;
        }
        size_t len = (size_t)(nl - cursor) + 1;
        if (len >= sizeof(want)) len = sizeof(want) - 1;
        memcpy(want, cursor, len);
        want[len] = '\0';
        cursor = nl + 1;
        if (strcmp(want, got) != 0) {
            printf("  [FAIL] row %d (input=\"%s\")\n"
                   "         oracle: %s"
                   "         os01:   %s",
                   i, float_cases[i].input, want, got);
            mismatches++;
        }
    }
    if (*cursor != '\0') {
        printf("  [FAIL] oracle produced MORE rows than the table\n");
        mismatches++;
    }
    assert_eq(0, mismatches);
}

static void test_long_double_keeps_extra_precision(void) {
    /* 35 significant digits: a double holds ~15.95, a long double
     * ~18.5 — the LONG DOUBLE must carry more of the tail than the
     * double does, and both must be exactly what glibc computes (the
     * oracle check pins them; here we pin the CONTRAST). */
    const char *s = "3.14159265358979323846264338327950288";
    double d = strtod(s, NULL);
    long double ld = strtold(s, NULL);

    /* long double is strictly finer than double here: widen the
     * double and the difference must be within half an LDBL ulp but
     * NONZERO at the LDBL_EPSILON scale. */
    long double dw = (long double)d;
    long double diff = ld - dw;
    assert_true(diff != 0.0L);           /* extra digits survived */
    /* the difference is bounded by the DOUBLE's rounding (half a
     * double ulp at π's scale), not by LDBL_EPSILON (a relative bound
     * at 1.0 — LDBL_EPSILON * 4 ≈ 4e-19 would be far too tight) */
    assert_true(__builtin_fabsl(diff) < DBL_EPSILON * 4.0);

    /* hex float exactness: 0x1.8p+1 is exactly 3.0 in every format */
    assert_eq(3.0, strtod("0x1.8p+1", NULL));
    assert_eq(3.0L, strtold("0x1.8p+1", NULL));

    /* LDBL boundary: LDBL_MAX's decimal prefix parses back to the
     * exact value.  The string is a CONSTANT — generating it with OUR
     * snprintf would test floatconv's %Le (which does not carry 21
     * digits yet), not the parser. */
    errno = 0;
    long double m = strtold("1.189731495357231765021e+4932", NULL);
    assert_eq(0, errno);
    assert_true(m == LDBL_MAX);
}

static void test_errno_and_consumption_contract(void) {
    errno = 7;
    assert_eq(0, strtod("abc", NULL));
    assert_eq(7, errno);                 /* no conversion: preserved */

    errno = 7;
    assert_eq(1, (int)strtod("1x", NULL));
    assert_eq(7, errno);                 /* success: preserved */

    /* "1e+" consumes exactly ONE character (the 'e' is un-gotten) */
    errno = 0;
    char *e = NULL;
    (void)strtod("1e+", &e);
    assert_eq(1, (long)(e - "1e+"));
    assert_eq(0, errno);

    /* overflow: inf + ERANGE */
    errno = 0;
    double inf = strtod("1e400", &e);
    assert_eq(ERANGE, errno);
    assert_true(inf > DBL_MAX);
    assert_eq(5, (long)(e - "1e400"));

    /* underflow: 0 + ERANGE */
    errno = 0;
    double zero = strtod("1e-400", NULL);
    assert_eq(ERANGE, errno);
    assert_eq(0, (int)zero);

    /* nothing consumed: endptr = nptr */
    e = NULL;
    (void)strtod("abc", &e);
    assert_eq(0, (long)(e - "abc"));
}

/* ── the absolute value of a binary64 ─────────────────────────────── */

/* The bit contract of fabs(): it clears the SIGN BIT of the binary64
 * representation, and that is exactly the whole contract:
 *
 *   -0.0   → +0.0     (the value stays zero, the sign bit is cleared)
 *   -Inf   → +Inf
 *   NaN    → NaN      (the payload survives, the sign bit is cleared)
 *   -7.5   → +7.5
 *
 * fabs() is renamed to os01_fabs in this translation unit (see the make
 * rule), so the host libc's fabs can never answer for it: the link
 * resolves the reference to the renamed production object of
 * usr/lib/libm.a.  The signbit()/isfinite() macros of the same header
 * are used unchanged. */
static void fabs_bit_contract(void) {
    union { double d; uint64_t u; } v;

    /* -0.0 → +0.0 */
    double nz = fabs(-0.0);
    assert_eq(0, (int)nz);
    assert_eq(0, signbit(nz));
    /* the input really was the negative zero */
    assert_eq(1, signbit(-0.0));

    /* -Inf → +Inf */
    double inf = fabs(-INFINITY);
    assert_true(inf == INFINITY);
    assert_eq(0, signbit(inf));
    assert_eq(1, signbit(-INFINITY));

    /* NaN: the payload survives, the sign bit is cleared.  The input is a
     * NEGATIVE quiet NaN with a payload of 1, so the result must be the
     * same NaN with the sign bit cleared. */
    v.u = 0xfff8000000000001ull;
    v.d = fabs(v.d);
    assert_true(v.u == 0x7ff8000000000001ull);
    if (v.u != 0x7ff8000000000001ull) {
        printf("  [FAIL] fabs(NaN) bits: got %016llx, want %016llx\n",
               (unsigned long long)v.u,
               (unsigned long long)0x7ff8000000000001ull);
    }
    /* and it is still a NaN */
    assert_eq(0, isfinite(v.d));

    /* ordinary magnitudes */
    assert_true(fabs(-7.5) == 7.5);
    assert_true(fabs(7.5) == 7.5);
    assert_true(fabs(-0.5) == 0.5);

    /* the second translation unit of the probe: it includes the same
     * header, calls the same function and is compiled with -fno-builtin.
     * It links, so the header carries exactly one definition. */
    extern int os01_fabs_probe_value(void);
    assert_eq(42, os01_fabs_probe_value());
}

/* ══ Section 3: libc_scan ══ */
/*
 * test_libc_scan.c — libc-completion Task T12: the in-memory scanf core.
 *
 * Layer 1 — THE ORACLE TABLE: the shared table
 * (hosttests/data/scan_cases.h) is evaluated by the standalone glibc
 * oracle (hosttests/oracle/scanf_oracle.c, a SEPARATE process compiled
 * with no OS01 include paths) and by THIS binary against the OS01
 * vsscanf/sscanf.  Both sides call the scan with four pointer arguments
 * and compare the raw bytes of every argument slot: the conversion
 * decides how many bytes are written, so a conversion that stores the
 * wrong type (the old sscanf.c wrote an int for %hhd), the wrong number
 * of bytes (a %3c that wrongly NUL-terminates) or into the wrong
 * argument (a suppressed conversion that wrongly consumed a va_arg)
 * all show up as a byte difference.
 *
 * Layer 2 — THE DIRECT ASSERTIONS: the properties the oracle cannot
 * pin (the deliberate divergences from glibc are asserted here, with
 * the reason): the width semantics, the typed stores, %n, the
 * suppression, the scan-set rules, the explicit termination on an
 * unsupported format and the guard-page check of the /proc maps line.
 *
 * NOTE: assert_eq() stringizes its expression into a printf format, so
 * every call whose format string contains a '%' is hoisted into a
 * variable first (a '%' inside the stringized expression would crash
 * the framework's failure-message formatter).
 */

#include <errno.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>

#include "../data/scan_cases.h"

/* baked in by the make rule; stays inside the profile build dir */
#ifndef SCANF_ORACLE_PATH
#define SCANF_ORACLE_PATH "scanf_oracle-missing"
#endif

/* The RED build (the stub that shipped before T12) has no vsscanf at
 * all; the vsscanf-only assertions are compiled out there so that the
 * RED run is a BEHAVIOURAL failure and not a link error. */
#ifdef SCAN_RED_STUB
#define HAVE_VSSCANF 0
#else
#define HAVE_VSSCANF 1
#endif

/* a slot is 8-byte aligned so that a double / long double store is
 * aligned the way the callee expects */
union scan_slot {
    unsigned char b[32];
    long         l;
    double       d;
    long double  ld;
};

#define POISON 0xA5

static void poison_slots(union scan_slot slot[4])
{
    memset(slot, POISON, sizeof(union scan_slot) * 4);
}

static void dump_slot(char *out, const union scan_slot *slot, int kind)
{
    for (int i = 0; i < SCAN_SLOT_BYTES; i++) {
        if (kind == SK_LDBL && i >= SCAN_LDBL_BYTES) {
            out[2 * i]     = 'x';
            out[2 * i + 1] = 'x';
            continue;
        }
        sprintf(out + 2 * i, "%02x", slot->b[i]);
    }
    out[2 * SCAN_SLOT_BYTES] = '\0';
}

/* build the canonical row of one case: id, count and the four slots */
static void build_case_row(char *out, size_t cap, int n,
                           union scan_slot slot[4], const unsigned char kinds[4],
                           const char *id)
{
    char hex[4][2 * SCAN_SLOT_BYTES + 1];

    for (int k = 0; k < 4; k++)
        dump_slot(hex[k], &slot[k], kinds[k]);
    snprintf(out, cap, "%s\t%d\t%s\t%s\t%s\t%s\n",
             id, n, hex[0], hex[1], hex[2], hex[3]);
}

/* the vsscanf entry point, with the four pointer arguments */
static int scan_v(const char *in, const char *fmt, ...)
{
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsscanf(in, fmt, ap);
    va_end(ap);
    return n;
}

static void test_oracle_byte_agreement(void) {
    static char out[16 * 1024];

    int fds[2];
    assert_eq(0, pipe(fds));
    int64_t pid = fork();
    if (pid == 0) {
        close(fds[0]);
        dup2(fds[1], 1);
        close(fds[1]);
        char *argv[2] = { (char *)SCANF_ORACLE_PATH, NULL };
        execv(SCANF_ORACLE_PATH, argv);
        _exit(127);
    }
    close(fds[1]);
    size_t total = 0;
    for (;;) {
        if (total + 1 >= sizeof(out)) break;
        ssize_t n = read(fds[0], out + total, sizeof(out) - 1 - total);
        if (n <= 0) break;
        total += (size_t)n;
    }
    close(fds[0]);
    out[total] = '\0';
    int st = -1;
    int64_t w = waitpid(pid, &st, 0);
    assert_true(w == pid && st == 0);
    assert_true(total > 0);

    int mismatches = 0;
    const char *cursor = out;
    for (int i = 0; i < SCAN_CASE_COUNT; i++) {
        char want[512], got[512];
        union scan_slot slot[4];

        const char *nl = strchr(cursor, '\n');
        if (!nl) {
            printf("  [FAIL] oracle produced only %d of %d rows\n",
                   i, SCAN_CASE_COUNT);
            mismatches++;
            break;
        }
        size_t len = (size_t)(nl - cursor) + 1;
        if (len >= sizeof(want)) len = sizeof(want) - 1;
        memcpy(want, cursor, len);
        want[len] = '\0';
        cursor = nl + 1;

        /* the OS01 side, through sscanf */
        poison_slots(slot);
        int n = sscanf(scan_cases[i].input, scan_cases[i].fmt,
                       &slot[0], &slot[1], &slot[2], &slot[3]);
        build_case_row(got, sizeof(got), n, slot, scan_cases[i].kinds,
                       scan_cases[i].id);

        if (strcmp(want, got) != 0) {
            printf("  [FAIL] case %d (id=%s)\n"
                   "         oracle: %s"
                   "         os01:   %s",
                   i, scan_cases[i].id, want, got);
            mismatches++;
        }

#if HAVE_VSSCANF
        /* and through vsscanf, which must answer identically */
        {
            char got_v[512];
            poison_slots(slot);
            int nv = scan_v(scan_cases[i].input, scan_cases[i].fmt,
                            &slot[0], &slot[1], &slot[2], &slot[3]);
            build_case_row(got_v, sizeof(got_v), nv, slot, scan_cases[i].kinds,
                           scan_cases[i].id);
            if (strcmp(want, got_v) != 0) {
                printf("  [FAIL] vsscanf case %d (id=%s)\n"
                       "         oracle: %s"
                       "         os01:   %s",
                       i, scan_cases[i].id, want, got_v);
                mismatches++;
            }
        }
#endif
    }
    if (*cursor != '\0') {
        printf("  [FAIL] oracle produced MORE rows than the table\n");
        mismatches++;
    }
    assert_eq(0, mismatches);
}

static void test_width_limits_the_scanned_input(void) {
    int a = 0, b = 0;
    int n;

    /* the width bounds the digits the conversion may consume */
    n = sscanf("12345", "%3d", &a);
    assert_eq(1, n);
    assert_eq(123, a);

    /* the rest of the field is still there for the next conversion */
    n = sscanf("12345", "%2d%d", &a, &b);
    assert_eq(2, n);
    assert_eq(12, a);
    assert_eq(345, b);

    /* the whitespace in front of the number is NOT counted against the
     * width (glibc: "   12345" with "%5d" is 12345) */
    n = sscanf("   12345", "%5d", &a);
    assert_eq(1, n);
    assert_eq(12345, a);

    /* a width of 0 means "no limit" */
    n = sscanf("12345", "%0d", &a);
    assert_eq(1, n);
    assert_eq(12345, a);

    /* the width also bounds a float field: "%5f" sees "3.141" */
    {
        float f = 0;
        n = sscanf("3.14159265", "%5f", &f);
        assert_eq(1, n);
        assert_true(f > 3.1409f && f < 3.1411f);
    }

    /* a width on %s is a MAXIMUM, and the NUL is written after it */
    {
        char buf[16];
        memset(buf, POISON, sizeof(buf));
        n = sscanf("hello world", "%5s", buf);
        assert_eq(1, n);
        assert_str_eq("hello", buf);
        assert_eq(0, buf[5]);
    }
    {
        char buf[16];
        memset(buf, POISON, sizeof(buf));
        n = sscanf("ab cd", "%5s", buf);
        assert_eq(1, n);
        assert_str_eq("ab", buf);
        assert_eq(0, buf[2]);
    }
}

static void test_length_modifier_stores(void) {
    signed char sc = 0;
    short sh = 0;
    int i = 0;
    long l = 0;
    long long ll = 0;
    intmax_t im = 0;
    size_t z = 0;
    ptrdiff_t pd = 0;
    unsigned long long ull = 0;
    long double ld = 0;
    int n;

    n = sscanf("127", "%hhd", &sc);
    assert_eq(1, n);
    assert_eq(127, (int)sc);

    n = sscanf("32767", "%hd", &sh);
    assert_eq(1, n);
    assert_eq(32767, (int)sh);

    n = sscanf("2147483648", "%d", &i);
    assert_eq(1, n);
    assert_eq(-2147483648, i);

    n = sscanf("4294967295", "%ld", &l);
    assert_eq(1, n);
    assert_eq(4294967295L, l);

    n = sscanf("-9223372036854775807", "%lld", &ll);
    assert_eq(1, n);
    assert_eq(-9223372036854775807LL, ll);

    /* %jd really is an intmax_t */
    n = sscanf("1234567890123", "%jd", &im);
    assert_eq(1, n);
    assert_eq(1234567890123LL, (long long)im);

    /* %zu really is a size_t (unsigned) */
    n = sscanf("18446744073709551615", "%zu", &z);
    assert_eq(1, n);
    assert_true(z == 18446744073709551615ULL);

    /* %td really is a ptrdiff_t (signed) */
    n = sscanf("-100", "%td", &pd);
    assert_eq(1, n);
    assert_eq(-100, (int)pd);

    /* %Lf really is a long double */
    n = sscanf("3.14159265358979323846", "%Lf", &ld);
    assert_eq(1, n);
    assert_true(ld > 3.141592653589793238L);
    assert_true(ld < 3.141592653589793239L);

    /* the unsigned spellings keep the full 64-bit value */
    n = sscanf("18446744073709551615", "%llu", &ull);
    assert_eq(1, n);
    assert_true(ull == 18446744073709551615ULL);
}

static void test_out_of_range_integer_stores(void) {
    long long ll = 0;
    int i = 0;
    int n;

    /* A magnitude that does NOT fit in 64 bits is out of range for every
     * target type: OS01 clamps it to the target's range (the maximum
     * for a positive value, the minimum for a negative one).  glibc
     * gives the same answer for its 8-byte signed targets (LONG_MIN),
     * and it agrees with this libc's own strto* convention (T10
     * saturates at LONG_MAX/LONG_MIN). */
    n = sscanf("-99999999999999999999", "%lld", &ll);
    assert_eq(1, n);
    assert_eq(-9223372036854775807LL - 1LL, ll);

    ll = 0;
    n = sscanf("99999999999999999999", "%lld", &ll);
    assert_eq(1, n);
    assert_eq(9223372036854775807LL, ll);

    /* the same rule for the 4-byte target */
    i = 0;
    n = sscanf("-99999999999999999999", "%d", &i);
    assert_eq(1, n);
    assert_eq(-2147483647 - 1, i);

    /* a magnitude that FITS in 64 bits but not in the target type is
     * TRUNCATED to the two's-complement low bits (glibc's answer for
     * the 1/2/4-byte targets: "%hhd" of "300" is 44) */
    {
        signed char c = 0;
        n = sscanf("300", "%hhd", &c);
        assert_eq(1, n);
        assert_eq(44, (int)c);
    }
    {
        short sh = 0;
        n = sscanf("70000", "%hd", &sh);
        assert_eq(1, n);
        assert_eq(4464, (int)sh);
    }
    {
        unsigned u = 0;
        n = sscanf("-1", "%u", &u);
        assert_eq(1, n);
        assert_eq(4294967295u, u);
    }
}

static void test_n_stores_the_consumed_length(void) {
    int v = 0;
    int n = -1;
    int r;

    /* %n stores the number of characters consumed so far ... */
    r = sscanf("123", "%d%n", &v, &n);
    assert_eq(1, r);
    assert_eq(123, v);
    assert_eq(3, n);

    /* ... and it does NOT count as a conversion */
    r = sscanf("123", "%d%n", &v, &n);
    assert_eq(1, r);
    r = sscanf("abc", "%n", &n);
    assert_eq(0, r);
    assert_eq(0, n);

    /* the whitespace the format skipped counts as consumed */
    r = sscanf("  abc", " %n", &n);
    assert_eq(0, r);
    assert_eq(2, n);
}

static void test_suppressed_conversion_takes_no_argument(void) {
    int v = 0;
    int n;

    /* the suppressed %d consumes NO argument: the %d behind it must
     * read the SECOND number */
    n = sscanf("5 7", "%*d %d", &v);
    assert_eq(1, n);
    assert_eq(7, v);

    /* a suppressed conversion that does not match does not count */
    v = 111;
    n = sscanf("x", "%*d", &v);
    assert_eq(0, n);
    assert_eq(111, v);
}

static void test_input_failure_and_matching_failure(void) {
    int v = 111;
    int n;

    /* an empty input is an input failure: EOF */
    n = sscanf("", "%d", &v);
    assert_eq(-1, n);
    assert_eq(111, v);

    /* a whitespace-only input is an input failure as well */
    n = sscanf("   ", "%d", &v);
    assert_eq(-1, n);

    /* a first character that does not match is a MATCHING failure: 0 */
    n = sscanf("abc", "%d", &v);
    assert_eq(0, n);
    assert_eq(111, v);

    /* after a completed conversion the count is kept */
    n = sscanf("1", "%d%d", &v, &v);
    assert_eq(1, n);
    assert_eq(1, v);
}

static void test_char_and_string_rules(void) {
    char buf[16];
    int n;

    /* %c does not skip whitespace */
    memset(buf, POISON, sizeof(buf));
    n = sscanf(" abc", "%c", buf);
    assert_eq(1, n);
    assert_eq(' ', buf[0]);
    assert_eq(POISON, buf[1] & 0xff);

    /* %3c reads three characters and does NOT NUL-terminate */
    memset(buf, POISON, sizeof(buf));
    n = sscanf("abc", "%3c", buf);
    assert_eq(1, n);
    assert_eq('a', buf[0]);
    assert_eq('b', buf[1]);
    assert_eq('c', buf[2]);
    assert_eq(POISON, buf[3] & 0xff);

    /* A %c whose width exceeds the remaining input is an input failure
     * in OS01: the characters read so far are stored, but the directive
     * never completes, so the conversion count is EOF.  glibc does not
     * fix this answer across versions (2.39 counts the conversion,
     * 2.42 returns EOF), so it cannot live in the shared oracle table
     * and is pinned here instead. */
    memset(buf, POISON, sizeof(buf));
    n = sscanf("ab", "%3c", buf);
    assert_eq(-1, n);
    assert_eq('a', buf[0]);
    assert_eq('b', buf[1]);
    assert_eq(POISON, buf[2] & 0xff);

    /* %s stops at the whitespace and leaves the NUL behind */
    memset(buf, POISON, sizeof(buf));
    n = sscanf("hello world", "%s", buf);
    assert_eq(1, n);
    assert_str_eq("hello", buf);
    assert_eq(0, buf[5]);

    /* the NUL lands right after the token */
    memset(buf, POISON, sizeof(buf));
    n = sscanf("ab cd", "%s", buf);
    assert_eq(1, n);
    assert_str_eq("ab", buf);
    assert_eq(0, buf[2]);
    assert_eq(POISON, buf[3] & 0xff);
}

static void test_scanset_rules(void) {
    char buf[16];
    int n;

    /* the negated set stops at the first excluded character */
    memset(buf, POISON, sizeof(buf));
    n = sscanf("a1b2", "%[^0-9]", buf);
    assert_eq(1, n);
    assert_str_eq("a", buf);
    assert_eq(0, buf[1]);

    /* a leading ']' is an ordinary character of the set */
    memset(buf, POISON, sizeof(buf));
    n = sscanf("]abc", "%[]]", buf);
    assert_eq(1, n);
    assert_str_eq("]", buf);

    /* a range */
    memset(buf, POISON, sizeof(buf));
    n = sscanf("abcde", "%[a-c]", buf);
    assert_eq(1, n);
    assert_str_eq("abc", buf);

    /* a set that does not match at all leaves the buffer alone */
    memset(buf, POISON, sizeof(buf));
    n = sscanf("xyz", "%[a-c]", buf);
    assert_eq(0, n);
    assert_eq(POISON, buf[0] & 0xff);

    /* the POSIX character classes (a POSIX feature glibc's scanf does
     * not implement — see the T12 report) */
    memset(buf, POISON, sizeof(buf));
    n = sscanf("abc1", "%[[:alpha:]]", buf);
    assert_eq(1, n);
    assert_str_eq("abc", buf);

    memset(buf, POISON, sizeof(buf));
    n = sscanf("123abc", "%[[:digit:]]", buf);
    assert_eq(1, n);
    assert_str_eq("123", buf);

    /* %[ does NOT skip leading whitespace: the '[' input item is "a
     * sequence of characters of exactly those in the set", so a leading
     * space that is not in the set is a MATCHING FAILURE — the count
     * stays 0 and the destination is left untouched (POSIX and glibc). */
    memset(buf, POISON, sizeof(buf));
    n = sscanf(" abc", "%[abc]", buf);
    assert_eq(0, n);
    assert_eq(POISON, buf[0] & 0xff);

    /* a whitespace-only input is a matching failure as well (NOT EOF) */
    memset(buf, POISON, sizeof(buf));
    n = sscanf("  ", "%[a-c]", buf);
    assert_eq(0, n);
    assert_eq(POISON, buf[0] & 0xff);

    /* a tab in front of the set is no different */
    memset(buf, POISON, sizeof(buf));
    n = sscanf(" \tabc", "%[abc]", buf);
    assert_eq(0, n);
    assert_eq(POISON, buf[0] & 0xff);

    /* the negated set does not skip the whitespace either */
    memset(buf, POISON, sizeof(buf));
    n = sscanf(" abc", "%[^ ]", buf);
    assert_eq(0, n);
    assert_eq(POISON, buf[0] & 0xff);

    /* a space that IS a member of the set is matched and stored */
    memset(buf, POISON, sizeof(buf));
    n = sscanf(" abc", "%[ abc]", buf);
    assert_eq(1, n);
    assert_str_eq(" abc", buf);

    /* an empty input is an input failure (EOF), as for every other
     * conversion that consumes input */
    memset(buf, POISON, sizeof(buf));
    n = sscanf("", "%[a-c]", buf);
    assert_eq(-1, n);
    assert_eq(POISON, buf[0] & 0xff);
}

static void test_literal_percent_and_pointer(void) {
    int v = 0;
    void *p = NULL;
    int n;

    /* a literal %% */
    n = sscanf("100%", "%d%%", &v);
    assert_eq(1, n);
    assert_eq(100, v);

    /* %p parses a hexadecimal pointer value */
    n = sscanf("0x7f001234", "%p", &p);
    assert_eq(1, n);
    assert_true(p == (void *)0x7f001234UL);

    /* trailing whitespace in the format matches any amount of input
     * whitespace, including none */
    n = sscanf("1   ", "%d   ", &v);
    assert_eq(1, n);
    assert_eq(1, v);
    n = sscanf("1", "%d   ", &v);
    assert_eq(1, n);
    assert_eq(1, v);
}

static void test_unsupported_format_terminates_explicitly(void) {
    int a = 0, b = 0;
    int n;

    /* an unknown conversion stops the scan: the conversion behind it is
     * NOT performed and no further argument is consumed */
    a = 0; b = 0;
    n = sscanf("1 2", "%d %q %d", &a, &b);
    assert_eq(1, n);
    assert_eq(1, a);
    assert_eq(0, b);

    /* an ILLEGAL length-modifier combination is rejected the same way
     * (glibc silently ignores the modifier; the task requires the
     * rejection) */
    a = 0; b = 0;
    n = sscanf("1 2", "%d %Ld %d", &a, &b);
    assert_eq(1, n);
    assert_eq(1, a);
    assert_eq(0, b);

    a = 0; b = 0;
    n = sscanf("1 2", "%d %ln %d", &a, &b);
    assert_eq(1, n);
    assert_eq(1, a);
    assert_eq(0, b);

    a = 0; b = 0;
    n = sscanf("1 2", "%d %hs %d", &a, &b);
    assert_eq(1, n);
    assert_eq(1, a);
    assert_eq(0, b);

    /* an unterminated scan set is rejected as well */
    a = 0; b = 0;
    n = sscanf("1 2", "%d %[abc %d", &a, &b);
    assert_eq(1, n);
    assert_eq(1, a);
    assert_eq(0, b);
}

static void test_proc_maps_style_line(void) {
    /* the /proc/<pid>/maps line the kernel test parses:
     *   "<start>-<end> <perms> ..." — the addresses are 64 bit and the
     * permission field is four characters wide */
    unsigned long start = 0, end = 0;
    char perm[8];
    const char *line = "7f1234567890-7f1234567abc r--p 00000000 00:00 0 \n";
    int fields;

    memset(perm, POISON, sizeof(perm));
    fields = sscanf(line, "%lx-%lx %4s", &start, &end, perm);
    assert_eq(3, fields);
    assert_true(start == 0x7f1234567890UL);
    assert_true(end == 0x7f1234567abcUL);
    assert_str_eq("r--p", perm);

    /* the legacy guard page must not fall into a parsed range */
    {
        const char *guarded = "20400000-20600000 rw-p 00000000 00:00 0 \n";
        unsigned long s2 = 0, e2 = 0;
        fields = sscanf(guarded, "%lx-%lx %4s", &s2, &e2, perm);
        assert_eq(3, fields);
        assert_true(s2 == 0x20400000UL);
        assert_true(e2 == 0x20600000UL);
        /* the guard page 0x600000 is OUTSIDE that range */
        assert_false(s2 <= 0x600000UL && 0x600000UL < e2);
    }
}

#if HAVE_VSSCANF
static void test_vsscanf_matches_sscanf(void) {
    int a = 0, b = 0;
    int va = 0, vb = 0;
    char buf1[16], buf2[16];
    int n1, n2;

    memset(buf1, POISON, sizeof(buf1));
    memset(buf2, POISON, sizeof(buf2));

    n1 = sscanf("42 7", "%d %d", &a, &b);
    n2 = scan_v("42 7", "%d %d", &va, &vb);
    assert_eq(n1, n2);
    assert_eq(a, va);
    assert_eq(b, vb);

    n1 = sscanf("hello", "%s", buf1);
    n2 = scan_v("hello", "%s", buf2);
    assert_eq(n1, n2);
    assert_str_eq(buf1, buf2);

    /* the EOF answer is the same through both entry points */
    n2 = scan_v("", "%d", &va);
    assert_eq(-1, n2);
    n2 = scan_v("abc", "%d", &va);
    assert_eq(0, n2);
}
#endif

HOST_CASE(HOSTTEST_SUITE_ID, test_oracle_table_agreement, NULL, test_oracle_table_agreement, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_strtoul_sign_wraps, NULL, test_strtoul_sign_wraps, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_overflow_scans_to_tail, NULL, test_overflow_scans_to_tail, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_errno_preserved_on_success_and_no_conversion, NULL, test_errno_preserved_on_success_and_no_conversion, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_strtoll_is_not_a_truncation_cast, NULL, test_strtoll_is_not_a_truncation_cast, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_0x_commit_rule_and_invalid_base, NULL, test_0x_commit_rule_and_invalid_base, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_long_min_no_ub_and_intmax, NULL, test_long_min_no_ub_and_intmax, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, integer_abs_values, NULL, integer_abs_values, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_oracle_bit_pattern_agreement, NULL, test_oracle_bit_pattern_agreement, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_long_double_keeps_extra_precision, NULL, test_long_double_keeps_extra_precision, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_errno_and_consumption_contract, NULL, test_errno_and_consumption_contract, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, fabs_bit_contract, NULL, fabs_bit_contract, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_oracle_byte_agreement, NULL, test_oracle_byte_agreement, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_width_limits_the_scanned_input, NULL, test_width_limits_the_scanned_input, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_length_modifier_stores, NULL, test_length_modifier_stores, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_out_of_range_integer_stores, NULL, test_out_of_range_integer_stores, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_n_stores_the_consumed_length, NULL, test_n_stores_the_consumed_length, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_suppressed_conversion_takes_no_argument, NULL, test_suppressed_conversion_takes_no_argument, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_input_failure_and_matching_failure, NULL, test_input_failure_and_matching_failure, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_char_and_string_rules, NULL, test_char_and_string_rules, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_scanset_rules, NULL, test_scanset_rules, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_literal_percent_and_pointer, NULL, test_literal_percent_and_pointer, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_unsupported_format_terminates_explicitly, NULL, test_unsupported_format_terminates_explicitly, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_proc_maps_style_line, NULL, test_proc_maps_style_line, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_vsscanf_matches_sscanf, NULL, test_vsscanf_matches_sscanf, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
#endif /* OS01_FABS_PROBE_TU */
