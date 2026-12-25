#include "systest.h"

static volatile int g_alrm_count = 0;
static volatile int g_alrm_sig = 0;
static volatile int g_vtalrm_count = 0;
static volatile int g_vtalrm_sig = 0;
static volatile int g_prof_count = 0;
static volatile int g_prof_sig = 0;

static void on_sigalrm(int sig)
{
    g_alrm_sig = sig;
    g_alrm_count++;
}

static void on_sigvtalrm(int sig)
{
    g_vtalrm_sig = sig;
    g_vtalrm_count++;
}

static void on_sigprof(int sig)
{
    g_prof_sig = sig;
    g_prof_count++;
}

static int64_t mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + (int64_t)ts.tv_nsec / 1000000;
}

static void sleep_ms(int64_t ms)
{
    struct timespec req = {
        .tv_sec = (uint64_t)(ms / 1000),
        .tv_nsec = (uint64_t)((ms % 1000) * 1000000LL),
    };
    nanosleep(&req, NULL);
}

static uint64_t tv_to_us(const struct timeval *tv)
{
    return tv->tv_sec * 1000000ULL + tv->tv_usec;
}

static int tv_is_zero(const struct timeval *tv)
{
    return tv->tv_sec == 0 && tv->tv_usec == 0;
}

static void disarm_timer(int which)
{
    struct itimerval zero = { { 0, 0 }, { 0, 0 } };
    setitimer(which, &zero, NULL);
}

static void disarm_all(void)
{
    disarm_timer(ITIMER_REAL);
    disarm_timer(ITIMER_VIRTUAL);
    disarm_timer(ITIMER_PROF);
}

/* Standalone argv sub-mode for itimer_exec_preserve (called before SELECT). */
void itimer_exec_probe(int argc, char **argv)
{
    if (argc < 1 || !argv || !argv[0] || strcmp(argv[0], "itimer-exec-probe") != 0)
        return;

    g_alrm_count = 0;
    g_alrm_sig = 0;
    if (signal(SIGALRM, on_sigalrm) == SIG_ERR)
        _exit(2);

    int64_t start = mono_ms();
    while (g_alrm_count == 0 && (mono_ms() - start) < 2000)
        sleep_ms(20);

    _exit((g_alrm_count == 1 && g_alrm_sig == SIGALRM) ? 0 : 1);
}

void test_itimer_one_shot(void)
{
    g_alrm_count = 0;
    g_alrm_sig = 0;
    signal(SIGALRM, on_sigalrm);

    struct itimerval it = { .it_interval = { 0, 0 }, .it_value = { 0, 50000 } };
    int rc = setitimer(ITIMER_REAL, &it, NULL);
    CHECK3(rc == 0, "itimer_one_shot", "setitimer armed 50ms");

    int64_t start = mono_ms();
    while (g_alrm_count == 0 && (mono_ms() - start) < 2000)
        sleep_ms(20);

    CHECK3(g_alrm_count == 1 && g_alrm_sig == SIGALRM,
           "itimer_one_shot", "fired once with SIGALRM");

    sleep_ms(100);
    CHECK3(g_alrm_count == 1, "itimer_one_shot", "did not re-fire");

    struct itimerval cur = { { 1, 1 }, { 1, 1 } };
    rc = getitimer(ITIMER_REAL, &cur);
    CHECK3(rc == 0 && tv_is_zero(&cur.it_value) && tv_is_zero(&cur.it_interval),
           "itimer_one_shot", "getitimer zero after expiry");

    disarm_timer(ITIMER_REAL);
    signal(SIGALRM, SIG_DFL);
}

void test_itimer_cancel(void)
{
    g_alrm_count = 0;
    signal(SIGALRM, on_sigalrm);

    struct itimerval it = { .it_interval = { 0, 50000 }, .it_value = { 0, 100000 } };
    int rc = setitimer(ITIMER_REAL, &it, NULL);
    CHECK3(rc == 0, "itimer_cancel", "armed");

    struct itimerval zero = { { 0, 0 }, { 0, 0 } };
    struct itimerval old = { { 0, 0 }, { 0, 0 } };
    rc = setitimer(ITIMER_REAL, &zero, &old);
    CHECK3(rc == 0 && !tv_is_zero(&old.it_value) && old.it_interval.tv_usec == 50000,
           "itimer_cancel", "disarm returned old remaining & interval");

    sleep_ms(200);
    CHECK3(g_alrm_count == 0, "itimer_cancel", "no signal after cancel");

    signal(SIGALRM, SIG_DFL);
}

