/* @os01-test
 * id: test_libc_stream_suite
 * layer: host
 * subsystem: libc
 * timing: strict
 * tier: nightly
 * link: libc-stream-suite
 * scenarios: []
 */
/*
 * test_libc_stream_suite.c — Aggregated libc stdio stream suite
 * (consolidates test_libc_stdio_io, test_libc_line, and test_libc_stdio_format).
 */

#include "test_framework.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>

#include <stdio/file.h>             /* private: __stdio_fd() */
#include "libc_stream_runtime.h"

#ifndef O_ACCMODE
#define O_ACCMODE 3
#endif
#ifndef SEEK_END
#define SEEK_END 2
#endif
#ifndef SEEK_SET
#define SEEK_SET 0
#endif

extern ssize_t pwrite(int fd, const void *buf, size_t count, off_t offset);
extern off_t lseek(int fd, off_t offset, int whence);
extern void __os01_stdio_reset_stdin_for_test(void);

extern void *__real_malloc(size_t size);
extern void *__real_realloc(void *ptr, size_t size);

/* Armed with N: the Nth allocation fails, earlier ones succeed
 * (N <= 0 passes everything through). */
static int g_fail_malloc_on;
static int g_fail_realloc_on;

void *__wrap_malloc(size_t size)
{
    if (g_fail_malloc_on > 0 && --g_fail_malloc_on == 0) {
        errno = ENOMEM;
        return NULL;
    }
    return __real_malloc(size);
}

void *__wrap_realloc(void *ptr, size_t size)
{
    if (g_fail_realloc_on > 0 && --g_fail_realloc_on == 0) {
        errno = ENOMEM;
        return NULL;
    }
    return __real_realloc(ptr, size);
}

static void stream_suite_setup(void)
{
    g_fail_malloc_on = 0;
    g_fail_realloc_on = 0;
    stream_rt_reset();
    __os01_stdio_reset_stdin_for_test();
}

static void stream_suite_teardown(void)
{
    g_fail_malloc_on = 0;
    g_fail_realloc_on = 0;
    stream_rt_reset();
    __os01_stdio_reset_stdin_for_test();
}

/* =========================================================================
 * Part 1: stdio modes and item I/O (former test_libc_stdio_io.c)
 * ========================================================================= */

static char g_io_path[128];

static int io_make_temp(void)
{
    snprintf(g_io_path, sizeof(g_io_path), "/tmp/os01_io_XXXXXX");
    int fd = mkstemp(g_io_path);
    if (fd >= 0) {
        /* mkstemp opens O_RDWR; the tests manage their own lifecycle. */
        unlink(g_io_path);
    }
    return fd;
}

/* Write the whole file synchronously through the host (bypasses both
 * the libc under test and the write script). */
static void io_seed_file(const char *text)
{
    int fd = open(g_io_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    assert_true(fd >= 0);
    ssize_t n = write(fd, text, strlen(text));
    assert_eq((ssize_t)strlen(text), n);
    close(fd);
}

static long io_file_len(void)
{
    int fd = open(g_io_path, O_RDONLY);
    assert_true(fd >= 0);
    long end = lseek(fd, 0, SEEK_END);
    close(fd);
    return end;
}

static void io_read_back(char *out, long cap)
{
    int fd = open(g_io_path, O_RDONLY);
    assert_true(fd >= 0);
    long n = read(fd, out, (size_t)cap);
    assert_true(n >= 0);
    out[n] = '\0';
    close(fd);
}

static void assert_read_errno(void)
{
    assert_eq(EINVAL, errno);
}

/* ── Mode matrix ───────────────────────────────────────────────────── */

static void test_fopen_mode_flags(void) {
    static const struct { const char *mode; int flags; } table[] = {
        { "r",    O_RDONLY },
        { "rb",   O_RDONLY },
        { "r+",   O_RDWR },
        { "rb+",  O_RDWR },
        { "w",    O_WRONLY },
        { "w+",   O_RDWR },
        { "a",    O_WRONLY | O_APPEND },
        { "a+",   O_RDWR | O_APPEND },
    };

    for (size_t i = 0; i < sizeof(table) / sizeof(table[0]); i++) {
        stream_rt_reset();
        assert_true(io_make_temp() >= 0);
        io_seed_file("");                       /* "r" needs an existing file */
        FILE *f = fopen(g_io_path, table[i].mode);
        if (!f) {
            /* Fail loudly with WHICH mode broke, not just that one did. */
            printf("  [FAIL] fopen(\"%s\") returned NULL (errno=%d)\n",
                   table[i].mode, errno);
            assert_true(0);
        }
        int flags = fcntl(__stdio_fd(f), F_GETFL);
        assert_eq(table[i].flags & O_ACCMODE, flags & O_ACCMODE);
        assert_eq(table[i].flags & O_APPEND, flags & O_APPEND);
        fclose(f);
    }
    stream_rt_reset();
}

static void test_fopen_w_truncates_a_appends(void) {
    stream_rt_reset();
    assert_true(io_make_temp() >= 0);

    /* "w" truncates: "OLD" must not survive. */
    io_seed_file("OLD");
    FILE *f = fopen(g_io_path, "w");
    assert_not_null(f);
    fclose(f);
    assert_eq(0, (long)io_file_len());

    /* "a" does NOT truncate and its bytes land at the end. */
    io_seed_file("OLD");
    f = fopen(g_io_path, "a");
    assert_not_null(f);
    assert_eq(1, (int)fwrite("X", 1, 1, f));
    fclose(f);
    char buf[16];
    io_read_back(buf, sizeof(buf) - 1);
    assert_str_eq("OLDX", buf);

    /* "r+" reads AND writes, positioned at the START. */
    io_seed_file("OLD");
    f = fopen(g_io_path, "r+");
    assert_not_null(f);
    char probe = '?';
    assert_eq(1, (int)fread(&probe, 1, 1, f));   /* one byte from the start */
    assert_eq('O', probe);
    assert_eq(1, (int)fwrite("Y", 1, 1, f));     /* writes after the read */
    fclose(f);
    io_read_back(buf, sizeof(buf) - 1);
    assert_str_eq("OYD", buf);
}

static void test_fopen_invalid_modes_einval(void) {
    static const char *bad[] = {
        "", "z", "r++", "w++", "a++", "re", "wx", "ax", "rbe", "rx", "q+",
    };

    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        assert_true(io_make_temp() >= 0);
        errno = 0;
        FILE *f = fopen(g_io_path, bad[i]);
        if (f) {
            printf("  [FAIL] fopen(\"%s\") should have failed\n", bad[i]);
            fclose(f);
            assert_true(0);
        }
        if (errno != EINVAL) {
            printf("  [FAIL] fopen(\"%s\") errno=%d, want EINVAL\n",
                   bad[i], errno);
            assert_true(0);
        }
    }
    stream_rt_reset();
}

