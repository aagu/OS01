/*
 * OS01 Syscall & Libc Test Suite — Single-Process Multithreading (11 cases).
 *
 * NOTE: Do NOT include <stdatomic.h> here (it pulls <stddef.h>/wchar_t under
 * freestanding aarch64-clang); use GCC/Clang __atomic_* builtins instead.
 */

#include "systest.h"
#include <pthread.h>
#include <semaphore.h>
#include <sched.h>
#include <sys/futex.h>
#include <sys/thread.h>

static void sleep_ms(long ms)
{
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}

/* ── Case 1: thread_basic_join ────────────────────────────── */

struct basic_join_ctx {
    pid_t main_pid;
    pid_t main_tid;
    pid_t worker_pid;
    pid_t worker_tid;
    pthread_t self_seen;
    int use_pthread_exit;
};

static void *basic_join_worker(void *arg)
{
    struct basic_join_ctx *c = (struct basic_join_ctx *)arg;
    c->worker_pid = getpid();
    c->worker_tid = gettid();
    c->self_seen = pthread_self();
    if (c->use_pthread_exit) {
        pthread_exit((void *)(uintptr_t)0xBEEF2);
    }
    return (void *)(uintptr_t)0xCAFE1;
}

void test_thread_basic_join(void)
{
    struct basic_join_ctx c1;
    memset(&c1, 0, sizeof(c1));
    c1.main_pid = getpid();
    c1.main_tid = gettid();
    c1.use_pthread_exit = 0;

    CHECK3(c1.main_pid == c1.main_tid, "thread_basic_join",
           "main thread getpid == gettid");

    pthread_t th1;
    int rc = pthread_create(&th1, NULL, basic_join_worker, &c1);
    CHECK3(rc == 0, "thread_basic_join", "pthread_create worker 1");
    if (rc != 0)
        return;

    void *ret1 = NULL;
    rc = pthread_join(th1, &ret1);
    CHECK3(rc == 0 && (uintptr_t)ret1 == 0xCAFE1, "thread_basic_join",
           "pthread_join return value matches");
    CHECK3(c1.worker_pid == c1.main_pid, "thread_basic_join",
           "worker shares process PID");
    CHECK3(c1.worker_tid > 0 && c1.worker_tid != c1.main_tid,
           "thread_basic_join", "worker has distinct TID");
    CHECK3(pthread_equal(c1.self_seen, th1) != 0 &&
           pthread_equal(pthread_self(), th1) == 0,
           "thread_basic_join", "pthread_self / pthread_equal");

    struct basic_join_ctx c2;
    memset(&c2, 0, sizeof(c2));
    c2.main_pid = c1.main_pid;
    c2.main_tid = c1.main_tid;
    c2.use_pthread_exit = 1;

    pthread_t th2;
    rc = pthread_create(&th2, NULL, basic_join_worker, &c2);
    CHECK3(rc == 0, "thread_basic_join", "pthread_create worker 2 (pthread_exit)");
    if (rc == 0) {
        void *ret2 = NULL;
        rc = pthread_join(th2, &ret2);
        CHECK3(rc == 0 && (uintptr_t)ret2 == 0xBEEF2, "thread_basic_join",
               "pthread_exit return value observed by join");
    }
}

/* ── Case 2: thread_mutex_contention ──────────────────────── */

#define MUTEX_WORKERS 4
#define MUTEX_ITERS   4000

struct mutex_ctx {
    pthread_mutex_t mtx;
    int counter;
    int start_flag;
};

static void *mutex_worker(void *arg)
{
    struct mutex_ctx *c = (struct mutex_ctx *)arg;
    while (!__atomic_load_n(&c->start_flag, __ATOMIC_ACQUIRE))
        sched_yield();
    for (int i = 0; i < MUTEX_ITERS; i++) {
        pthread_mutex_lock(&c->mtx);
        c->counter++;
        pthread_mutex_unlock(&c->mtx);
    }
    return NULL;
}

static void *mutex_trylock_worker(void *arg)
{
    pthread_mutex_t *m = (pthread_mutex_t *)arg;
    int rc = pthread_mutex_trylock(m);
    return (void *)(intptr_t)rc;
}