void test_itimer_periodic(void)
{
    g_alrm_count = 0;
    signal(SIGALRM, on_sigalrm);

    struct itimerval it = { .it_interval = { 0, 40000 }, .it_value = { 0, 40000 } };
    int rc = setitimer(ITIMER_REAL, &it, NULL);
    CHECK3(rc == 0, "itimer_periodic", "armed 40ms periodic");

    int64_t start = mono_ms();
    while (g_alrm_count < 3 && (mono_ms() - start) < 2000)
        sleep_ms(20);

    CHECKF(g_alrm_count >= 3, "itimer_periodic",
           "count>=3", "got %d", g_alrm_count);

    disarm_timer(ITIMER_REAL);
    int after_disarm = g_alrm_count;
    sleep_ms(100);
    CHECK3(g_alrm_count == after_disarm,
           "itimer_periodic", "stopped after disarm");

    signal(SIGALRM, SIG_DFL);
}

void test_itimer_getitimer(void)
{
    struct itimerval it = { .it_interval = { 0, 250000 }, .it_value = { 2, 0 } };
    int rc = setitimer(ITIMER_REAL, &it, NULL);
    CHECK3(rc == 0, "itimer_getitimer", "armed REAL 2s");

    struct itimerval cur1 = { 0 };
    rc = getitimer(ITIMER_REAL, &cur1);
    uint64_t rem1 = tv_to_us(&cur1.it_value);
    CHECK3(rc == 0 && rem1 > 0 && rem1 <= 2000000ULL &&
           cur1.it_interval.tv_sec == 0 && cur1.it_interval.tv_usec == 250000,
           "itimer_getitimer", "initial REAL readback");

    sleep_ms(100);
    struct itimerval cur2 = { 0 };
    rc = getitimer(ITIMER_REAL, &cur2);
    uint64_t rem2 = tv_to_us(&cur2.it_value);
    CHECKF(rc == 0 && rem2 > 0 && rem2 < rem1,
           "itimer_getitimer", "REAL decreased", "rem1=%llu rem2=%llu",
           (unsigned long long)rem1, (unsigned long long)rem2);

    struct itimerval cpu_it = { .it_interval = { 0, 100000 }, .it_value = { 1, 500000 } };
    struct itimerval vcur = { 0 }, pcur = { 0 };
    CHECK3(setitimer(ITIMER_VIRTUAL, &cpu_it, NULL) == 0 &&
           getitimer(ITIMER_VIRTUAL, &vcur) == 0 &&
           !tv_is_zero(&vcur.it_value) && vcur.it_interval.tv_usec == 100000,
           "itimer_getitimer", "VIRTUAL readback");
    CHECK3(setitimer(ITIMER_PROF, &cpu_it, NULL) == 0 &&
           getitimer(ITIMER_PROF, &pcur) == 0 &&
           !tv_is_zero(&pcur.it_value) && pcur.it_interval.tv_usec == 100000,
           "itimer_getitimer", "PROF readback");

    disarm_all();
}