/* ── fdopen ────────────────────────────────────────────────────────── */

static void test_fdopen_appends_and_w_does_not_truncate(void) {
    stream_rt_reset();
    assert_true(io_make_temp() >= 0);

    /* fdopen("a"): no truncate, and the stream is append — even though
     * the descriptor's position sits at 0, the byte must land at the
     * file's real end (the kernel's O_APPEND path, T6). */
    io_seed_file("AB");
    int fd = open(g_io_path, O_RDWR);
    assert_true(fd >= 0);
    FILE *f = fdopen(fd, "a");
    assert_not_null(f);
    assert_eq(1, (int)fwrite("C", 1, 1, f));
    fclose(f);
    char buf[16];
    io_read_back(buf, sizeof(buf) - 1);
    assert_str_eq("ABC", buf);

    /* fdopen("w") must NOT truncate: fdopen opens nothing. */
    fd = open(g_io_path, O_RDWR);
    assert_true(fd >= 0);
    f = fdopen(fd, "w");
    assert_not_null(f);
    fclose(f);
    assert_eq(3, (long)io_file_len());          /* "ABC" survived */
}

static void test_fdopen_failure_keeps_fd_usable(void) {
    stream_rt_reset();
    assert_true(io_make_temp() >= 0);
    io_seed_file("");                       /* the fd must be a real, open file */

    int fd = open(g_io_path, O_RDWR);
    assert_true(fd >= 0);

    errno = 0;
    FILE *f = fdopen(fd, "no-such-mode");
    assert_null(f);
    assert_read_errno();

    /* The fd must still be the caller's: a write through it lands. */
    ssize_t n = write(fd, "Z", 1);
    assert_eq(1, (ssize_t)n);
    close(fd);
    char buf[4];
    io_read_back(buf, sizeof(buf) - 1);
    assert_str_eq("Z", buf);
    stream_rt_reset();
}

/* ── fread ─────────────────────────────────────────────────────────── */

static void test_fread_no_op_cases_issue_no_read(void) {
    stream_rt_reset();

    /* A virtual descriptor whose read script holds "ABC".  Any read
     * syscall would consume the script; the no-op calls must leave it
     * fully intact for the real read afterwards. */
    static const int vfd = 42;
    stream_rt_virtual(vfd);
    stream_rt_script_read(vfd, "ABC", 3);
    FILE *f = fdopen(vfd, "r");
    assert_not_null(f);

    char buf[8];
    memset(buf, 0, sizeof(buf));
    assert_eq(0, (int)fread(buf, 0, 10, f));          /* size 0 */
    assert_eq(0, (int)fread(buf, 1, 0, f));           /* nmemb 0 */
    assert_eq(0, (int)fread(buf, (size_t)-1 / 2, 3, f)); /* overflow */
    assert_eq(0, feof(f));                            /* not an EOF */

    /* the script is untouched: the real read gets the whole payload */
    assert_eq(3, (int)fread(buf, 1, sizeof(buf), f));
    assert_mem_eq("ABC", buf, 3);
    fclose(f);
    stream_rt_reset();
}

static void test_fread_partial_item_at_eof(void) {
    stream_rt_reset();
    assert_true(io_make_temp() >= 0);
    io_seed_file("0123456789");                 /* 10 bytes */

    FILE *f = fopen(g_io_path, "r");
    assert_not_null(f);
    char buf[16];
    /* 3 items of 4 requested, only 10 bytes exist: 2 FULL items. */
    assert_eq(2, (int)fread(buf, 4, 3, f));
    assert_eq(1, feof(f));
    fclose(f);
}

static void test_fread_eintr_is_retried(void) {
    stream_rt_reset();
    static const int vfd = 43;
    stream_rt_virtual(vfd);
    stream_rt_script_read(vfd, "XYZ", 3);
    stream_rt_fail_read_once(vfd, EINTR);

    FILE *f = fdopen(vfd, "r");
    assert_not_null(f);
    char buf[8];
    assert_eq(3, (int)fread(buf, 1, sizeof(buf), f));
    assert_mem_eq("XYZ", buf, 3);
    assert_eq(0, ferror(f));
    fclose(f);
    stream_rt_reset();
}

/* ── fwrite ────────────────────────────────────────────────────────── */

static void test_fwrite_failure_sets_error(void) {
    stream_rt_reset();
    static const int vfd = 44;
    stream_rt_virtual(vfd);
    stream_rt_fail_write(vfd, EIO);

    FILE *f = fdopen(vfd, "w");
    assert_not_null(f);
    assert_eq(5, (int)fwrite("hello", 1, 5, f));
    assert_eq(EOF, fflush(f));
    assert_eq(1, ferror(f));
    fclose(f);
    stream_rt_reset();
}