void test_thread_mutex_contention(void)
{
    struct mutex_ctx c;
    c.counter = 0;
    c.start_flag = 0;
    CHECK3(pthread_mutex_init(&c.mtx, NULL) == 0, "thread_mutex_contention",
           "mutex init");

    pthread_t th[MUTEX_WORKERS];
    int created = 0;
    for (int i = 0; i < MUTEX_WORKERS; i++) {
        if (pthread_create(&th[i], NULL, mutex_worker, &c) == 0)
            created++;
    }
    __atomic_store_n(&c.start_flag, 1, __ATOMIC_RELEASE);
    for (int i = 0; i < created; i++)
        pthread_join(th[i], NULL);

    CHECK3(created == MUTEX_WORKERS && c.counter == MUTEX_WORKERS * MUTEX_ITERS,
           "thread_mutex_contention", "4-thread mutex counter exact");

    /* trylock contention */
    CHECK3(pthread_mutex_lock(&c.mtx) == 0, "thread_mutex_contention",
           "lock for trylock test");
    pthread_t tl;
    if (pthread_create(&tl, NULL, mutex_trylock_worker, &c.mtx) == 0) {
        void *tr = NULL;
        pthread_join(tl, &tr);
        CHECK3((int)(intptr_t)tr == EBUSY, "thread_mutex_contention",
               "trylock returns EBUSY when held by another thread");
    } else {
        FAIL("thread_mutex_contention", "create trylock worker failed");
    }
    pthread_mutex_unlock(&c.mtx);
    pthread_mutex_destroy(&c.mtx);

    /* Recursive mutex */
    pthread_mutexattr_t rattr;
    pthread_mutex_t rmtx;
    pthread_mutexattr_init(&rattr);
    pthread_mutexattr_settype(&rattr, PTHREAD_MUTEX_RECURSIVE);
    CHECK3(pthread_mutex_init(&rmtx, &rattr) == 0, "thread_mutex_contention",
           "recursive mutex init");
    CHECK3(pthread_mutex_lock(&rmtx) == 0 && pthread_mutex_lock(&rmtx) == 0 &&
           pthread_mutex_unlock(&rmtx) == 0 && pthread_mutex_unlock(&rmtx) == 0,
           "thread_mutex_contention", "recursive mutex re-lock and unlock");
    pthread_mutex_destroy(&rmtx);
    pthread_mutexattr_destroy(&rattr);

    /* Errorcheck mutex */
    pthread_mutexattr_t eattr;
    pthread_mutex_t emtx;
    pthread_mutexattr_init(&eattr);
    pthread_mutexattr_settype(&eattr, PTHREAD_MUTEX_ERRORCHECK);
    CHECK3(pthread_mutex_init(&emtx, &eattr) == 0, "thread_mutex_contention",
           "errorcheck mutex init");
    CHECK3(pthread_mutex_lock(&emtx) == 0 &&
           pthread_mutex_lock(&emtx) == EDEADLK &&
           pthread_mutex_unlock(&emtx) == 0 &&
           pthread_mutex_unlock(&emtx) == EPERM,
           "thread_mutex_contention", "errorcheck EDEADLK and EPERM");
    pthread_mutex_destroy(&emtx);
    pthread_mutexattr_destroy(&eattr);
}

/* ── Case 3: thread_futex_same_page ───────────────────────── */

struct futex_pair_ctx {
    int words[2]; /* guaranteed adjacent in the same 4 KiB page */
    int waiting[2];
    int woke[2];
};

static void *futex_waiter_0(void *arg)
{
    struct futex_pair_ctx *c = (struct futex_pair_ctx *)arg;
    __atomic_store_n(&c->waiting[0], 1, __ATOMIC_RELEASE);
    while (__atomic_load_n(&c->words[0], __ATOMIC_ACQUIRE) == 0) {
        futex(&c->words[0], FUTEX_WAIT, 0);
    }
    __atomic_store_n(&c->woke[0], 1, __ATOMIC_RELEASE);
    return NULL;
}

static void *futex_waiter_1(void *arg)
{
    struct futex_pair_ctx *c = (struct futex_pair_ctx *)arg;
    __atomic_store_n(&c->waiting[1], 1, __ATOMIC_RELEASE);
    while (__atomic_load_n(&c->words[1], __ATOMIC_ACQUIRE) == 0) {
        futex(&c->words[1], FUTEX_WAIT, 0);
    }
    __atomic_store_n(&c->woke[1], 1, __ATOMIC_RELEASE);
    return NULL;
}