void test_itimer_nanosleep_eintr(void)
{
    /* 1. Handler interrupts nanosleep with EINTR and valid rem. */
    g_alrm_count = 0;
    signal(SIGALRM, on_sigalrm);
    struct itimerval it = { .it_interval = { 0, 0 }, .it_value = { 0, 50000 } };
    setitimer(ITIMER_REAL, &it, NULL);

    struct timespec req = { .tv_sec = 2, .tv_nsec = 0 };
    struct timespec rem = { .tv_sec = 0, .tv_nsec = 0 };
    errno = 0;
    int rc = nanosleep(&req, &rem);
    CHECK3(rc == -1 && errno == EINTR && g_alrm_count == 1,
           "itimer_nanosleep_eintr", "handler interrupted nanosleep with EINTR");
    CHECK3(rem.tv_sec >= 1 && rem.tv_sec <= 2 && rem.tv_nsec < 1000000000ULL,
           "itimer_nanosleep_eintr", "remaining timespec plausible");
    disarm_timer(ITIMER_REAL);

    /* 2. SIG_IGN: nanosleep completes full duration without EINTR. */
    signal(SIGALRM, SIG_IGN);
    struct itimerval it40 = { .it_interval = { 0, 0 }, .it_value = { 0, 40000 } };
    setitimer(ITIMER_REAL, &it40, NULL);
    struct timespec req120 = { .tv_sec = 0, .tv_nsec = 120000000 };
    int64_t t0 = mono_ms();
    rc = nanosleep(&req120, NULL);
    int64_t elapsed = mono_ms() - t0;
    CHECKF(rc == 0 && elapsed >= 100,
           "itimer_nanosleep_eintr", "SIG_IGN completed full sleep",
           "rc=%d elapsed=%ldms", rc, (long)elapsed);
    disarm_timer(ITIMER_REAL);

    /* 3. Blocked default SIGALRM: nanosleep completes full duration, not killed. */
    signal(SIGALRM, SIG_DFL);
    sigset_t alrm_mask = 0, old_mask = 0;
    sigaddset(&alrm_mask, SIGALRM);
    sigprocmask(SIG_BLOCK, &alrm_mask, &old_mask);

    setitimer(ITIMER_REAL, &it40, NULL);
    t0 = mono_ms();
    rc = nanosleep(&req120, NULL);
    elapsed = mono_ms() - t0;
    CHECKF(rc == 0 && elapsed >= 100,
           "itimer_nanosleep_eintr", "blocked SIG_DFL completed full sleep",
           "rc=%d elapsed=%ldms", rc, (long)elapsed);

    disarm_timer(ITIMER_REAL);
    /* Discard pending SIGALRM before unblocking so SIG_DFL doesn't kill us. */
    signal(SIGALRM, SIG_IGN);
    sigprocmask(SIG_SETMASK, &old_mask, NULL);
    signal(SIGALRM, SIG_DFL);

    /* 4. Adjacent SIGTERM blocked only: SIGALRM handler still interrupts. */
    sigset_t term_mask = 0;
    sigaddset(&term_mask, SIGTERM);
    sigprocmask(SIG_BLOCK, &term_mask, &old_mask);

    g_alrm_count = 0;
    signal(SIGALRM, on_sigalrm);
    setitimer(ITIMER_REAL, &it40, NULL);
    errno = 0;
    rc = nanosleep(&req, &rem);
    CHECK3(rc == -1 && errno == EINTR && g_alrm_count == 1,
           "itimer_nanosleep_eintr", "SIGTERM-only block still delivers SIGALRM");

    disarm_timer(ITIMER_REAL);
    sigprocmask(SIG_SETMASK, &old_mask, NULL);
    signal(SIGALRM, SIG_DFL);
}

void test_itimer_fork_clear(void)
{
    struct itimerval it = { .it_interval = { 0, 50000 }, .it_value = { 2, 0 } };
    setitimer(ITIMER_REAL, &it, NULL);
    setitimer(ITIMER_VIRTUAL, &it, NULL);
    setitimer(ITIMER_PROF, &it, NULL);

    pid_t pid = fork();
    if (pid < 0) {
        disarm_all();
        FAIL("itimer_fork_clear: fork failed");
        return;
    }
    if (pid == 0) {
        struct itimerval r = { { 1, 1 }, { 1, 1 } };
        struct itimerval v = { { 1, 1 }, { 1, 1 } };
        struct itimerval p = { { 1, 1 }, { 1, 1 } };
        int ok = (getitimer(ITIMER_REAL, &r) == 0 &&
                  getitimer(ITIMER_VIRTUAL, &v) == 0 &&
                  getitimer(ITIMER_PROF, &p) == 0 &&
                  tv_is_zero(&r.it_value) && tv_is_zero(&r.it_interval) &&
                  tv_is_zero(&v.it_value) && tv_is_zero(&v.it_interval) &&
                  tv_is_zero(&p.it_value) && tv_is_zero(&p.it_interval));
        _exit(ok ? 0 : 1);
    }

    int status = 0;
    pid_t w = waitpid(pid, &status, 0);
    disarm_all();
    CHECK3(w == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0,
           "itimer_fork_clear", "child cleared all three itimers");
}

