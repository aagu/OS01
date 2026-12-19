/* user/dynamic_smp_probe.c — dynamic-SMP last-CPU user-task acceptance
 * (remove-nr-cpus P4 Task 12b, spec §4.1 row 5).
 *
 * Booted by the product-image acceptance runners
 * (AArch64 MODE=user-runtime USER_RUNTIME_CASE=dynamic-smp-product and the
 * x86 dynamic-smp-product suite).  The program is a NORMAL user task: it
 * reads /proc/stat through the real file interface to learn the published
 * CPU count, then creates a BOUNDED batch of normal fork() children.  The
 * scheduler's existing placement decides where each child runs (AArch64's
 * round-robin user pick; x86's least-loaded pick).  A shared flag keeps
 * every child runnable while the batch is produced, so the batch reaches
 * every CPU, including the LAST admitted one.
 *
 * The child that observes its own /proc/self/status CPU field equal to
 * the last CPU then performs a real user-memory write/read plus an
 * address-space modification (mmap + mprotect + munmap) and prints the
 * single machine-checkable success row:
 *
 *   [dynamic-smp] user-task cpus=N last=N-1 status_cpu=N-1
 *                 mem_read=1 mem_write=1 mmap=1 mprotect=1 munmap=1
 *                 result=PASS
 *
 * The parent prints a bounded summary with the last-CPU hit count.  The
 * runners wait for and require that row (and the summary), so boot- or
 * shell-prompt-only output can never satisfy the acceptance case.
 */

#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#define PROBE_TAG        "[dynamic-smp]"
#define STAT_BUF_CAP     16384
#define STATUS_BUF_CAP   4096
#define BATCH_EXTRA      16
#define BATCH_MAX        160
#define CHILD_LAST_HIT   42
#define CHILD_NOT_LAST   0

/* Read a whole (small, procfs) file through the normal file interface. */
static int read_all(const char *path, char *buf, size_t cap)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return -1;

    size_t off = 0;
    for (;;) {
        if (off + 1 >= cap) {
            close(fd);
            return -1;
        }
        ssize_t n = read(fd, buf + off, cap - off - 1);
        if (n < 0) {
            close(fd);
            return -1;
        }
        if (n == 0)
            break;
        off += (size_t)n;
    }
    close(fd);
    buf[off] = '\0';
    return (int)off;
}

/* Count the /proc/stat "cpuN:" records and require the ascending
 * 0..N-1 sequence; returns -1 on any malformed/missing record. */
static int count_cpu_records(const char *buf)
{
    int ncpu = 0;
    const char *p = buf;
    while (p && *p) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);

        if (len >= 4 && memcmp(p, "cpu", 3) == 0) {
            size_t k = 3;
            unsigned long value = 0;
            int digits = 0;
            while (k < len && p[k] >= '0' && p[k] <= '9') {
                value = value * 10ul + (unsigned long)(p[k] - '0');
                k++;
                digits++;
            }
            if (!digits || k >= len || p[k] != ':' ||
                value != (unsigned long)ncpu)
                return -1;
            ncpu++;
        }

        p = eol ? eol + 1 : p + len;
    }
    return ncpu;
}

/* /proc/self/status "CPU:\t<id>" of the CALLING task. */
static int self_status_cpu(void)
{
    char buf[STATUS_BUF_CAP];
    if (read_all("/proc/self/status", buf, sizeof(buf)) < 0)
        return -1;

    const char *p = strstr(buf, "CPU:");
    if (!p)
        return -1;
    p = strchr(p, ':');
    if (!p)
        return -1;
    p++;
    while (*p == ' ' || *p == '\t')
        p++;
    return atoi(p);
}

/* Real user-memory access plus one address-space modification. */
static int child_memory_evidence(void)
{
    const size_t heap_bytes = 4096;
    unsigned char *heap = malloc(heap_bytes);
    if (!heap)
        return -1;

    for (size_t i = 0; i < heap_bytes; i++)
        heap[i] = (unsigned char)(0x5Au ^ (unsigned char)i);
    for (size_t i = 0; i < heap_bytes; i++) {
        if (heap[i] != (unsigned char)(0x5Au ^ (unsigned char)i)) {
            free(heap);
            return -1;
        }
    }
    free(heap);

    void *map = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (map == MAP_FAILED)
        return -1;
    memset(map, 0x33, 4096);
    if (mprotect(map, 4096, PROT_READ) != 0) {
        (void)munmap(map, 4096);
        return -1;
    }
    if (((const unsigned char *)map)[0] != 0x33) {
        (void)munmap(map, 4096);
        return -1;
    }
    if (munmap(map, 4096) != 0)
        return -1;
    return 0;
}

/* Architecture pause hint for spin-waiting user tasks.  A tight spin
 * leaves every vCPU thread runnable on the host; under QEMU TCG with
 * many vCPUs sharing few host cores, that can starve the parent while
 * it is still forking the batch.  PAUSE/YIELD keeps the task RUNNABLE
 * (so the scheduler's placement still sees it on the runqueue) while
 * letting the host schedule the other vCPU threads. */