void test_thread_futex_same_page(void)
{
    /* Align to page boundary so words[0] and words[1] are definitely on the same page */
    struct futex_pair_ctx *c = (struct futex_pair_ctx *)mmap(
        NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (c == MAP_FAILED) {
        FAIL("thread_futex_same_page", "mmap failed");
        return;
    }
    memset(c, 0, sizeof(*c));

    pthread_t t0, t1;
    int rc0 = pthread_create(&t0, NULL, futex_waiter_0, c);
    int rc1 = pthread_create(&t1, NULL, futex_waiter_1, c);
    CHECK3(rc0 == 0 && rc1 == 0, "thread_futex_same_page", "create 2 futex waiters");
    if (rc0 != 0 || rc1 != 0) {
        munmap(c, 4096);
        return;
    }

    while (!__atomic_load_n(&c->waiting[0], __ATOMIC_ACQUIRE) ||
           !__atomic_load_n(&c->waiting[1], __ATOMIC_ACQUIRE))
        sched_yield();
    sleep_ms(20);

    /* Wake ONLY words[1]; words[0] must remain asleep (exact-address hashing). */
    __atomic_store_n(&c->words[1], 1, __ATOMIC_RELEASE);
    int woken1 = futex(&c->words[1], FUTEX_WAKE, 1);
    pthread_join(t1, NULL);
    sleep_ms(20);

    CHECK3(woken1 >= 1 && __atomic_load_n(&c->woke[1], __ATOMIC_ACQUIRE) == 1,
           "thread_futex_same_page", "word[1] waiter woken");
    CHECK3(__atomic_load_n(&c->woke[0], __ATOMIC_ACQUIRE) == 0,
           "thread_futex_same_page", "word[0] waiter unaffected by word[1] wake");

    /* Now wake words[0]. */
    __atomic_store_n(&c->words[0], 1, __ATOMIC_RELEASE);
    int woken0 = futex(&c->words[0], FUTEX_WAKE, 1);
    pthread_join(t0, NULL);
    CHECK3(woken0 >= 1 && __atomic_load_n(&c->woke[0], __ATOMIC_ACQUIRE) == 1,
           "thread_futex_same_page", "word[0] waiter woken cleanly");

    munmap(c, 4096);
}

/* ── Case 4: thread_cond_and_timeout ──────────────────────── */

struct cond_ctx {
    pthread_mutex_t mtx;
    pthread_cond_t cv;
    int ready;
    int waiters_in;
    int woken_count;
};

static void *cond_signal_waiter(void *arg)
{
    struct cond_ctx *c = (struct cond_ctx *)arg;
    pthread_mutex_lock(&c->mtx);
    c->waiters_in++;
    while (!c->ready)
        pthread_cond_wait(&c->cv, &c->mtx);
    c->woken_count++;
    pthread_mutex_unlock(&c->mtx);
    return NULL;
}

void test_thread_cond_and_timeout(void)
{
    struct cond_ctx c;
    memset(&c, 0, sizeof(c));
    pthread_mutex_init(&c.mtx, NULL);
    pthread_cond_init(&c.cv, NULL);

    /* 1) Single waiter + pthread_cond_signal */
    pthread_t t1;
    CHECK3(pthread_create(&t1, NULL, cond_signal_waiter, &c) == 0,
           "thread_cond_and_timeout", "create signal waiter");
    for (int spin = 0; spin < 200; spin++) {
        pthread_mutex_lock(&c.mtx);
        int in = c.waiters_in;
        pthread_mutex_unlock(&c.mtx);
        if (in == 1)
            break;
        sleep_ms(5);
    }
    pthread_mutex_lock(&c.mtx);
    c.ready = 1;
    pthread_cond_signal(&c.cv);
    pthread_mutex_unlock(&c.mtx);
    pthread_join(t1, NULL);
    CHECK3(c.woken_count == 1, "thread_cond_and_timeout",
           "cond_signal woke 1 waiter");

    /* 2) 3 waiters + pthread_cond_broadcast */
    c.ready = 0;
    c.waiters_in = 0;
    c.woken_count = 0;
    pthread_t tb[3];
    for (int i = 0; i < 3; i++)
        pthread_create(&tb[i], NULL, cond_signal_waiter, &c);
    for (int spin = 0; spin < 200; spin++) {
        pthread_mutex_lock(&c.mtx);
        int in = c.waiters_in;
        pthread_mutex_unlock(&c.mtx);
        if (in == 3)
            break;
        sleep_ms(5);
    }
    pthread_mutex_lock(&c.mtx);
    c.ready = 1;
    pthread_cond_broadcast(&c.cv);
    pthread_mutex_unlock(&c.mtx);
    for (int i = 0; i < 3; i++)
        pthread_join(tb[i], NULL);
    CHECK3(c.woken_count == 3, "thread_cond_and_timeout",
           "cond_broadcast woke all 3 waiters");

    /* 3) pthread_cond_timedwait ETIMEDOUT */
    struct timespec abstime;
    clock_gettime(CLOCK_REALTIME, &abstime);
    abstime.tv_nsec += 60000000L; /* +60ms */
    if (abstime.tv_nsec >= 1000000000L) {
        abstime.tv_sec += 1;
        abstime.tv_nsec -= 1000000000L;
    }
    pthread_mutex_lock(&c.mtx);
    int trc = pthread_cond_timedwait(&c.cv, &c.mtx, &abstime);
    pthread_mutex_unlock(&c.mtx);
    CHECK3(trc == ETIMEDOUT, "thread_cond_and_timeout",
           "cond_timedwait returned ETIMEDOUT");

    pthread_cond_destroy(&c.cv);
    pthread_mutex_destroy(&c.mtx);
}

/* ── Case 5: thread_once_and_tsd ──────────────────────────── */

static pthread_once_t g_once_ctrl = PTHREAD_ONCE_INIT;
static int g_once_calls = 0;
static pthread_key_t g_tsd_key;
static int g_tsd_dtor_calls = 0;
static int g_tsd_dtor_sum = 0;

static void once_init_fn(void)
{
    __atomic_fetch_add(&g_once_calls, 1, __ATOMIC_SEQ_CST);
}

static void tsd_dtor_fn(void *val)
{
    int v = (int)(intptr_t)val;
    __atomic_fetch_add(&g_tsd_dtor_calls, 1, __ATOMIC_SEQ_CST);
    __atomic_fetch_add(&g_tsd_dtor_sum, v, __ATOMIC_SEQ_CST);
}

struct once_tsd_ctx {
    int id;
    int ok;
};

static void *once_tsd_worker(void *arg)
{
    struct once_tsd_ctx *c = (struct once_tsd_ctx *)arg;
    int rc1 = pthread_once(&g_once_ctrl, once_init_fn);
    int rc2 = pthread_setspecific(g_tsd_key, (void *)(intptr_t)(c->id * 10));
    sched_yield();
    void *got = pthread_getspecific(g_tsd_key);
    c->ok = (rc1 == 0 && rc2 == 0 && (int)(intptr_t)got == c->id * 10);
    return NULL;
}

void test_thread_once_and_tsd(void)
{
    g_once_ctrl = PTHREAD_ONCE_INIT;
    __atomic_store_n(&g_once_calls, 0, __ATOMIC_SEQ_CST);
    __atomic_store_n(&g_tsd_dtor_calls, 0, __ATOMIC_SEQ_CST);
    __atomic_store_n(&g_tsd_dtor_sum, 0, __ATOMIC_SEQ_CST);

    CHECK3(pthread_key_create(&g_tsd_key, tsd_dtor_fn) == 0,
           "thread_once_and_tsd", "pthread_key_create");

    pthread_t th[4];
    struct once_tsd_ctx ctx[4];
    for (int i = 0; i < 4; i++) {
        ctx[i].id = i + 1;
        ctx[i].ok = 0;
        pthread_create(&th[i], NULL, once_tsd_worker, &ctx[i]);
    }
    for (int i = 0; i < 4; i++)
        pthread_join(th[i], NULL);

    int all_ok = 1;
    for (int i = 0; i < 4; i++) {
        if (!ctx[i].ok)
            all_ok = 0;
    }
    CHECK3(__atomic_load_n(&g_once_calls, __ATOMIC_SEQ_CST) == 1,
           "thread_once_and_tsd", "pthread_once ran exactly once");
    CHECK3(all_ok, "thread_once_and_tsd", "TSD per-thread values isolated");
    CHECK3(__atomic_load_n(&g_tsd_dtor_calls, __ATOMIC_SEQ_CST) == 4 &&
           __atomic_load_n(&g_tsd_dtor_sum, __ATOMIC_SEQ_CST) == 100,
           "thread_once_and_tsd", "TSD destructors ran for all 4 workers (sum=100)");

    CHECK3(pthread_key_delete(g_tsd_key) == 0,
           "thread_once_and_tsd", "pthread_key_delete");
}

/* ── Case 6: thread_errno_isolation ───────────────────────── */

struct errno_ctx {
    int id;
    int ok;
};

static void *errno_worker(void *arg)
{
    struct errno_ctx *c = (struct errno_ctx *)arg;
    int my_err = 100 + c->id;
    c->ok = 1;

    /* Trigger a real kernel syscall error -> ENOENT */
    int fd = open("/nonexistent_os01_thread_errno_probe", O_RDONLY);
    if (fd >= 0 || errno != ENOENT) {
        if (fd >= 0) close(fd);
        c->ok = 0;
    }

    errno = my_err;
    for (int i = 0; i < 20; i++) {
        sched_yield();
        if (errno != my_err) {
            c->ok = 0;
            break;
        }
    }
    return NULL;
}

void test_thread_errno_isolation(void)
{
    errno = 777;
    pthread_t th[4];
    struct errno_ctx ctx[4];
    for (int i = 0; i < 4; i++) {
        ctx[i].id = i + 1;
        ctx[i].ok = 0;
        pthread_create(&th[i], NULL, errno_worker, &ctx[i]);
    }
    for (int i = 0; i < 4; i++)
        pthread_join(th[i], NULL);

    int all_ok = 1;
    for (int i = 0; i < 4; i++) {
        if (!ctx[i].ok)
            all_ok = 0;
    }
    CHECK3(all_ok, "thread_errno_isolation", "worker errno isolated across yields");
    CHECK3(errno == 777, "thread_errno_isolation", "main thread errno preserved");
}

/* ── Case 7: thread_malloc_stdio_stress ───────────────────── */

struct ms_ctx {
    int id;
    FILE *fp;
    int ok;
};

static void *malloc_stdio_worker(void *arg)
{
    struct ms_ctx *c = (struct ms_ctx *)arg;
    c->ok = 1;

    for (int iter = 0; iter < 60; iter++) {
        size_t sz = (size_t)(((iter * 37 + c->id * 13) % 512) + 16);
        unsigned char *p = (unsigned char *)malloc(sz);
        if (!p) {
            c->ok = 0;
            break;
        }
        unsigned char fill = (unsigned char)(0xA0 + c->id);
        memset(p, fill, sz);
        if (iter % 4 == 0) {
            unsigned char *q = (unsigned char *)realloc(p, sz + 64);
            if (!q) {
                free(p);
                c->ok = 0;
                break;
            }
            p = q;
        }
        for (size_t j = 0; j < sz; j++) {
            if (p[j] != fill) {
                c->ok = 0;
                break;
            }
        }
        free(p);
        if (!c->ok)
            break;

        if (c->fp && (iter % 3 == 0)) {
            if (fprintf(c->fp, "T%d:%02d\n", c->id, iter) < 0) {
                c->ok = 0;
                break;
            }
        }
    }
    return NULL;
}

void test_thread_malloc_stdio_stress(void)
{
    const char *path = "/tmp/t_thread_stdio.txt";
    unlink(path);
    FILE *fp = fopen(path, "w");
    CHECK3(fp != NULL, "thread_malloc_stdio_stress", "open temp stdio file");
    if (!fp)
        return;

    pthread_t th[4];
    struct ms_ctx ctx[4];
    for (int i = 0; i < 4; i++) {
        ctx[i].id = i;
        ctx[i].fp = fp;
        ctx[i].ok = 0;
        pthread_create(&th[i], NULL, malloc_stdio_worker, &ctx[i]);
    }
    for (int i = 0; i < 4; i++)
        pthread_join(th[i], NULL);

    fclose(fp);

    int all_ok = 1;
    for (int i = 0; i < 4; i++) {
        if (!ctx[i].ok)
            all_ok = 0;
    }
    CHECK3(all_ok, "thread_malloc_stdio_stress",
           "4-thread malloc/realloc/free + fprintf integrity");

    /* Verify line count: 4 threads * 20 lines (iter % 3 == 0 for 0..59) = 80 lines */
    FILE *rfp = fopen(path, "r");
    int lines = 0;
    if (rfp) {
        char buf[64];
        while (fgets(buf, sizeof(buf), rfp) != NULL)
            lines++;
        fclose(rfp);
    }
    unlink(path);
    CHECK3(lines == 80, "thread_malloc_stdio_stress",
           "concurrent fprintf produced 80 intact lines");
}

/* ── Case 8: thread_detach_churn ──────────────────────────── */

static int g_detach_done = 0;

static void *detach_worker(void *arg)
{
    (void)arg;
    sched_yield();
    __atomic_fetch_add(&g_detach_done, 1, __ATOMIC_SEQ_CST);
    return NULL;
}

static void *noop_join_worker(void *arg)
{
    (void)arg;
    return (void *)(uintptr_t)1;
}

void test_thread_detach_churn(void)
{
    __atomic_store_n(&g_detach_done, 0, __ATOMIC_SEQ_CST);

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);

    int spawned = 0;
    for (int i = 0; i < 8; i++) {
        pthread_t th;
        if (pthread_create(&th, &attr, detach_worker, NULL) == 0)
            spawned++;
    }
    pthread_attr_destroy(&attr);

    for (int i = 0; i < 8; i++) {
        pthread_t th;
        if (pthread_create(&th, NULL, detach_worker, NULL) == 0) {
            pthread_detach(th);
            spawned++;
        }
    }

    for (int spin = 0; spin < 400; spin++) {
        if (__atomic_load_n(&g_detach_done, __ATOMIC_SEQ_CST) >= spawned)
            break;
        sleep_ms(5);
    }
    sleep_ms(20);

    /* Trigger deferred stack reap via a normal joinable thread */
    pthread_t final_th;
    void *fret = NULL;
    int frc = pthread_create(&final_th, NULL, noop_join_worker, NULL);
    if (frc == 0)
        pthread_join(final_th, &fret);

    CHECK3(spawned == 16 && __atomic_load_n(&g_detach_done, __ATOMIC_SEQ_CST) == 16,
           "thread_detach_churn", "16 detached threads completed");
    CHECK3(frc == 0 && (uintptr_t)fret == 1,
           "thread_detach_churn", "follow-up create/join succeeded after reap");
}