void test_itimer_exec_preserve(void)
{
    pid_t pid = fork();
    if (pid < 0) {
        FAIL("itimer_exec_preserve: fork failed");
        return;
    }
    if (pid == 0) {
        /* Arm ITIMER_REAL after fork() and before execve(), with ample lead. */
        struct itimerval it = { .it_interval = { 0, 0 }, .it_value = { 0, 300000 } };
        if (setitimer(ITIMER_REAL, &it, NULL) != 0)
            _exit(3);
        char *av[2] = { (char *)"itimer-exec-probe", NULL };
        execve("/bin/systest", av, NULL);
        _exit(127);
    }

    int status = 0;
    pid_t w = waitpid(pid, &status, 0);
    CHECKF(w == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0,
           "itimer_exec_preserve", "REAL preserved across execve",
           "w=%d status=0x%x", (int)w, status);
}

void test_itimer_abi_edges(void)
{
    struct itimerval cur = { 0 };
    struct itimerval valid = { .it_interval = { 0, 0 }, .it_value = { 5, 0 } };

    /* Invalid which */
    int bad_which[] = { -1, 3, 99 };
    for (unsigned i = 0; i < sizeof(bad_which) / sizeof(bad_which[0]); i++) {
        errno = 0;
        int rc1 = setitimer(bad_which[i], &valid, NULL);
        int e1 = errno;
        errno = 0;
        int rc2 = getitimer(bad_which[i], &cur);
        int e2 = errno;
        CHECK3(rc1 == -1 && e1 == EINVAL && rc2 == -1 && e2 == EINVAL,
               "itimer_abi_edges", "bad which -> EINVAL");
    }

    /* Arm REAL to 5s to verify invalid inputs preserve old timer. */
    CHECK3(setitimer(ITIMER_REAL, &valid, NULL) == 0,
           "itimer_abi_edges", "armed baseline 5s");

    struct itimerval bad_cases[] = {
        { .it_interval = { 0, 0 }, .it_value = { 0, 1000000 } },
        { .it_interval = { 0, 1000000 }, .it_value = { 1, 0 } },
        { .it_interval = { 0, 0 }, .it_value = { (uint64_t)-1, 0 } },
        { .it_interval = { (uint64_t)-1, 0 }, .it_value = { 1, 0 } },
        { .it_interval = { 0, 0 }, .it_value = { 0, (uint64_t)-1 } },
        { .it_interval = { 0, (uint64_t)-1 }, .it_value = { 1, 0 } },
        { .it_interval = { 0, 0 }, .it_value = { 10000000000ULL, 0 } },
    };
    for (unsigned i = 0; i < sizeof(bad_cases) / sizeof(bad_cases[0]); i++) {
        errno = 0;
        int rc = setitimer(ITIMER_REAL, &bad_cases[i], NULL);
        CHECK3(rc == -1 && errno == EINVAL,
               "itimer_abi_edges", "invalid timeval -> EINVAL");
    }

    CHECK3(getitimer(ITIMER_REAL, &cur) == 0 && !tv_is_zero(&cur.it_value),
           "itimer_abi_edges", "invalid setitimer preserved existing timer");

    /* NULL-new isolation: NULL new_value disarms ONLY the selected timer. */
    struct itimerval virt = { .it_interval = { 0, 0 }, .it_value = { 5, 0 } };
    setitimer(ITIMER_VIRTUAL, &virt, NULL);
    CHECK3(setitimer(ITIMER_REAL, NULL, NULL) == 0,
           "itimer_abi_edges", "NULL new_value accepted");
    struct itimerval rcur = { 0 }, vcur = { 0 };
    CHECK3(getitimer(ITIMER_REAL, &rcur) == 0 && tv_is_zero(&rcur.it_value) &&
           getitimer(ITIMER_VIRTUAL, &vcur) == 0 && !tv_is_zero(&vcur.it_value),
           "itimer_abi_edges", "NULL new_value disarmed only selected timer");

    /* Bad old_value pointer returns EFAULT, but new timer is armed. */
    errno = 0;
    int rc = setitimer(ITIMER_REAL, &valid, (struct itimerval *)0x1);
    CHECK3(rc == -1 && errno == EFAULT,
           "itimer_abi_edges", "bad old_value -> EFAULT");
    rcur = (struct itimerval){ 0 };
    CHECK3(getitimer(ITIMER_REAL, &rcur) == 0 && !tv_is_zero(&rcur.it_value),
           "itimer_abi_edges", "new timer still armed after bad old_value EFAULT");

    disarm_all();
}