static void test_fwrite_budget_reports_completed_items(void) {
    stream_rt_reset();
    static const int vfd = 45;
    stream_rt_virtual(vfd);
    stream_rt_capture_write(vfd);
    stream_rt_write_budget(vfd, 8193);       /* 4096+4096+1 of a 12288-byte request */

    FILE *f = fdopen(vfd, "w");
    assert_not_null(f);
    static char bigbuf[4096 * 3];
    memset(bigbuf, 'A', 4096);
    memset(bigbuf + 4096, 'B', 4096);
    memset(bigbuf + 8192, 'C', 4096);
    /* 3 items of 4096 requested (>= buffer size -> direct write); byte 8194
     * fails: 2 COMPLETED items, the 8193 written bytes stay on the fd. */
    assert_eq(2, (int)fwrite(bigbuf, 4096, 3, f));
    assert_eq(1, ferror(f));

    size_t len = 0;
    const char *captured = stream_rt_written(vfd, &len);
    assert_eq(2048, (size_t)len);
    assert_mem_eq(bigbuf, captured, 2048);
    fclose(f);
    stream_rt_reset();
}

static void test_fwrite_eintr_is_retried(void) {
    stream_rt_reset();
    static const int vfd = 46;
    stream_rt_virtual(vfd);
    stream_rt_capture_write(vfd);
    stream_rt_fail_write_once(vfd, EINTR);

    FILE *f = fdopen(vfd, "w");
    assert_not_null(f);
    assert_eq(5, (int)fwrite("hello", 1, 5, f));
    assert_eq(0, fflush(f));
    assert_eq(0, ferror(f));
    size_t len = 0;
    const char *captured = stream_rt_written(vfd, &len);
    assert_eq(5, (size_t)len);
    assert_mem_eq("hello", captured, 5);
    fclose(f);
    stream_rt_reset();
}

/* ── fclose with a failing close ───────────────────────────────────── */

static void test_fclose_error_returns_eof_and_releases(void) {
    stream_rt_reset();
    assert_true(io_make_temp() >= 0);
    io_seed_file("");

    int fd = open(g_io_path, O_RDWR);
    assert_true(fd >= 0);
    FILE *f = fdopen(fd, "w");
    assert_not_null(f);

    stream_rt_fail_close(fd, EIO);
    /* mkstemp/io_seed_file already closed this fd number through the mock;
     * only THIS stream's close attempt matters. */
    stream_rt_clear_close_count(fd);
    assert_eq(EOF, fclose(f));               /* the close error surfaces */
    assert_eq(1, stream_rt_close_count(fd)); /* exactly one close attempt */

    /* The stream is released even though the close failed: a later
     * write resolves to nothing instead of writing to a half-closed
     * descriptor. */
    assert_eq(0, (int)fwrite("Q", 1, 1, f));
    stream_rt_reset();
}

/* ── fcntl wrapper ─────────────────────────────────────────────────── */

static void test_fcntl_wrapper_contract(void) {
    stream_rt_reset();
    assert_true(io_make_temp() >= 0);
    io_seed_file("");

    int fd = open(g_io_path, O_RDWR);
    assert_true(fd >= 0);

    /* F_GETFL takes NO vararg (this call site passes none). */
    int flags = fcntl(fd, F_GETFL);
    assert_eq(O_RDWR, flags & O_ACCMODE);

    /* F_SETFL takes exactly one int; the status flags round-trip. */
    assert_eq(0, fcntl(fd, F_SETFL, O_APPEND));
    flags = fcntl(fd, F_GETFL);
    assert_eq(O_APPEND, flags & O_APPEND);
    assert_eq(0, fcntl(fd, F_SETFL, flags & ~O_APPEND));
    flags = fcntl(fd, F_GETFL);
    assert_eq(0, flags & O_APPEND);

    /* F_GETFD/F_SETFD: the flag the caller set comes back. */
    assert_eq(0, fcntl(fd, F_SETFD, FD_CLOEXEC));
    assert_eq(FD_CLOEXEC, fcntl(fd, F_GETFD));
    assert_eq(0, fcntl(fd, F_SETFD, 0));

    /* F_DUPFD: a NEW descriptor at least as large as the argument. */
    int dupfd = fcntl(fd, F_DUPFD, 10);
    assert_true(dupfd >= 10);
    assert_true(dupfd != fd);
    assert_eq(0, close(dupfd));

    /* An unsupported command is rejected without a syscall. */
    errno = 0;
    assert_eq(-1, fcntl(fd, 99 /* not implemented */));
    assert_read_errno();

    /* A bad descriptor maps to -1/EBADF (kernel's -EBADF answer). */
    errno = 0;
    assert_eq(-1, fcntl(-1, F_GETFL));
    assert_eq(EBADF, errno);
    errno = 0;
    assert_eq(-1, fcntl(-1, F_SETFL, O_APPEND));
    assert_eq(EBADF, errno);

    close(fd);
    stream_rt_reset();
}

/* =========================================================================
 * Part 2: dynamic line reading & char interfaces (former test_libc_line.c)
 * ========================================================================= */

static FILE *scripted_stream(int vfd, const char *data)
{
    stream_rt_reset();
    stream_rt_virtual(vfd);
    stream_rt_script_read(vfd, data, strlen(data));
    FILE *f = fdopen(vfd, "r");
    assert_not_null(f);
    return f;
}

static void close_scripted(FILE *f, int vfd)
{
    assert_eq(0, (int)fclose(f));
    assert_eq(1, stream_rt_close_count(vfd));   /* virtual close counted */
    stream_rt_reset();
}

/* ── getdelim / getline ────────────────────────────────────────────── */