/* ── Case 9: thread_main_exit_group_exit ──────────────────── */

struct main_exit_worker_ctx {
    int pipe_wfd;
};

static void *main_exit_survivor(void *arg)
{
    struct main_exit_worker_ctx *c = (struct main_exit_worker_ctx *)arg;
    sleep_ms(40);
    char b = 'W';
    (void)write(c->pipe_wfd, &b, 1);
    close(c->pipe_wfd);
    pthread_exit(NULL);
    return NULL;
}

static void *sleeper_worker(void *arg)
{
    int *started = (int *)arg;
    __atomic_store_n(started, 1, __ATOMIC_RELEASE);
    for (;;)
        sleep_ms(50);
    return NULL;
}

static void *worker_try_exec(void *arg)
{
    int *out_err = (int *)arg;
    char *av[] = { (char *)"/bin/true", NULL };
    errno = 0;
    int rc = execve("/bin/true", av, NULL);
    *out_err = (rc == -1) ? errno : -1;
    return NULL;
}

void test_thread_main_exit_group_exit(void)
{
    /* Sub-case A: main thread calls pthread_exit while worker is still alive.
     * Worker must survive, write 'W' to pipe, and process exits after worker exits. */
    int pfd[2];
    if (pipe(pfd) != 0) {
        FAIL("thread_main_exit_group_exit", "pipe failed");
        return;
    }
    pid_t pid = fork();
    if (pid == 0) {
        close(pfd[0]);
        static struct main_exit_worker_ctx wctx;
        wctx.pipe_wfd = pfd[1];
        pthread_t th;
        if (pthread_create(&th, NULL, main_exit_survivor, &wctx) != 0)
            _exit(99);
        pthread_detach(th);
        pthread_exit(NULL);
    }
    close(pfd[1]);
    char ch = 0;
    ssize_t rn = read(pfd[0], &ch, 1);
    close(pfd[0]);
    int st = 0;
    pid_t wp = waitpid(pid, &st, 0);
    CHECK3(rn == 1 && ch == 'W' && wp == pid && WIFEXITED(st),
           "thread_main_exit_group_exit",
           "worker survived main pthread_exit and process exited cleanly");

    /* Sub-case B: group exit (_exit(42)) terminates live worker threads. */
    pid = fork();
    if (pid == 0) {
        static int started = 0;
        pthread_t th;
        if (pthread_create(&th, NULL, sleeper_worker, &started) != 0)
            _exit(99);
        while (!__atomic_load_n(&started, __ATOMIC_ACQUIRE))
            sched_yield();
        _exit(42);
    }
    st = 0;
    wp = waitpid(pid, &st, 0);
    CHECK3(wp == pid && WIFEXITED(st) && WEXITSTATUS(st) == 42,
           "thread_main_exit_group_exit",
           "group _exit(42) terminated sibling worker cleanly");

    /* Sub-case C: worker execve returns EINVAL; main thread execve kills worker and succeeds. */
    pid = fork();
    if (pid == 0) {
        static int werr = 0;
        pthread_t wth;
        if (pthread_create(&wth, NULL, worker_try_exec, &werr) != 0)
            _exit(98);
        pthread_join(wth, NULL);
        if (werr != EINVAL)
            _exit(97);

        static int started2 = 0;
        pthread_t sth;
        if (pthread_create(&sth, NULL, sleeper_worker, &started2) != 0)
            _exit(96);
        while (!__atomic_load_n(&started2, __ATOMIC_ACQUIRE))
            sched_yield();
        char *av[] = { (char *)"/bin/true", NULL };
        execve("/bin/true", av, NULL);
        _exit(95);
    }
    st = 0;
    wp = waitpid(pid, &st, 0);
    CHECK3(wp == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0,
           "thread_main_exit_group_exit",
           "worker execve EINVAL and main multithreaded execve succeeded");
}