void test_itimer_alarm_rounding(void)
{
    struct {
        uint64_t sec;
        uint64_t usec;
        unsigned int expect;
        const char *label;
    } rounds[] = {
        { 1, 250000, 1, "1.25s -> 1" },
        { 1, 750000, 2, "1.75s -> 2" },
        { 0, 250000, 1, "0.25s -> 1" },
    };

    for (unsigned i = 0; i < sizeof(rounds) / sizeof(rounds[0]); i++) {
        struct itimerval it = {
            .it_interval = { 0, 0 },
            .it_value = { rounds[i].sec, rounds[i].usec },
        };
        CHECK3(setitimer(ITIMER_REAL, &it, NULL) == 0,
               "itimer_alarm_rounding", rounds[i].label);
        unsigned int prev = alarm(0);
        if (prev == rounds[i].expect)
            PASS("itimer_alarm_rounding (%s)", rounds[i].label);
        else
            FAIL("itimer_alarm_rounding: %s expected %u got %u",
                 rounds[i].label, rounds[i].expect, prev);
    }

    CHECK3(alarm(2) == 0, "itimer_alarm_rounding", "alarm(2) returns 0");
    unsigned int rem = alarm(0);
    CHECKF(rem == 2, "itimer_alarm_rounding", "alarm(0) returns 2", "got %u", rem);
    CHECK3(alarm(0) == 0, "itimer_alarm_rounding", "second alarm(0) returns 0");
}

void test_itimer_default_terminate(void)
{
    pid_t pid = fork();
    if (pid < 0) {
        FAIL("itimer_default_terminate: fork failed");
        return;
    }
    if (pid == 0) {
        signal(SIGALRM, SIG_DFL);
        sigset_t unblk = 0;
        sigaddset(&unblk, SIGALRM);
        sigprocmask(SIG_UNBLOCK, &unblk, NULL);

        struct itimerval it = { .it_interval = { 0, 0 }, .it_value = { 0, 50000 } };
        setitimer(ITIMER_REAL, &it, NULL);
        sleep_ms(5000);
        _exit(0);
    }

    int status = 0;
    pid_t w = waitpid(pid, &status, 0);
    CHECKF(w == pid && WIFSIGNALED(status) && WTERMSIG(status) == SIGALRM,
           "itimer_default_terminate", "killed by SIGALRM",
           "w=%d status=0x%x", (int)w, status);
}

void test_itimer_cpu_virt(void)
{
    g_vtalrm_count = 0;
    g_vtalrm_sig = 0;
    signal(SIGVTALRM, on_sigvtalrm);

    struct itimerval it = { .it_interval = { 0, 0 }, .it_value = { 0, 50000 } };
    int rc = setitimer(ITIMER_VIRTUAL, &it, NULL);
    CHECK3(rc == 0, "itimer_cpu_virt", "armed 50ms VIRTUAL");

    int64_t start = mono_ms();
    while (g_vtalrm_count == 0 && (mono_ms() - start) < 3000) {
        for (volatile int i = 0; i < 100000; i++) {}
    }

    CHECKF(g_vtalrm_count == 1 && g_vtalrm_sig == SIGVTALRM,
           "itimer_cpu_virt", "SIGVTALRM fired once",
           "count=%d sig=%d", g_vtalrm_count, g_vtalrm_sig);

    disarm_timer(ITIMER_VIRTUAL);
    signal(SIGVTALRM, SIG_DFL);
}

void test_itimer_cpu_prof(void)
{
    g_prof_count = 0;
    g_prof_sig = 0;
    signal(SIGPROF, on_sigprof);

    struct itimerval it = { .it_interval = { 0, 0 }, .it_value = { 0, 50000 } };
    int rc = setitimer(ITIMER_PROF, &it, NULL);
    CHECK3(rc == 0, "itimer_cpu_prof", "armed 50ms PROF");

    int64_t start = mono_ms();
    while (g_prof_count == 0 && (mono_ms() - start) < 3000) {
        for (volatile int i = 0; i < 100000; i++) {}
    }

    CHECKF(g_prof_count == 1 && g_prof_sig == SIGPROF,
           "itimer_cpu_prof", "SIGPROF fired once",
           "count=%d sig=%d", g_prof_count, g_prof_sig);

    disarm_timer(ITIMER_PROF);
    signal(SIGPROF, SIG_DFL);
}