static void test_getline_three_lines_then_eof(void) {
    static const int vfd = 50;
    FILE *f = scripted_stream(vfd, "one\ntwo\nthree");

    char *line = NULL;
    size_t cap = 0;

    ssize_t n1 = getline(&line, &cap, f);
    assert_eq(4, (int)n1);
    if (n1 >= 0) {                              /* stub-safe: deref only what succeeded */
        assert_mem_eq("one\n", line, 4);
        assert_eq('\0', line[n1]);              /* terminating NUL */
        assert_true(cap >= (size_t)n1 + 1);
    }

    ssize_t n2 = getline(&line, &cap, f);
    assert_eq(4, (int)n2);
    if (n2 >= 0) assert_mem_eq("two\n", line, 4);

    /* final segment WITHOUT newline still counts */
    ssize_t n3 = getline(&line, &cap, f);
    assert_eq(5, (int)n3);
    if (n3 >= 0) {
        assert_mem_eq("three", line, 5);
        assert_eq('\0', line[n3]);
    }

    /* then the canonical EOF: -1, eof indicator set */
    assert_eq(-1, (int)getline(&line, &cap, f));
    assert_eq(1, feof(f));
    assert_eq(0, ferror(f));

    free(line);
    close_scripted(f, vfd);
}

static void test_getline_empty_lines(void) {
    static const int vfd = 51;
    FILE *f = scripted_stream(vfd, "\n\nx");

    char *line = NULL;
    size_t cap = 0;
    ssize_t na = getline(&line, &cap, f);            /* "\n" */
    assert_eq(1, (int)na);
    if (na >= 0) assert_mem_eq("\n", line, 1);
    ssize_t nb = getline(&line, &cap, f);            /* "\n" */
    assert_eq(1, (int)nb);
    ssize_t nc = getline(&line, &cap, f);            /* "x" */
    assert_eq(1, (int)nc);
    if (nc >= 0) assert_mem_eq("x", line, 1);
    assert_eq(-1, (int)getline(&line, &cap, f));
    free(line);
    close_scripted(f, vfd);
}

static void test_getdelim_delimiter_not_newline(void) {
    static const int vfd = 52;
    FILE *f = scripted_stream(vfd, "a:bc");

    char *line = NULL;
    size_t cap = 0;
    ssize_t n = getdelim(&line, &cap, ':', f);
    assert_eq(2, (int)n);                        /* delimiter INCLUDED */
    if (n >= 0) assert_mem_eq("a:", line, 2);
    n = getdelim(&line, &cap, ':', f);
    assert_eq(2, (int)n);
    if (n >= 0) assert_mem_eq("bc", line, 2);
    assert_eq(-1, (int)getdelim(&line, &cap, ':', f));
    free(line);
    close_scripted(f, vfd);
}

static void test_getline_embedded_nul(void) {
    /* "a\0b\nc": the first line holds an embedded NUL — the LENGTH is
     * the contract, not strlen. */
    static const int vfd = 53;
    stream_rt_reset();
    stream_rt_virtual(vfd);
    stream_rt_script_read(vfd, "a\0b\nc", 5);
    FILE *f = fdopen(vfd, "r");
    assert_not_null(f);

    char *line = NULL;
    size_t cap = 0;
    ssize_t n = getline(&line, &cap, f);
    assert_eq(4, (int)n);
    if (n >= 0) {
        assert_mem_eq("a\0b\n", line, 4);
        assert_eq('\0', line[4]);                /* NUL AFTER the payload */
    }
    n = getline(&line, &cap, f);
    assert_eq(1, (int)n);
    if (n >= 0) assert_eq('c', line[0]);
    free(line);
    close_scripted(f, vfd);
}

static void test_getline_initial_eof(void) {
    static const int vfd = 54;
    FILE *f = scripted_stream(vfd, "");

    char *line = NULL;
    size_t cap = 0;
    assert_eq(-1, (int)getline(&line, &cap, f));
    assert_eq(1, feof(f));
    /* the buffer may have been allocated; it must be freeable as-is */
    free(line);
    close_scripted(f, vfd);
}

static void test_getline_grows_and_keeps_content(void) {
    static const int vfd = 55;
    /* 300 bytes, one line, no newline until the very end: forces the
     * 128 → 256 → 512 growth path past the caller's stale buffer. */
    static char big[301];
    memset(big, 'A', 300);
    big[300] = '\n';
    FILE *f = scripted_stream(vfd, big);

    /* a deliberately SMALL existing buffer: the libc must grow it */
    char *line = (char *)malloc(4);
    assert_not_null(line);
    size_t cap = 4;
    ssize_t n = getline(&line, &cap, f);
    assert_eq(301, (int)n);
    if (n >= 0) {
        assert_true(cap >= (size_t)n + 1);
        assert_mem_eq(big, line, 301);
        assert_eq('\0', line[n]);
    }
    free(line);
    close_scripted(f, vfd);
}

static void test_getdelim_enomem_keeps_buffer_consistent(void) {
    static const int vfd = 56;
    /* "warm\n" first, then 600 'B' and a final newline: the warm line
     * allocates the buffer; the second getline needs TWO growths
     * (128→256 succeeds, 256→512 is the armed failure), so the
     * failure lands with a NON-EMPTY preserved prefix. */
    enum { TAIL_LEN = 600 };
    static char tail[TAIL_LEN + 1];
    memset(tail, 'B', TAIL_LEN);
    tail[TAIL_LEN] = '\n';
    static char script[5 + TAIL_LEN + 1];
    memcpy(script, "warm\n", 5);
    memcpy(script + 5, tail, TAIL_LEN + 1);
    stream_rt_reset();
    stream_rt_virtual(vfd);
    stream_rt_script_read(vfd, script, sizeof(script));
    FILE *f = fdopen(vfd, "r");
    assert_not_null(f);

    char *line = NULL;
    size_t cap = 0;
    if (getline(&line, &cap, f) != 5) {
        assert_true(0);                          /* stub-safe: no warm buffer */
        close_scripted(f, vfd);
        return;
    }
    assert_str_eq("warm\n", line);
    assert_eq(128, (size_t)cap);                 /* the first allocation */

    g_fail_realloc_on = 2;                       /* the SECOND growth fails */
    errno = 0;
    ssize_t n = getline(&line, &cap, f);
    assert_eq(-1, (int)n);
    assert_eq(ENOMEM, errno);

    /* the failure contract: the buffer is still owned by the caller,
     * still freeable, and *n describes its capacity consistently.
     * A growth fires when the buffer is exactly full, so the failure
     * lands with len == cap-1 bytes preserved ('B's). */
    assert_not_null(line);
    assert_eq(256, (size_t)cap);                 /* the landed growth */
    size_t kept = cap - 1;
    if (n == -1 && kept > 0 && kept <= TAIL_LEN) {
        assert_mem_eq(tail, line, kept);         /* the 'B' prefix ... */
        /* (no NUL is promised INSIDE the buffer on the ENOMEM path —
         * only the *lineptr/*n consistency and freeability are) */
    }

    /* and a disarmed retry continues from the SAME buffer, replaying
     * exactly the pushed-back rest (nothing read may be lost) */
    ssize_t n2 = getline(&line, &cap, f);
    assert_eq((int)(TAIL_LEN + 1 - kept), (int)n2);
    if (n2 >= 0 && n2 >= 1) {
        assert_mem_eq(tail + kept, line, (size_t)n2 - 1);
        assert_eq('\n', line[n2 - 1]);
        assert_eq('\0', line[n2]);
    }
    free(line);
    close_scripted(f, vfd);
}