/* ── Case 10: thread_vm_smp_stress ────────────────────────── */

struct vm_stress_ctx {
    int id;
    int ok;
};

static void *vm_stress_worker(void *arg)
{
    struct vm_stress_ctx *c = (struct vm_stress_ctx *)arg;
    c->ok = 1;
    // Span multiple timer ticks so IRQ-return scheduling overlaps VM
    // edits while sibling threads fault in their anonymous pages.
    for (int i = 0; i < 4096; i++) {
        unsigned char *p = (unsigned char *)mmap(
            NULL, 4096, PROT_READ | PROT_WRITE,
            MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) {
            c->ok = 0;
            break;
        }
        unsigned char pat = (unsigned char)(0x30 + c->id + (i & 0xF));
        p[0] = pat;
        p[4095] = (unsigned char)(pat ^ 0x55);
        if (mprotect(p, 4096, PROT_READ) != 0) {
            munmap(p, 4096);
            c->ok = 0;
            break;
        }
        if (p[0] != pat || p[4095] != (unsigned char)(pat ^ 0x55)) {
            munmap(p, 4096);
            c->ok = 0;
            break;
        }
        if (munmap(p, 4096) != 0) {
            c->ok = 0;
            break;
        }
    }
    return NULL;
}

void test_thread_vm_smp_stress(void)
{
    pthread_t th[4];
    struct vm_stress_ctx ctx[4];
    for (int i = 0; i < 4; i++) {
        ctx[i].id = i;
        ctx[i].ok = 0;
        pthread_create(&th[i], NULL, vm_stress_worker, &ctx[i]);
    }
    for (int i = 0; i < 4; i++)
        pthread_join(th[i], NULL);

    int all_ok = 1;
    for (int i = 0; i < 4; i++) {
        if (!ctx[i].ok)
            all_ok = 0;
    }
    CHECK3(all_ok, "thread_vm_smp_stress",
           "4-thread concurrent mmap/mprotect/munmap stress passed");
}

