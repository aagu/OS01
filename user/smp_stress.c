/* smp_stress.c — SMP load balance verification
 *
 * Spawns N CPU-bound workers (threads by default, or processes with -p) that
 * compute prime numbers in a tight loop. Each worker periodically prints
 * progress so you can watch concurrent execution across cores.
 *
 * Run:
 *   /smp_stress.elf [-t|-p] [-n workers] [-d sec] [workers] [sec]
 *
 * Watch kernel debug output for balance activity:
 *   -smp 2 -serial stdio -no-reboot
 *
 * Expected behaviour with 2 CPUs and 4 workers (on x86_64):
 *   - All 4 workers make progress concurrently (interleaved output)
 *   - Kernel log shows "balance: CPU0 ← N tasks from CPU1" etc.
 *   - nr_running stabilises near 2 per CPU
 */

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/thread.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <stdint.h>

/* ── Naive prime sieve (purely CPU-bound, no I/O) ─────────── */
static int is_prime(uint64_t n)
{
    if (n < 2)  return 0;
    if (n < 4)  return 1;        /* 2, 3 */
    if (n % 2 == 0) return 0;
    for (uint64_t d = 3; d * d <= n; d += 2)
        if (n % d == 0) return 0;
    return 1;
}

static uint64_t count_primes_range(uint64_t lo, uint64_t hi)
{
    uint64_t cnt = 0;
    for (uint64_t n = lo; n < hi; n++)
        if (is_prime(n)) cnt++;
    return cnt;
}

static uint64_t monotonic_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return 0;
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

/* ── Shared CPU-bound worker loop ─────────────────────────── */
static void worker_run(int id, int duration_sec)
{
    pid_t pid = getpid();
    pid_t tid = gettid();
    uint64_t base = (uint64_t)id * 100000ULL;
    uint64_t step = 10000ULL;
    int      rounds = 0;
    uint64_t start_ms = monotonic_ms();
    uint64_t dur_ms = (uint64_t)duration_sec * 1000ULL;
    uint64_t next_report_ms = start_ms + 500ULL;

    printf("[%d] pid=%d tid=%d  start  base=%lu\n",
           id, (int)pid, (int)tid, (unsigned long)base);

    for (;;) {
        /* CPU-bound work: count primes in [base, base+step) */
        uint64_t cnt = count_primes_range(base, base + step);
        (void)cnt;  /* prevent optimiser from removing the loop */
        rounds++;
        base += step;

        uint64_t now_ms = monotonic_ms();
        if (now_ms >= next_report_ms) {
            printf("[%d] pid=%d tid=%d  round=%d  n=%lu  primes=%lu\n",
                   id, (int)pid, (int)tid, rounds,
                   (unsigned long)base, (unsigned long)cnt);
            next_report_ms = now_ms + 500ULL;
        }

        /* nanosleep is NOT called here so the task stays
         * on the runqueue and is eligible for migration. */
        if (now_ms - start_ms >= dur_ms)
            break;
    }

    printf("[%d] pid=%d tid=%d  DONE  rounds=%d\n",
           id, (int)pid, (int)tid, rounds);
}

struct thread_worker_arg {
    int id;
    int duration_sec;
};

static void *thread_worker(void *arg)
{
    const struct thread_worker_arg *a = (const struct thread_worker_arg *)arg;
    worker_run(a->id, a->duration_sec);
    return NULL;
}

static int run_threads(int nworkers, int dur_sec)
{
    pthread_t *threads = (pthread_t *)calloc((size_t)nworkers, sizeof(pthread_t));
    struct thread_worker_arg *args =
        (struct thread_worker_arg *)calloc((size_t)nworkers, sizeof(*args));
    if (!threads || !args) {
        perror("calloc");
        free(threads);
        free(args);
        return 1;
    }

    int spawned = 0;
    int err = 0;
    for (int i = 0; i < nworkers; i++) {
        args[i].id = i;
        args[i].duration_sec = dur_sec;
        int rc = pthread_create(&threads[i], NULL, thread_worker, &args[i]);
        if (rc != 0) {
            fprintf(stderr, "pthread_create(%d) failed: %d\n", i, rc);
            err = 1;
            break;
        }
        spawned++;
    }

    for (int i = 0; i < spawned; i++)
        (void)pthread_join(threads[i], NULL);

    free(args);
    free(threads);
    return err;
}

static int run_processes(int nworkers, int dur_sec)
{
    pid_t *children = (pid_t *)calloc((size_t)nworkers, sizeof(pid_t));
    if (!children) {
        perror("calloc");
        return 1;
    }

    int spawned = 0;
    int err = 0;
    for (int i = 0; i < nworkers; i++) {
        pid_t p = fork();
        if (p < 0) {
            perror("fork");
            err = 1;
            break;
        }
        if (p == 0) {
            /* Child: don't free(children) — COW pages belong to both. */
            worker_run(i, dur_sec);
            _exit(0);
        }
        children[i] = p;
        spawned++;
    }

    for (int i = 0; i < spawned; i++) {
        int status;
        waitpid(children[i], &status, 0);
    }
    free(children);
    return err;
}

/* ── Entry ────────────────────────────────────────────────── */
int main(int argc, char **argv)
{
    int nworkers = 4;
    int dur_sec  = 10;
    int use_threads = 1;
    int pos_idx = 0;

    for (int i = 1; i < argc; i++) {
        if (argv[i][0] == '-') {
            if (argv[i][1] == 't' && argv[i][2] == '\0')
                use_threads = 1;
            else if (argv[i][1] == 'p' && argv[i][2] == '\0')
                use_threads = 0;
            else if (argv[i][1] == 'n' && argv[i][2] == '\0' && i + 1 < argc)
                nworkers = atoi(argv[++i]);
            else if (argv[i][1] == 'd' && argv[i][2] == '\0' && i + 1 < argc)
                dur_sec = atoi(argv[++i]);
            else if (argv[i][1] == 'h' && argv[i][2] == '\0') {
                printf("usage: smp_stress [-t|-p] [-n workers] [-d sec] [workers] [sec]\n");
                return 0;
            }
        } else {
            if (pos_idx == 0) nworkers = atoi(argv[i]);
            else if (pos_idx == 1) dur_sec = atoi(argv[i]);
            pos_idx++;
        }
    }

    if (nworkers < 1) nworkers = 1;
    if (dur_sec < 1)  dur_sec = 1;

    const char *mode = use_threads ? "threads" : "procs";
    printf("smp_stress: %d %s, %d sec each (-h for help)\n", nworkers, mode, dur_sec);

    int rc = use_threads ? run_threads(nworkers, dur_sec)
                         : run_processes(nworkers, dur_sec);
    if (rc != 0)
        return rc;

    printf("\nsmp_stress: all %d %s finished\n", nworkers, mode);
    return 0;
}