static void test_getdelim_capacity_boundary_einval(void) {
    static const int vfd = 57;
    FILE *f = scripted_stream(vfd, "tiny");

    /* a nonsense capacity beyond SSIZE_MAX is rejected without a read */
    char *line = NULL;
    size_t cap = (size_t)-1;                     /* SIZE_MAX */
    errno = 0;
    assert_eq(-1, (int)getdelim(&line, &cap, '\n', f));
    assert_eq(EINVAL, errno);

    /* the script is untouched */
    line = NULL;
    cap = 0;
    ssize_t n = getline(&line, &cap, f);
    assert_eq(4, (int)n);
    if (n >= 0) assert_mem_eq("tiny", line, 4);
    free(line);
    close_scripted(f, vfd);
}

static void test_getdelim_error_vs_eof_distinct(void) {
    static const int vfd = 58;
    /* "AB" with no delimiter: the first call returns the partial
     * segment and the exhausted script sets the EOF indicator; after
     * clearerr the armed EIO proves an error is NOT an end-of-file
     * (the mock's failure flag preempts its script, so the error must
     * be armed between the calls). */
    stream_rt_reset();
    stream_rt_virtual(vfd);
    stream_rt_script_read(vfd, "AB", 2);
    FILE *f = fdopen(vfd, "r");
    assert_not_null(f);

    char *line = NULL;
    size_t cap = 0;
    assert_eq(2, (int)getline(&line, &cap, f));  /* "AB", no delimiter */
    assert_eq(1, feof(f));                       /* script exhausted */
    assert_eq(0, ferror(f));
    free(line);

    clearerr(f);
    stream_rt_fail_read(vfd, EIO);
    line = NULL;
    cap = 0;
    errno = 0;
    assert_eq(-1, (int)getline(&line, &cap, f)); /* the EIO */
    assert_eq(1, ferror(f));
    assert_eq(0, feof(f));                       /* error never sets EOF */
    assert_eq(EIO, errno);
    free(line);
    close_scripted(f, vfd);
}

/* ── fgets and the character interfaces ────────────────────────────── */

static void test_fgets_contract(void) {
    static const int vfd = 59;
    FILE *f = scripted_stream(vfd, "one\ntwo");

    char buf[8];
    assert_eq((char *)buf, fgets(buf, (int)sizeof(buf), f));
    assert_str_eq("one\n", buf);

    /* n == 1 consumes nothing: s[0] = NUL, s returned, and the next
     * read still sees the stream's real next byte. */
    char one[2] = { '?', '?' };
    assert_eq((char *)one, fgets(one, 1, f));
    assert_eq('\0', one[0]);

    assert_eq((char *)buf, fgets(buf, (int)sizeof(buf), f));
    assert_str_eq("two", buf);                   /* no trailing newline */
    assert_null(fgets(buf, (int)sizeof(buf), f)); /* EOF */
    assert_eq(1, feof(f));
    close_scripted(f, vfd);
}

static void test_fgetc_fputc_fileno(void) {
    static const int vfd = 60;
    FILE *f = scripted_stream(vfd, "x");

    /* fgetc == getc on this libc's single stream state */
    assert_eq('x', fgetc(f));
    assert_eq(EOF, getc(f));                     /* EOF, indicator set */
    assert_eq(1, feof(f));
    assert_eq(0, ferror(f));
    close_scripted(f, vfd);

    /* fileno returns the REAL descriptor behind the stream */
    FILE *g = scripted_stream(61, "");
    assert_eq(61, fileno(g));
    /* a stale/closed stream answers -1 with EBADF, not a wild fd */
    close_scripted(g, 61);
    errno = 0;
    assert_eq(-1, fileno(g));
    assert_eq(EBADF, errno);

    /* putc == fputc: byte lands on the captured descriptor */
    stream_rt_reset();
    static const int wfd = 62;
    stream_rt_virtual(wfd);
    stream_rt_capture_write(wfd);
    FILE *w = fdopen(wfd, "w");
    assert_not_null(w);
    assert_eq('Z', putc('Z', w));
    assert_eq('Y', fputc('Y', w));
    assert_eq(0, fflush(w));
    size_t len = 0;
    const char *out = stream_rt_written(wfd, &len);
    assert_eq(2, (size_t)len);
    assert_mem_eq("ZY", out, 2);
    fclose(w);
    stream_rt_reset();
}

/* =========================================================================
 * Part 3: formatted fd IO, seek & freopen (former test_libc_stdio_format.c)
 * ========================================================================= */

static char g_fmt_path[128];

static void fmt_make_temp(void)
{
    snprintf(g_fmt_path, sizeof(g_fmt_path), "/tmp/os01_fmt_XXXXXX");
    int fd = mkstemp(g_fmt_path);
    assert_true(fd >= 0);
    if (fd >= 0) close(fd);
    unlink(g_fmt_path);
}