static inline void spin_hint(void)
{
#if defined(__x86_64__)
    __asm__ __volatile__("pause" ::: "memory");
#elif defined(__aarch64__)
    __asm__ __volatile__("yield" ::: "memory");
#endif
}

static void shared_spin_lock(volatile int *lock)
{
    while (__atomic_exchange_n(lock, 1, __ATOMIC_ACQUIRE)) {
        /* bounded: holders only wrap one printf */
        spin_hint();
    }
}

static void shared_spin_unlock(volatile int *lock)
{
    __atomic_store_n(lock, 0, __ATOMIC_RELEASE);
}

static int child_body(volatile int *state, int cpus, int last)
{
    volatile int *lock = &state[0];
    volatile int *spawning = &state[1];

    /* Stay runnable until the parent has produced the whole batch, so the
     * placement path sees a loaded runqueue and spans every CPU. */
    while (*spawning) {
        /* bounded by the parent: it clears the flag after the batch */
        spin_hint();
    }

    int cpu = self_status_cpu();
    if (cpu != last)
        return CHILD_NOT_LAST;

    if (child_memory_evidence() != 0) {
        shared_spin_lock(lock);
        printf("%s user-task cpus=%d last=%d status_cpu=%d "
               "mem_read=0 mem_write=0 mmap=0 mprotect=0 munmap=0 "
               "result=FAIL\n", PROBE_TAG, cpus, last, cpu);
        fflush(stdout);
        shared_spin_unlock(lock);
        return 1;
    }

    shared_spin_lock(lock);
    printf("%s user-task cpus=%d last=%d status_cpu=%d "
           "mem_read=1 mem_write=1 mmap=1 mprotect=1 munmap=1 "
           "result=PASS\n", PROBE_TAG, cpus, last, cpu);
    fflush(stdout);
    shared_spin_unlock(lock);
    return CHILD_LAST_HIT;
}

static int run_batch(int cpus, int last, int batch, int *hits_out,
                     int *failed_out)
{
    volatile int *state = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                               MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (state == MAP_FAILED)
        return -1;

    state[0] = 0;     /* shared print lock */
    state[1] = 1;     /* "batch still spawning" flag */

    pid_t pids[BATCH_MAX];
    fflush(stdout);

    int spawned = 0;
    for (int i = 0; i < batch; i++) {
        pid_t pid = fork();
        if (pid < 0)
            break;
        if (pid == 0) {
            int rc = child_body(state, cpus, last);
            _exit(rc);
        }
        pids[spawned++] = pid;
    }
    state[1] = 0;

    int hits = 0;
    int failed = 0;
    for (int i = 0; i < spawned; i++) {
        int status = 0;
        if (waitpid(pids[i], &status, 0) < 0) {
            failed++;
            continue;
        }
        if (!WIFEXITED(status)) {
            failed++;
            continue;
        }
        int code = WEXITSTATUS(status);
        if (code == CHILD_LAST_HIT)
            hits++;
        else if (code != CHILD_NOT_LAST)
            failed++;
    }

    (void)munmap((void *)state, 4096);
    *hits_out = hits;
    *failed_out = failed;
    return spawned;
}

int main(void)
{
    char *stat = malloc(STAT_BUF_CAP);
    if (!stat) {
        printf("%s user-procstat alloc_failed=1 result=FAIL\n", PROBE_TAG);
        return 1;
    }
    if (read_all("/proc/stat", stat, STAT_BUF_CAP) < 0) {
        printf("%s user-procstat read_failed=1 result=FAIL\n", PROBE_TAG);
        free(stat);
        return 1;
    }
    int cpus = count_cpu_records(stat);
    free(stat);
    if (cpus <= 0) {
        printf("%s user-procstat invalid=1 result=FAIL\n", PROBE_TAG);
        return 1;
    }

    int last = cpus - 1;
    printf("%s user-procstat cpus=%d last=%d last_line=cpu%d: result=PASS\n",
           PROBE_TAG, cpus, last, last);

    int batch = cpus + BATCH_EXTRA;
    if (batch > BATCH_MAX)
        batch = BATCH_MAX;

    /* Up to two bounded attempts; the second only runs when the first
     * produced no last-CPU hit and no failing child. */
    int hits = 0;
    int failed = 0;
    int spawned = 0;
    for (int attempt = 0; attempt < 2 && hits == 0; attempt++) {
        int h = 0, f = 0;
        spawned = run_batch(cpus, last, batch, &h, &f);
        if (spawned < 0) {
            printf("%s user-task-summary cpus=%d last=%d batch=%d hits=0 "
                   "failed=0 result=FAIL\n", PROBE_TAG, cpus, last, batch);
            return 1;
        }
        hits += h;
        failed += f;
        if (failed)
            break;
    }

    int ok = hits > 0 && failed == 0;
    printf("%s user-task-summary cpus=%d last=%d batch=%d hits=%d failed=%d "
           "result=%s\n", PROBE_TAG, cpus, last, spawned, hits, failed,
           ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