/* ── Case 11: thread_cross_core_mm_quiesce ────────────────── */

#define QUIESCE_WORKERS 3
#define QUIESCE_ITERS   40

struct quiesce_stress_ctx {
    int id;
    int *start_flag;
    int ok;
};

static void quiesce_stress_run(int id, int *start_flag, int *ok_out)
{
    int pfd[2];
    if (pipe(pfd) != 0) {
        *ok_out = 0;
        return;
    }

    while (!__atomic_load_n(start_flag, __ATOMIC_ACQUIRE))
        sched_yield();

    int ok = 1;
    for (int i = 0; i < QUIESCE_ITERS; i++) {
        unsigned char *p = (unsigned char *)mmap(
            NULL, 4096, PROT_READ | PROT_WRITE,
            MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) {
            ok = 0;
            break;
        }

        unsigned char pat = (unsigned char)(0x40 + (id * 17) + (i & 0x1F));
        p[0] = pat;
        p[2048] = (unsigned char)(pat ^ 0xA5);
        p[4095] = (unsigned char)(pat ^ 0x5A);

        /* Exercise copy_from_user and copy_to_user concurrently with
         * sibling threads running mmap/mprotect/munmap (IPI quiesce). */
        ssize_t wn = write(pfd[1], p, 64);
        if (wn != 64) {
            munmap(p, 4096);
            ok = 0;
            break;
        }
        ssize_t rn = read(pfd[0], p + 128, 64);
        if (rn != 64 || p[128] != pat) {
            munmap(p, 4096);
            ok = 0;
            break;
        }

        if (mprotect(p, 4096, PROT_READ) != 0) {
            munmap(p, 4096);
            ok = 0;
            break;
        }
        if (p[0] != pat ||
            p[128] != pat ||
            p[2048] != (unsigned char)(pat ^ 0xA5) ||
            p[4095] != (unsigned char)(pat ^ 0x5A)) {
            munmap(p, 4096);
            ok = 0;
            break;
        }
        if (munmap(p, 4096) != 0) {
            ok = 0;
            break;
        }
    }

    close(pfd[0]);
    close(pfd[1]);
    *ok_out = ok;
}

static void *quiesce_stress_worker(void *arg)
{
    struct quiesce_stress_ctx *c = (struct quiesce_stress_ctx *)arg;
    quiesce_stress_run(c->id, c->start_flag, &c->ok);
    return NULL;
}

void test_thread_cross_core_mm_quiesce(void)
{
    int start_flag = 0;
    pthread_t th[QUIESCE_WORKERS];
    struct quiesce_stress_ctx ctx[QUIESCE_WORKERS];
    int created = 0;

    for (int i = 0; i < QUIESCE_WORKERS; i++) {
        ctx[i].id = i + 1;
        ctx[i].start_flag = &start_flag;
        ctx[i].ok = 0;
        if (pthread_create(&th[i], NULL, quiesce_stress_worker, &ctx[i]) == 0)
            created++;
    }

    __atomic_store_n(&start_flag, 1, __ATOMIC_RELEASE);

    int main_ok = 0;
    quiesce_stress_run(0, &start_flag, &main_ok);

    for (int i = 0; i < created; i++)
        pthread_join(th[i], NULL);

    int all_ok = (created == QUIESCE_WORKERS && main_ok);
    for (int i = 0; i < created; i++) {
        if (!ctx[i].ok)
            all_ok = 0;
    }
    CHECK3(all_ok, "thread_cross_core_mm_quiesce",
           "4-thread cross-core mmap/mprotect/munmap + pipe uaccess quiesce stress passed");
}

/* ── Case 12: thread_rwlock ───────────────────────────────── */

#define RW_READERS 3
#define RW_ITERS   200

struct rwlock_ctx {
    pthread_rwlock_t rw;
    int value;
    int active_readers;
    int max_readers;
    int violation;
};

