/* test_event_trace.c — testd-only guest tool for the /proc/trace acceptance (OSREF-5 ①).
 *
 *   capture PATH            one open of /proc/trace, read to EOF into PATH;
 *                           prints the byte count once both files are closed
 *   chunk PATH OFFSET LEN   write [OFFSET, OFFSET+LEN) of PATH raw to stdout
 *   access                  check /proc/trace's read-only open/seek contract
 *   futex                   one waiter + one waker thread; prints "wait_tid wake_tid"
 *   absent                  tracing compiled out: /proc/trace must be ENOENT
 *
 * access and absent also print "proc:" followed by /proc's entries other
 * than the task directories, sorted, for the host to compare the listings
 * of traced and untraced kernels.
 */

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/futex.h>
#include <sys/stat.h>
#include <sys/thread.h>
#include <time.h>
#include <unistd.h>

#define TRACE_PATH "/proc/trace"
#define CHUNK_MAX 8192
/* The waker retries once per millisecond for at most five seconds. */
#define WAKE_MAX_ATTEMPTS 5000

#define CHECK(cond, ...)                                              \
    do {                                                              \
        if (!(cond)) {                                                \
            fprintf(stderr, "%s: ", argv_tag);                        \
            fprintf(stderr, __VA_ARGS__);                             \
            fprintf(stderr, "\n");                                    \
            return 1;                                                 \
        }                                                             \
    } while (0)

static const char *argv_tag = "test_event_trace";