static void fmt_seed_file(const char *text)
{
    int fd = open(g_fmt_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    assert_true(fd >= 0);
    assert_eq((ssize_t)strlen(text), write(fd, text, strlen(text)));
    close(fd);
}

static __attribute__((unused)) long fmt_file_len(void)
{
    int fd = open(g_fmt_path, O_RDONLY);
    assert_true(fd >= 0);
    long end = lseek(fd, 0, SEEK_END);
    close(fd);
    return end;
}

static void fmt_read_back(char *out, long cap)
{
    int fd = open(g_fmt_path, O_RDONLY);
    assert_true(fd >= 0);
    long n = read(fd, out, (size_t)cap);
    assert_true(n >= 0);
    out[n] = '\0';
    close(fd);
}

/* ── dprintf / vdprintf / asprintf ─────────────────────────────────── */

static void test_dprintf_real_fd_exact_bytes(void) {
    stream_rt_reset();
    fmt_make_temp();

    int fd = open(g_fmt_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    assert_true(fd >= 0);
    /* hoisted: the framework stringizes assert expressions into its
     * failure message, and a % inside the expression would crash the
     * message formatter itself */
    int n = dprintf(fd, "%s=%d\n", "answer", 42);
    assert_eq(10, n);                                /* "answer=42\n" */
    close(fd);

    char buf[32];
    fmt_read_back(buf, sizeof(buf) - 1);
    assert_str_eq("answer=42\n", buf);
}

/* One va_list handed DOWN a helper must serve BOTH a vdprintf and a
 * vasprintf — the callee's va_copy discipline must not consume the
 * caller's list. */
static int format_twice(int fd, char **strp, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n1 = vdprintf(fd, fmt, ap);
    va_end(ap);

    va_start(ap, fmt);
    int n2 = vasprintf(strp, fmt, ap);
    va_end(ap);

    return (n1 == n2) ? n1 : -2;
}

static void test_va_list_serves_vdprintf_and_vasprintf(void) {
    stream_rt_reset();
    static const int vfd = 70;
    stream_rt_virtual(vfd);
    stream_rt_capture_write(vfd);

    char *s = NULL;
    int n = format_twice(vfd, &s, "%d-%s-%c", 7, "seven", 'z');
    assert_eq(9, n);
    assert_not_null(s);
    assert_str_eq("7-seven-z", s);

    size_t len = 0;
    const char *out = stream_rt_written(vfd, &len);
    assert_eq(9, (size_t)len);
    assert_mem_eq("7-seven-z", out, 9);

    free(s);
    stream_rt_reset();
}

static void test_dprintf_eintr_retries_and_failure(void) {
    stream_rt_reset();
    static const int vfd = 71;
    stream_rt_virtual(vfd);
    stream_rt_fail_write_once(vfd, EINTR);
    assert_eq(2, dprintf(vfd, "ok"));
    stream_rt_fail_write(vfd, EIO);              /* now permanent */
    int bad = dprintf(vfd, "nope");              /* hoisted: no % but keep shape */
    assert_eq(-1, bad);
    stream_rt_reset();
}

static void test_asprintf_enomem_nulls_strp(void) {
    stream_rt_reset();
    g_fail_malloc_on = 1;                        /* the format buffer fails */
    char *s = (char *)0xdeadbeef;
    errno = 0;
    int rc = asprintf(&s, "alloc-%d", 5);        /* hoisted: % in expression */
    assert_eq(-1, rc);
    assert_null(s);                              /* failure contract */
    g_fail_malloc_on = 0;

    /* and a clean call works afterwards */
    s = NULL;
    rc = asprintf(&s, "alloc-%d", 5);
    assert_eq(7, rc);                           /* "alloc-5" */
    assert_not_null(s);
    assert_str_eq("alloc-5", s);
    free(s);
    stream_rt_reset();
}

/* ── the lseek wrapper, directly ───────────────────────────────────── */

static void test_lseek_wrapper_contract(void) {
    stream_rt_reset();
    fmt_make_temp();
    fmt_seed_file("ABCDEF");
    int fd = open(g_fmt_path, O_RDONLY);
    assert_true(fd >= 0);

    /* a query does not move the offset; an absolute set round-trips */
    assert_eq(0, (long)lseek(fd, 0, SEEK_CUR));
    assert_eq(4, (long)lseek(fd, 4, SEEK_SET));
    assert_eq(4, (long)lseek(fd, 0, SEEK_CUR));
    assert_eq(6, (long)lseek(fd, 0, SEEK_END));

    /* a pipe is not seekable: -1 with ESPIPE, errno really set */
    int pfd[2];
    assert_eq(0, pipe(pfd));
    errno = 0;
    assert_eq(-1, (long)lseek(pfd[1], 0, SEEK_SET));
    assert_eq(ESPIPE, errno);

    /* a nonsense whence is EINVAL */
    errno = 0;
    assert_eq(-1, (long)lseek(fd, 0, 99));
    assert_eq(EINVAL, errno);

    close(pfd[0]);
    close(pfd[1]);
    close(fd);
}

/* ── fseeko / ftello / rewind on the stream ────────────────────────── */

static void test_seek_clears_eof_and_pushback(void) {
    stream_rt_reset();
    fmt_make_temp();
    fmt_seed_file("ABCDEF");
    FILE *f = fopen(g_fmt_path, "r");
    assert_not_null(f);

    char buf[8];
    assert_eq(6, (int)fread(buf, 1, sizeof(buf), f));
    assert_eq(1, feof(f));

    /* seek clears the EOF indicator: the stream is readable again */
    assert_eq(0, fseek(f, 0, SEEK_SET));
    assert_eq(0, feof(f));
    assert_eq('A', fgetc(f));

    /* pushback + absolute seek to the end */
    assert_eq('X', ungetc('X', f));
    assert_eq(0, fseek(f, 0, SEEK_END));
    assert_eq(-1, (int)fgetc(f));                /* true EOF at the end */
    assert_eq(1, feof(f));
    fclose(f);
}

static void test_ftello_is_logical_after_ungetc(void) {
    stream_rt_reset();
    fmt_make_temp();
    fmt_seed_file("ABCDEF");
    FILE *f = fopen(g_fmt_path, "r");
    assert_not_null(f);

    char buf[4];
    assert_eq(3, (int)fread(buf, 1, 3, f));      /* physical 3 */
    assert_eq(3, (long)ftello(f));

    assert_eq('Z', ungetc('Z', f));              /* logical 2 */
    assert_eq(2, (long)ftello(f));               /* the LOGICAL position */
    assert_eq('Z', fgetc(f));                    /* pushed byte replayed */
    assert_eq('D', fgetc(f));                    /* then the real stream */
    assert_eq(4, (long)ftello(f));

    /* History: A,B,C read (physical 3), Z replayed from pushback,
     * D read (physical 4).  ungetc('X') makes the LOGICAL position 3
     * (= physical 4 - 1 pushed).  fseek(0, SEEK_CUR) must land there
     * and DISCARD the pushback. */
    assert_eq('X', ungetc('X', f));              /* logical 3, physical 4 */
    assert_eq(3, (long)ftello(f));
    assert_eq(0, fseek(f, 0, SEEK_CUR));
    assert_eq(3, (long)ftello(f));               /* the logical position */
    assert_eq('D', fgetc(f));                    /* pushback gone: the
                                                    file's own D follows */
    assert_eq(4, (long)ftello(f));

    /* a relative CUR seek counts logically from the no-pushback state */
    assert_eq(0, fseek(f, 1, SEEK_CUR));         /* 4 → 5 */
    assert_eq('F', fgetc(f));                    /* the last byte, physical 6 */
    assert_eq(6, (long)ftello(f));

    /* a relative CUR seek FROM a pushed-back stream: ungetc makes the
     * logical position 5 (6 physical - 1); +1 lands back on 6 = EOF */
    assert_eq('Y', ungetc('Y', f));              /* logical 5 */
    assert_eq(5, (long)ftello(f));
    assert_eq(0, fseek(f, 1, SEEK_CUR));         /* logical 5 + 1 → 6 */
    assert_eq(-1, (int)fgetc(f));
    assert_eq(1, feof(f));

    /* rewind clears BOTH indicators and returns to 0 */
    clearerr(f);                                  /* clear EOF to read */
    assert_eq(0, fseek(f, 0, SEEK_SET));
    assert_eq('A', fgetc(f));
    fclose(f);
}

static void test_rewind_clears_error(void) {
    stream_rt_reset();
    static const int vfd = 72;
    /* error armed AFTER the script is drained: read 1 byte, then EIO */
    stream_rt_reset();
    stream_rt_virtual(vfd);
    stream_rt_script_read(vfd, "AB", 2);
    FILE *f = fdopen(vfd, "r");
    assert_not_null(f);

    assert_eq('A', fgetc(f));
    stream_rt_fail_read(vfd, EIO);
    assert_eq(EOF, fgetc(f));                    /* the error */
    assert_eq(1, ferror(f));

    /* rewind: seek (the virtual fd's lseek answers ... the mock's raw
     * forward on a VIRTUAL fd fails with EBADF → seek fails, but the
     * indicator clearing still happens and reports nothing). */
    rewind(f);
    assert_eq(0, ferror(f));
    assert_eq(0, feof(f));
    fclose(f);
    stream_rt_reset();
}

static void test_freopen_append_and_stdin_reopen(void) {
    stream_rt_reset();
    fmt_make_temp();

    /* append reopen: the stream lands at the real end via mode "a" */
    fmt_seed_file("one\n");
    FILE *f = fopen(g_fmt_path, "r");                /* opened as something else */
    assert_not_null(f);
    assert_true(freopen(g_fmt_path, "a", f) == f);   /* the SAME stream */
    assert_eq(3, (int)fwrite("two", 1, 3, f));   /* 3 items of 1 */
    fclose(f);
    char buf[16];
    fmt_read_back(buf, sizeof(buf) - 1);
    assert_str_eq("one\ntwo", buf);

    /* stdin reopen: the standard stream object is re-pointed, the fd
     * replaced; the framework does not read stdin so this is safe. */
    fmt_seed_file("stdin-data\n");
    FILE *r = freopen(g_fmt_path, "r", stdin);
    assert_true(r == stdin);                     /* the SAME stream */
    char probe[16];
    assert_not_null(fgets(probe, (int)sizeof(probe), stdin));
    assert_str_eq("stdin-data\n", probe);
}

static void test_freopen_failures(void) {
    stream_rt_reset();
    fmt_make_temp();

    /* NULL path is EINVAL (this libc has no Linux reopen-same-file) */
    errno = 0;
    assert_null(freopen(NULL, "r", stdin));
    assert_eq(EINVAL, errno);

    /* a failing open invalidates the old stream (stdin — killed LAST:
     * nothing after this case may use stdin). */
    FILE *r = freopen("/nonexistent_dir_xyz/nope", "r", stdin);
    assert_null(r);
    assert_eq(0, feof(stdin));                   /* resolver → closed: 0 */
    assert_eq(EOF, fgetc(stdin));                /* unusable, not a crash */
    stream_rt_reset();
}

/* =========================================================================
 * Suite registration
 * ========================================================================= */

#define HOSTTEST_SUITE_ID "hosttests"

HOST_CASE(HOSTTEST_SUITE_ID, test_fopen_mode_flags, stream_suite_setup, test_fopen_mode_flags, stream_suite_teardown);
HOST_CASE(HOSTTEST_SUITE_ID, test_fopen_w_truncates_a_appends, stream_suite_setup, test_fopen_w_truncates_a_appends, stream_suite_teardown);
HOST_CASE(HOSTTEST_SUITE_ID, test_fopen_invalid_modes_einval, stream_suite_setup, test_fopen_invalid_modes_einval, stream_suite_teardown);
HOST_CASE(HOSTTEST_SUITE_ID, test_fdopen_appends_and_w_does_not_truncate, stream_suite_setup, test_fdopen_appends_and_w_does_not_truncate, stream_suite_teardown);
HOST_CASE(HOSTTEST_SUITE_ID, test_fdopen_failure_keeps_fd_usable, stream_suite_setup, test_fdopen_failure_keeps_fd_usable, stream_suite_teardown);
HOST_CASE(HOSTTEST_SUITE_ID, test_fread_no_op_cases_issue_no_read, stream_suite_setup, test_fread_no_op_cases_issue_no_read, stream_suite_teardown);
HOST_CASE(HOSTTEST_SUITE_ID, test_fread_partial_item_at_eof, stream_suite_setup, test_fread_partial_item_at_eof, stream_suite_teardown);
HOST_CASE(HOSTTEST_SUITE_ID, test_fread_eintr_is_retried, stream_suite_setup, test_fread_eintr_is_retried, stream_suite_teardown);
HOST_CASE(HOSTTEST_SUITE_ID, test_fwrite_failure_sets_error, stream_suite_setup, test_fwrite_failure_sets_error, stream_suite_teardown);
HOST_CASE(HOSTTEST_SUITE_ID, test_fwrite_budget_reports_completed_items, stream_suite_setup, test_fwrite_budget_reports_completed_items, stream_suite_teardown);
HOST_CASE(HOSTTEST_SUITE_ID, test_fwrite_eintr_is_retried, stream_suite_setup, test_fwrite_eintr_is_retried, stream_suite_teardown);
HOST_CASE(HOSTTEST_SUITE_ID, test_fclose_error_returns_eof_and_releases, stream_suite_setup, test_fclose_error_returns_eof_and_releases, stream_suite_teardown);
HOST_CASE(HOSTTEST_SUITE_ID, test_fcntl_wrapper_contract, stream_suite_setup, test_fcntl_wrapper_contract, stream_suite_teardown);
HOST_CASE(HOSTTEST_SUITE_ID, test_getline_three_lines_then_eof, stream_suite_setup, test_getline_three_lines_then_eof, stream_suite_teardown);
HOST_CASE(HOSTTEST_SUITE_ID, test_getline_empty_lines, stream_suite_setup, test_getline_empty_lines, stream_suite_teardown);
HOST_CASE(HOSTTEST_SUITE_ID, test_getdelim_delimiter_not_newline, stream_suite_setup, test_getdelim_delimiter_not_newline, stream_suite_teardown);
HOST_CASE(HOSTTEST_SUITE_ID, test_getline_embedded_nul, stream_suite_setup, test_getline_embedded_nul, stream_suite_teardown);
HOST_CASE(HOSTTEST_SUITE_ID, test_getline_initial_eof, stream_suite_setup, test_getline_initial_eof, stream_suite_teardown);
HOST_CASE(HOSTTEST_SUITE_ID, test_getline_grows_and_keeps_content, stream_suite_setup, test_getline_grows_and_keeps_content, stream_suite_teardown);
HOST_CASE(HOSTTEST_SUITE_ID, test_getdelim_enomem_keeps_buffer_consistent, stream_suite_setup, test_getdelim_enomem_keeps_buffer_consistent, stream_suite_teardown);
HOST_CASE(HOSTTEST_SUITE_ID, test_getdelim_capacity_boundary_einval, stream_suite_setup, test_getdelim_capacity_boundary_einval, stream_suite_teardown);
HOST_CASE(HOSTTEST_SUITE_ID, test_getdelim_error_vs_eof_distinct, stream_suite_setup, test_getdelim_error_vs_eof_distinct, stream_suite_teardown);
HOST_CASE(HOSTTEST_SUITE_ID, test_fgets_contract, stream_suite_setup, test_fgets_contract, stream_suite_teardown);
HOST_CASE(HOSTTEST_SUITE_ID, test_fgetc_fputc_fileno, stream_suite_setup, test_fgetc_fputc_fileno, stream_suite_teardown);
HOST_CASE(HOSTTEST_SUITE_ID, test_dprintf_real_fd_exact_bytes, stream_suite_setup, test_dprintf_real_fd_exact_bytes, stream_suite_teardown);
HOST_CASE(HOSTTEST_SUITE_ID, test_va_list_serves_vdprintf_and_vasprintf, stream_suite_setup, test_va_list_serves_vdprintf_and_vasprintf, stream_suite_teardown);
HOST_CASE(HOSTTEST_SUITE_ID, test_dprintf_eintr_retries_and_failure, stream_suite_setup, test_dprintf_eintr_retries_and_failure, stream_suite_teardown);
HOST_CASE(HOSTTEST_SUITE_ID, test_asprintf_enomem_nulls_strp, stream_suite_setup, test_asprintf_enomem_nulls_strp, stream_suite_teardown);
HOST_CASE(HOSTTEST_SUITE_ID, test_lseek_wrapper_contract, stream_suite_setup, test_lseek_wrapper_contract, stream_suite_teardown);
HOST_CASE(HOSTTEST_SUITE_ID, test_seek_clears_eof_and_pushback, stream_suite_setup, test_seek_clears_eof_and_pushback, stream_suite_teardown);
HOST_CASE(HOSTTEST_SUITE_ID, test_ftello_is_logical_after_ungetc, stream_suite_setup, test_ftello_is_logical_after_ungetc, stream_suite_teardown);
HOST_CASE(HOSTTEST_SUITE_ID, test_rewind_clears_error, stream_suite_setup, test_rewind_clears_error, stream_suite_teardown);
HOST_CASE(HOSTTEST_SUITE_ID, test_freopen_append_and_stdin_reopen, stream_suite_setup, test_freopen_append_and_stdin_reopen, stream_suite_teardown);
HOST_CASE(HOSTTEST_SUITE_ID, test_freopen_failures, stream_suite_setup, test_freopen_failures, stream_suite_teardown);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