static void *rw_reader_worker(void *arg)
{
    struct rwlock_ctx *c = (struct rwlock_ctx *)arg;
    for (int i = 0; i < RW_ITERS; i++) {
        pthread_rwlock_rdlock(&c->rw);
        int r = __atomic_add_fetch(&c->active_readers, 1, __ATOMIC_SEQ_CST);
        int m = __atomic_load_n(&c->max_readers, __ATOMIC_RELAXED);
        while (r > m && !__atomic_compare_exchange_n(&c->max_readers, &m, r, 0,
                                                     __ATOMIC_RELAXED, __ATOMIC_RELAXED))
            ;
        int v1 = __atomic_load_n(&c->value, __ATOMIC_RELAXED);
        sched_yield();
        int v2 = __atomic_load_n(&c->value, __ATOMIC_RELAXED);
        if (v1 != v2)
            __atomic_store_n(&c->violation, 1, __ATOMIC_RELEASE);
        __atomic_sub_fetch(&c->active_readers, 1, __ATOMIC_SEQ_CST);
        pthread_rwlock_unlock(&c->rw);
    }
    return NULL;
}

static void *rw_writer_worker(void *arg)
{
    struct rwlock_ctx *c = (struct rwlock_ctx *)arg;
    for (int i = 0; i < RW_ITERS; i++) {
        pthread_rwlock_wrlock(&c->rw);
        if (__atomic_load_n(&c->active_readers, __ATOMIC_SEQ_CST) != 0)
            __atomic_store_n(&c->violation, 1, __ATOMIC_RELEASE);
        int v = c->value + 1;
        sched_yield();
        c->value = v;
        pthread_rwlock_unlock(&c->rw);
    }
    return NULL;
}

static void test_thread_rwlock(void)
{
    struct rwlock_ctx c;
    memset(&c, 0, sizeof(c));
    CHECK3(pthread_rwlock_init(&c.rw, NULL) == 0, "thread_rwlock", "init");
    CHECK3(pthread_rwlock_unlock(&c.rw) == EPERM, "thread_rwlock", "unlock unlocked -> EPERM");

    CHECK3(pthread_rwlock_trywrlock(&c.rw) == 0, "thread_rwlock", "trywrlock");
    CHECK3(pthread_rwlock_tryrdlock(&c.rw) == EBUSY, "thread_rwlock", "tryrdlock while wr -> EBUSY");
    CHECK3(pthread_rwlock_trywrlock(&c.rw) == EBUSY, "thread_rwlock", "trywrlock while wr -> EBUSY");
    CHECK3(pthread_rwlock_destroy(&c.rw) == EBUSY, "thread_rwlock", "destroy while held -> EBUSY");
    CHECK3(pthread_rwlock_unlock(&c.rw) == 0, "thread_rwlock", "unlock wr");

    pthread_t rd[RW_READERS], wr;
    for (int i = 0; i < RW_READERS; i++)
        pthread_create(&rd[i], NULL, rw_reader_worker, &c);
    pthread_create(&wr, NULL, rw_writer_worker, &c);
    for (int i = 0; i < RW_READERS; i++)
        pthread_join(rd[i], NULL);
    pthread_join(wr, NULL);

    CHECK3(!c.violation && c.value == RW_ITERS, "thread_rwlock",
           "concurrent readers and exclusive writer preserved invariants");
    CHECK3(pthread_rwlock_destroy(&c.rw) == 0, "thread_rwlock", "destroy");
}

/* ── Case 13: thread_barrier ──────────────────────────────── */

#define BARRIER_THREADS 4
#define BARRIER_PHASES  3

struct barrier_ctx {
    pthread_barrier_t bar;
    int serial_counts[BARRIER_PHASES];
    int arrivals[BARRIER_PHASES];
};

static void *barrier_worker(void *arg)
{
    struct barrier_ctx *c = (struct barrier_ctx *)arg;
    for (int p = 0; p < BARRIER_PHASES; p++) {
        __atomic_add_fetch(&c->arrivals[p], 1, __ATOMIC_SEQ_CST);
        int rc = pthread_barrier_wait(&c->bar);
        if (rc == PTHREAD_BARRIER_SERIAL_THREAD)
            __atomic_add_fetch(&c->serial_counts[p], 1, __ATOMIC_SEQ_CST);
        else if (rc != 0)
            return (void *)(intptr_t)-1;
    }
    return NULL;
}

static void test_thread_barrier(void)
{
    struct barrier_ctx c;
    memset(&c, 0, sizeof(c));
    CHECK3(pthread_barrier_init(&c.bar, NULL, 0) == EINVAL, "thread_barrier", "count 0 -> EINVAL");
    CHECK3(pthread_barrier_init(&c.bar, NULL, BARRIER_THREADS) == 0, "thread_barrier", "init");

    pthread_t th[BARRIER_THREADS];
    for (int i = 0; i < BARRIER_THREADS; i++)
        pthread_create(&th[i], NULL, barrier_worker, &c);
    int ok = 1;
    for (int i = 0; i < BARRIER_THREADS; i++) {
        void *ret = NULL;
        pthread_join(th[i], &ret);
        if (ret != NULL)
            ok = 0;
    }
    for (int p = 0; p < BARRIER_PHASES; p++) {
        if (c.arrivals[p] != BARRIER_THREADS || c.serial_counts[p] != 1)
            ok = 0;
    }
    CHECK3(ok, "thread_barrier", "4 threads x 3 phases with 1 serial thread each");
    CHECK3(pthread_barrier_destroy(&c.bar) == 0, "thread_barrier", "destroy");
}

/* ── Case 14: thread_atfork ───────────────────────────────── */

static int g_atfork_log[8];
static int g_atfork_len;
static int g_atfork_active;

static void af_record(int v)
{
    if (g_atfork_active && g_atfork_len < 8)
        g_atfork_log[g_atfork_len++] = v;
}

static void af_prepare1(void) { af_record(1); }
static void af_parent1(void)  { af_record(10); }
static void af_child1(void)   { af_record(100); }
static void af_prepare2(void) { af_record(2); }
static void af_parent2(void)  { af_record(20); }
static void af_child2(void)   { af_record(200); }