void test_itimer_cpu_sleep_free(void)
{
    g_vtalrm_count = 0;
    g_prof_count = 0;
    signal(SIGVTALRM, on_sigvtalrm);
    signal(SIGPROF, on_sigprof);

    struct itimerval it = { .it_interval = { 0, 0 }, .it_value = { 0, 100000 } };
    CHECK3(setitimer(ITIMER_VIRTUAL, &it, NULL) == 0 &&
           setitimer(ITIMER_PROF, &it, NULL) == 0,
           "itimer_cpu_sleep_free", "armed VIRTUAL & PROF 100ms");

    struct itimerval v_before = { 0 }, p_before = { 0 };
    getitimer(ITIMER_VIRTUAL, &v_before);
    getitimer(ITIMER_PROF, &p_before);

    /* Sleep > 2x CPU budget (250ms wall clock). */
    sleep_ms(250);

    struct itimerval v_after = { 0 }, p_after = { 0 };
    getitimer(ITIMER_VIRTUAL, &v_after);
    getitimer(ITIMER_PROF, &p_after);

    CHECK3(g_vtalrm_count == 0 && g_prof_count == 0,
           "itimer_cpu_sleep_free", "no CPU signal during sleep");
    CHECKF(tv_to_us(&v_after.it_value) >= 50000ULL &&
           tv_to_us(&p_after.it_value) >= 50000ULL,
           "itimer_cpu_sleep_free", "remaining CPU budget preserved",
           "v=%llu->%llu p=%llu->%llu",
           (unsigned long long)tv_to_us(&v_before.it_value),
           (unsigned long long)tv_to_us(&v_after.it_value),
           (unsigned long long)tv_to_us(&p_before.it_value),
           (unsigned long long)tv_to_us(&p_after.it_value));

    disarm_all();
    signal(SIGVTALRM, SIG_DFL);
    signal(SIGPROF, SIG_DFL);
}

/* Declarative .systest_cases registrations (auto-discovered at link time). */
SYSTEST_CASE_EX(itimer, itimer_one_shot, "itimer one shot", test_itimer_one_shot, 1, 0);
SYSTEST_CASE_EX(itimer, itimer_cancel, "itimer cancel", test_itimer_cancel, 1, 0);
SYSTEST_CASE_EX(itimer, itimer_periodic, "itimer periodic", test_itimer_periodic, 1, 0);
SYSTEST_CASE_EX(itimer, itimer_getitimer, "itimer getitimer", test_itimer_getitimer, 1, 0);
SYSTEST_CASE_EX(itimer, itimer_nanosleep_eintr, "itimer nanosleep eintr", test_itimer_nanosleep_eintr, 1, 0);
SYSTEST_CASE_EX(itimer, itimer_fork_clear, "itimer fork clear", test_itimer_fork_clear, 1, 0);
SYSTEST_CASE_EX(itimer, itimer_exec_preserve, "itimer exec preserve", test_itimer_exec_preserve, 1, 0);
SYSTEST_CASE_EX(itimer, itimer_abi_edges, "itimer abi edges", test_itimer_abi_edges, 1, 0);
SYSTEST_CASE_EX(itimer, itimer_alarm_rounding, "itimer alarm rounding", test_itimer_alarm_rounding, 1, 0);
SYSTEST_CASE_EX(itimer, itimer_default_terminate, "itimer default terminate", test_itimer_default_terminate, 1, 0);
SYSTEST_CASE_EX(itimer, itimer_cpu_virt, "itimer cpu virt", test_itimer_cpu_virt, 1, 0);
SYSTEST_CASE_EX(itimer, itimer_cpu_prof, "itimer cpu prof", test_itimer_cpu_prof, 1, 0);
SYSTEST_CASE_EX(itimer, itimer_cpu_sleep_free, "itimer cpu sleep free", test_itimer_cpu_sleep_free, 1, 0);