static int write_all(int fd, const void *buf, size_t len)
{
    const char *p = buf;
    while (len > 0) {
        int64_t n = write(fd, p, len);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (n == 0) {
            errno = EIO;
            return -1;
        }
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

static int parse_u64(const char *s, uint64_t *out)
{
    if (!s || !*s)
        return -1;
    uint64_t v = 0;
    for (; *s; s++) {
        if (*s < '0' || *s > '9')
            return -1;
        unsigned d = (unsigned)(*s - '0');
        if (v > (UINT64_MAX - d) / 10)
            return -1;
        v = v * 10 + d;
    }
    *out = v;
    return 0;
}

/* capture PATH: exactly one open of the trace, read to EOF. */
static int cmd_capture(const char *path)
{
    int src = open(TRACE_PATH, O_RDONLY);
    CHECK(src >= 0, "capture: open %s: errno=%d", TRACE_PATH, errno);
    int dst = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (dst < 0) {
        fprintf(stderr, "%s: capture: open %s: errno=%d\n", argv_tag, path, errno);
        close(src);
        return 1;
    }

    static char buf[CHUNK_MAX];
    uint64_t total = 0;
    for (;;) {
        int64_t n = read(src, buf, sizeof(buf));
        if (n < 0) {
            fprintf(stderr, "%s: capture: read: errno=%d\n", argv_tag, errno);
            goto fail;
        }
        if (n == 0)
            break;
        if (write_all(dst, buf, (size_t)n) != 0) {
            fprintf(stderr, "%s: capture: write: errno=%d\n", argv_tag, errno);
            goto fail;
        }
        total += (uint64_t)n;
    }
    if (close(src) != 0 || close(dst) != 0) {
        fprintf(stderr, "%s: capture: close: errno=%d\n", argv_tag, errno);
        return 1;
    }
    printf("%llu\n", (unsigned long long)total);
    return 0;

fail:
    close(src);
    close(dst);
    return 1;
}

/* chunk PATH OFFSET LEN: the bytes, and only those, on stdout. */
static int cmd_chunk(const char *path, const char *off_s, const char *len_s)
{
    uint64_t off, len;
    CHECK(parse_u64(off_s, &off) == 0 && parse_u64(len_s, &len) == 0,
          "chunk: bad range %s %s", off_s, len_s);
    CHECK(len > 0 && len <= CHUNK_MAX, "chunk: length %llu outside 1..%d",
          (unsigned long long)len, CHUNK_MAX);

    int fd = open(path, O_RDONLY);
    CHECK(fd >= 0, "chunk: open %s: errno=%d", path, errno);
    struct stat st;
    CHECK(fstat(fd, &st) == 0, "chunk: fstat %s: errno=%d", path, errno);
    CHECK(st.st_size >= 0 && off <= (uint64_t)st.st_size && len <= (uint64_t)st.st_size - off,
          "chunk: range %llu+%llu outside %s (%lld bytes)",
          (unsigned long long)off, (unsigned long long)len, path, (long long)st.st_size);
    CHECK(lseek(fd, (int64_t)off, SEEK_SET) == (int64_t)off,
          "chunk: seek to %llu: errno=%d", (unsigned long long)off, errno);

    static char buf[CHUNK_MAX];
    uint64_t done = 0;
    while (done < len) {
        int64_t n = read(fd, buf + done, len - done);
        CHECK(n > 0, "chunk: short read at %llu: errno=%d", (unsigned long long)(off + done), errno);
        done += (uint64_t)n;
    }
    close(fd);
    CHECK(write_all(STDOUT_FILENO, buf, (size_t)len) == 0, "chunk: write: errno=%d", errno);
    return 0;
}

/* Whole file through an already open descriptor (the offset is left at EOF). */
static char *read_all(int fd, uint64_t *len_out)
{
    uint64_t cap = CHUNK_MAX, len = 0;
    char *buf = malloc(cap);
    if (!buf)
        return NULL;
    for (;;) {
        if (len == cap) {
            cap *= 2;
            char *grown = realloc(buf, cap);
            if (!grown) {
                free(buf);
                return NULL;
            }
            buf = grown;
        }
        int64_t n = read(fd, buf + len, cap - len);
        if (n < 0) {
            free(buf);
            return NULL;
        }
        if (n == 0)
            break;
        len += (uint64_t)n;
    }
    *len_out = len;
    return buf;
}

static int expect_open_refused(int flags, const char *what)
{
    errno = 0;
    int fd = open(TRACE_PATH, flags);
    if (fd >= 0) {
        close(fd);
        CHECK(false, "access: %s: open succeeded", what);
    }
    CHECK(errno == EACCES, "access: %s: errno=%d, expected EACCES", what, errno);
    return 0;
}

/* /proc's entries other than the task directories, sorted. */
#define PROC_MAX_ENTRIES 128
static char *g_proc_names[PROC_MAX_ENTRIES];
static size_t g_proc_count;

static int cmp_names(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static int read_proc_entries(void)
{
    g_proc_count = 0;
    DIR *dir = opendir("/proc");
    CHECK(dir != NULL, "opendir /proc: errno=%d", errno);
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        const char *name = entry->d_name;
        if (name[0] >= '0' && name[0] <= '9')
            continue;                 /* task directories differ per boot */
        CHECK(g_proc_count < PROC_MAX_ENTRIES, "more than %d /proc entries", PROC_MAX_ENTRIES);
        g_proc_names[g_proc_count] = strdup(name);
        CHECK(g_proc_names[g_proc_count] != NULL, "out of memory");
        g_proc_count++;
    }
    closedir(dir);
    qsort(g_proc_names, g_proc_count, sizeof(g_proc_names[0]), cmp_names);
    return 0;
}

static bool proc_lists_trace(void)
{
    for (size_t i = 0; i < g_proc_count; i++) {
        if (strcmp(g_proc_names[i], "trace") == 0)
            return true;
    }
    return false;
}

static void print_proc_entries(void)
{
    printf("proc:");
    for (size_t i = 0; i < g_proc_count; i++)
        printf(" %s", g_proc_names[i]);
    printf("\n");
}

/* access: the read-only, immutable-per-open contract seen from user space. */
static int cmd_access(void)
{
    CHECK(expect_open_refused(O_WRONLY, "O_WRONLY") == 0, "unreachable");
    CHECK(expect_open_refused(O_RDWR, "O_RDWR") == 0, "unreachable");
    CHECK(expect_open_refused(O_RDONLY | O_TRUNC, "O_RDONLY|O_TRUNC") == 0, "unreachable");
    CHECK(expect_open_refused(O_WRONLY | O_TRUNC, "O_WRONLY|O_TRUNC") == 0, "unreachable");
    CHECK(expect_open_refused(O_RDWR | O_TRUNC, "O_RDWR|O_TRUNC") == 0, "unreachable");

    int a = open(TRACE_PATH, O_RDONLY);
    CHECK(a >= 0, "access: O_RDONLY open: errno=%d", errno);

    uint64_t len = 0;
    char *whole = read_all(a, &len);
    CHECK(whole != NULL && len >= 64, "access: first read failed (errno=%d)", errno);

    /* dup shares the file and therefore the position. */
    int b = dup(a);
    CHECK(b >= 0, "access: dup: errno=%d", errno);
    char p[8], q[8];
    CHECK(lseek(b, 0, SEEK_SET) == 0, "access: SEEK_SET 0: errno=%d", errno);
    CHECK(read(a, p, 8) == 8, "access: read via the original: errno=%d", errno);
    CHECK(read(b, q, 8) == 8, "access: read via the dup: errno=%d", errno);
    CHECK(memcmp(p, whole, 8) == 0 && memcmp(q, whole + 8, 8) == 0,
          "access: dup reads do not continue the same snapshot");
    CHECK(lseek(a, 0, SEEK_CUR) == 16, "access: shared offset is not 16 after 8+8 bytes");

    /* SEEK_SET through the dup moves the shared position; a read-back matches. */
    CHECK(lseek(b, 16, SEEK_SET) == 16, "access: SEEK_SET 16: errno=%d", errno);
    CHECK(read(a, q, 8) == 8 && memcmp(q, whole + 16, 8) == 0,
          "access: SEEK_SET read-back differs");

    /* Segmented re-read equals the first one. */
    CHECK(lseek(a, 0, SEEK_SET) == 0, "access: rewind: errno=%d", errno);
    char seg[37];
    for (uint64_t off = 0; off < len; off += sizeof(seg)) {
        uint64_t want = (len - off < sizeof(seg)) ? len - off : sizeof(seg);
        CHECK(read(a, seg, want) == (int64_t)want, "access: segment at %llu: errno=%d",
              (unsigned long long)off, errno);
        CHECK(memcmp(seg, whole + off, (size_t)want) == 0,
              "access: segment at %llu differs from the first read", (unsigned long long)off);
    }
    CHECK(read(a, seg, 1) == 0, "access: read past the end did not return 0");

    /* The node size is 0 and shared: SEEK_END must not consult it. */
    errno = 0;
    CHECK(lseek(a, 0, SEEK_END) == -1 && errno == EINVAL,
          "access: SEEK_END errno=%d, expected EINVAL", errno);

    /* Overflow-checked SEEK_CUR; a failed seek leaves the position alone. */
    CHECK(lseek(a, INT64_MAX, SEEK_SET) == INT64_MAX, "access: SEEK_SET INT64_MAX: errno=%d", errno);
    errno = 0;
    CHECK(lseek(a, 1, SEEK_CUR) == -1 && errno == EINVAL,
          "access: SEEK_CUR overflow errno=%d, expected EINVAL", errno);
    CHECK(lseek(a, 0, SEEK_CUR) == INT64_MAX, "access: failed SEEK_CUR moved the position");
    CHECK(lseek(a, 0, SEEK_SET) == 0, "access: rewind: errno=%d", errno);
    errno = 0;
    CHECK(lseek(a, -1, SEEK_CUR) == -1 && errno == EINVAL,
          "access: negative SEEK_CUR errno=%d, expected EINVAL", errno);
    CHECK(lseek(a, 0, SEEK_CUR) == 0, "access: failed negative SEEK_CUR moved the position");

    /* A position past the end is legal and reads nothing. */
    CHECK(lseek(a, (int64_t)len + 100, SEEK_SET) == (int64_t)len + 100,
          "access: seek past the end: errno=%d", errno);
    CHECK(read(a, seg, 8) == 0, "access: read past the end did not return 0");

    CHECK(close(b) == 0 && close(a) == 0, "access: close: errno=%d", errno);
    free(whole);
    CHECK(read_proc_entries() == 0, "unreachable");
    CHECK(proc_lists_trace(), "access: /proc does not list 'trace' although it opens");
    printf("access ok\n");
    print_proc_entries();
    return 0;
}

/* futex: a waiter with a timeout and a waker in the same process. */
static int g_futex_word;
static pid_t g_wait_tid;
static pid_t g_wake_tid;

static void *waiter_fn(void *arg)
{
    (void)arg;
    g_wait_tid = gettid();
    int rc = futex_wait_timeout(&g_futex_word, 0, 5ULL * 1000ULL * 1000ULL * 1000ULL);
    return (void *)(intptr_t)(rc == 0 ? 0 : 1);
}

static void *waker_fn(void *arg)
{
    (void)arg;
    g_wake_tid = gettid();
    for (int attempt = 0; attempt < WAKE_MAX_ATTEMPTS; attempt++) {
        int woken = futex(&g_futex_word, FUTEX_WAKE, 1);
        if (woken < 0)
            return (void *)(intptr_t)2;
        if (woken == 1)
            return NULL;
        struct timespec pause = { 0, 1000 * 1000 };
        nanosleep(&pause, NULL);
    }
    return (void *)(intptr_t)3;
}

static int cmd_futex(void)
{
    pthread_t waiter, waker;
    void *wait_rc = NULL, *wake_rc = NULL;
    g_futex_word = 0;
    CHECK(pthread_create(&waiter, NULL, waiter_fn, NULL) == 0, "futex: waiter create failed");
    int rc = pthread_create(&waker, NULL, waker_fn, NULL);
    if (rc != 0) {
        fprintf(stderr, "%s: futex: waker create failed (%d)\n", argv_tag, rc);
        (void)futex(&g_futex_word, FUTEX_WAKE, 1);
        pthread_join(waiter, NULL);
        return 1;
    }
    pthread_join(waiter, &wait_rc);
    pthread_join(waker, &wake_rc);
    CHECK(wait_rc == NULL, "futex: the waiter was not woken (rc=%p)", wait_rc);
    CHECK(wake_rc == NULL, "futex: the waker never woke one waiter (rc=%p)", wake_rc);
    CHECK(g_wait_tid > 0 && g_wake_tid > 0 && g_wait_tid != g_wake_tid,
          "futex: tids %d %d", (int)g_wait_tid, (int)g_wake_tid);
    printf("%d %d\n", (int)g_wait_tid, (int)g_wake_tid);
    return 0;
}

/* absent: tracing compiled out — no node, no directory entry. */
static int cmd_absent(void)
{
    errno = 0;
    int fd = open(TRACE_PATH, O_RDONLY);
    if (fd >= 0) {
        close(fd);
        CHECK(false, "absent: %s is open although tracing is compiled out", TRACE_PATH);
    }
    CHECK(errno == ENOENT, "absent: %s: errno=%d, expected ENOENT", TRACE_PATH, errno);

    CHECK(read_proc_entries() == 0, "unreachable");
    CHECK(!proc_lists_trace(), "absent: /proc lists 'trace'");
    printf("absent ok\n");
    print_proc_entries();
    return 0;
}

static int usage(void)
{
    fprintf(stderr,
            "usage: test_event_trace capture PATH\n"
            "       test_event_trace chunk PATH OFFSET LENGTH\n"
            "       test_event_trace access | futex | absent\n");
    return 2;
}

int main(int argc, char **argv)
{
    if (argc < 2)
        return usage();
    if (strcmp(argv[1], "capture") == 0 && argc == 3)
        return cmd_capture(argv[2]);
    if (strcmp(argv[1], "chunk") == 0 && argc == 5)
        return cmd_chunk(argv[2], argv[3], argv[4]);
    if (strcmp(argv[1], "access") == 0 && argc == 2)
        return cmd_access();
    if (strcmp(argv[1], "futex") == 0 && argc == 2)
        return cmd_futex();
    if (strcmp(argv[1], "absent") == 0 && argc == 2)
        return cmd_absent();
    return usage();
}