static void test_thread_atfork(void)
{
    static int registered = 0;
    if (!registered) {
        int r1 = pthread_atfork(af_prepare1, af_parent1, af_child1);
        int r2 = pthread_atfork(af_prepare2, af_parent2, af_child2);
        CHECK3(r1 == 0 && r2 == 0, "thread_atfork", "register handlers");
        registered = 1;
    }

    g_atfork_len = 0;
    memset(g_atfork_log, 0, sizeof(g_atfork_log));
    g_atfork_active = 1;
    int64_t pid = fork();
    CHECK3(pid >= 0, "thread_atfork", "fork succeeds");
    if (pid == 0) {
        g_atfork_active = 0;
        int ok = (g_atfork_len == 4 &&
                  g_atfork_log[0] == 2 && g_atfork_log[1] == 1 &&
                  g_atfork_log[2] == 100 && g_atfork_log[3] == 200);
        _exit(ok ? 0 : 1);
    } else if (pid > 0) {
        g_atfork_active = 0;
        int status = -1;
        waitpid(pid, &status, 0);
        int parent_ok = (g_atfork_len == 4 &&
                         g_atfork_log[0] == 2 && g_atfork_log[1] == 1 &&
                         g_atfork_log[2] == 10 && g_atfork_log[3] == 20);
        CHECK3(parent_ok, "thread_atfork", "parent saw LIFO prepare + FIFO parent");
        CHECK3(status == 0, "thread_atfork", "child saw LIFO prepare + FIFO child");
    } else {
        g_atfork_active = 0;
    }
}

/* ── Case 15: thread_semaphore ────────────────────────────── */

struct sem_ctx {
    sem_t sem;
    int consumed;
};

static void *sem_consumer(void *arg)
{
    struct sem_ctx *c = (struct sem_ctx *)arg;
    for (int i = 0; i < 5; i++) {
        if (sem_wait(&c->sem) != 0)
            return (void *)(intptr_t)-1;
        __atomic_add_fetch(&c->consumed, 1, __ATOMIC_SEQ_CST);
    }
    return NULL;
}

static void test_thread_semaphore(void)
{
    struct sem_ctx c;
    c.consumed = 0;
    CHECK3(sem_init(&c.sem, 0, 0) == 0, "thread_semaphore", "sem_init");
    CHECK3(sem_trywait(&c.sem) == -1 && errno == EAGAIN, "thread_semaphore", "trywait empty -> EAGAIN");

    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_nsec += 50000000L;
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec += 1;
        ts.tv_nsec -= 1000000000L;
    }
    CHECK3(sem_timedwait(&c.sem, &ts) == -1 && errno == ETIMEDOUT,
           "thread_semaphore", "timedwait empty -> ETIMEDOUT");

    pthread_t th;
    pthread_create(&th, NULL, sem_consumer, &c);
    for (int i = 0; i < 5; i++) {
        CHECK3(sem_post(&c.sem) == 0, "thread_semaphore", "sem_post");
        sleep_ms(10);
    }
    void *ret = NULL;
    pthread_join(th, &ret);

    int val = -1;
    CHECK3(sem_getvalue(&c.sem, &val) == 0 && val == 0, "thread_semaphore", "sem_getvalue == 0");
    CHECK3(ret == NULL && c.consumed == 5, "thread_semaphore", "consumer received all 5 posts");
    CHECK3(sem_destroy(&c.sem) == 0, "thread_semaphore", "sem_destroy");
}

/* Declarative .systest_cases registrations (auto-discovered at link time). */
SYSTEST_CASE_EX(thread, thread_basic_join, "thread basic join", test_thread_basic_join, 1, 0);
SYSTEST_CASE_EX(thread, thread_mutex_contention, "thread mutex contention", test_thread_mutex_contention, 1, 0);
SYSTEST_CASE_EX(thread, thread_futex_same_page, "thread futex same page", test_thread_futex_same_page, 1, 0);
SYSTEST_CASE_EX(thread, thread_cond_and_timeout, "thread cond and timeout", test_thread_cond_and_timeout, 1, 0);
SYSTEST_CASE_EX(thread, thread_once_and_tsd, "thread once and tsd", test_thread_once_and_tsd, 1, 0);
SYSTEST_CASE_EX(thread, thread_errno_isolation, "thread errno isolation", test_thread_errno_isolation, 1, 0);
SYSTEST_CASE_EX(thread, thread_malloc_stdio_stress, "thread malloc stdio stress", test_thread_malloc_stdio_stress, 1, 0);
SYSTEST_CASE_EX(thread, thread_detach_churn, "thread detach churn", test_thread_detach_churn, 1, 0);
SYSTEST_CASE_EX(thread, thread_main_exit_group_exit, "thread main/group exit", test_thread_main_exit_group_exit, 1, 0);
SYSTEST_CASE_EX(thread, thread_vm_smp_stress, "thread vm smp stress", test_thread_vm_smp_stress, 1, 0);
SYSTEST_CASE_EX(thread, thread_cross_core_mm_quiesce, "thread cross-core mm quiesce", test_thread_cross_core_mm_quiesce, 1, 0);
SYSTEST_CASE_EX(thread, thread_rwlock, "thread rwlock", test_thread_rwlock, 1, 0);
SYSTEST_CASE_EX(thread, thread_barrier, "thread barrier", test_thread_barrier, 1, 0);
SYSTEST_CASE_EX(thread, thread_atfork, "thread atfork", test_thread_atfork, 1, 0);
SYSTEST_CASE_EX(thread, thread_semaphore, "thread semaphore", test_thread_semaphore, 1, 0);
