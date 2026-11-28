/* user/itimer_probe.c — aarch64 product acceptance probe for interval timers. */
#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static volatile int g_sig = 0;
static volatile int g_count = 0;

static void on_sig(int sig)
{
    g_sig = sig;
    g_count++;
}

static int64_t mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + (int64_t)ts.tv_nsec / 1000000;
}

static int test_real_handlers(void)
{
    enum { NWORKERS = 4 };
    int64_t pids[NWORKERS];
    int all_ok = 1;

    for (int i = 0; i < NWORKERS; i++) {
        int64_t pid = fork();
        if (pid < 0) {
            all_ok = 0;
            pids[i] = -1;
            continue;
        }
        if (pid == 0) {
            g_sig = 0;
            g_count = 0;
            struct sigaction sa = {0};
            sa.sa_handler = on_sig;
            sa.sa_flags = 0;
            if (sigaction(SIGALRM, &sa, NULL) != 0)
                _exit(2);

            struct itimerval it = {
                .it_interval = { 0, 0 },
                .it_value = { 0, 80000 + i * 20000 },
            };
            if (setitimer(ITIMER_REAL, &it, NULL) != 0)
                _exit(3);

            struct timespec req = { .tv_sec = 0, .tv_nsec = 500000000 };
            errno = 0;
            int rc = nanosleep(&req, NULL);
            if (rc == -1 && errno == EINTR && g_count == 1 && g_sig == SIGALRM) {
                printf("itimer-probe: real_handler pid=%ld sig=%d count=%d PASS\n",
                       (long)getpid(), g_sig, g_count);
                fflush(stdout);
                _exit(0);
            }
            printf("itimer-probe: real_handler pid=%ld rc=%d errno=%d sig=%d count=%d FAIL\n",
                   (long)getpid(), rc, errno, g_sig, g_count);
            fflush(stdout);
            _exit(1);
        }
        pids[i] = pid;
    }

    for (int i = 0; i < NWORKERS; i++) {
        if (pids[i] < 0)
            continue;
        int status = 0;
        if (waitpid(pids[i], &status, 0) != pids[i] ||
            !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
            all_ok = 0;
        }
    }
    return all_ok;
}

static int test_real_default_term(void)
{
    int64_t pid = fork();
    if (pid < 0) {
        printf("itimer-probe: real_default fork FAIL\n");
        return 0;
    }
    if (pid == 0) {
        signal(SIGALRM, SIG_DFL);
        struct itimerval it = {
            .it_interval = { 0, 0 },
            .it_value = { 0, 40000 },
        };
        if (setitimer(ITIMER_REAL, &it, NULL) != 0)
            _exit(2);
        struct timespec req = { .tv_sec = 2, .tv_nsec = 0 };
        nanosleep(&req, NULL);
        _exit(3);
    }

    int status = 0;
    if (waitpid(pid, &status, 0) == pid &&
        WIFSIGNALED(status) && WTERMSIG(status) == SIGALRM) {
        printf("itimer-probe: real_default pid=%ld sig=%d PASS\n",
               (long)pid, WTERMSIG(status));
        return 1;
    }
    printf("itimer-probe: real_default pid=%ld status=0x%x FAIL\n",
           (long)pid, status);
    return 0;
}

static int test_cpu_timer(int which, int sig, const char *name)
{
    int64_t pid = fork();
    if (pid < 0) {
        printf("itimer-probe: %s fork FAIL\n", name);
        return 0;
    }
    if (pid == 0) {
        g_sig = 0;
        g_count = 0;
        struct sigaction sa = {0};
        sa.sa_handler = on_sig;
        sa.sa_flags = 0;
        if (sigaction(sig, &sa, NULL) != 0)
            _exit(2);

        struct itimerval it = {
            .it_interval = { 0, 0 },
            .it_value = { 0, 30000 },
        };
        if (setitimer(which, &it, NULL) != 0)
            _exit(3);

        struct itimerval init_rem = {0};
        getitimer(which, &init_rem);

        int64_t start = mono_ms();
        while (g_count == 0 && (mono_ms() - start) < 2000) {
            for (volatile int k = 0; k < 50000; k++) {
                /* user-space spin to accumulate user CPU time */
            }
        }
        int64_t elapsed = mono_ms() - start;

        struct itimerval rem = {0};
        getitimer(which, &rem);
        struct itimerval zero = { { 0, 0 }, { 0, 0 } };
        setitimer(which, &zero, NULL);

        if (g_count == 1 && g_sig == sig) {
            printf("itimer-probe: %s pid=%ld sig=%d count=%d PASS\n",
                   name, (long)getpid(), g_sig, g_count);
            fflush(stdout);
            _exit(0);
        }
        printf("itimer-probe: %s pid=%ld sig=%d count=%d elapsed=%lld init=%lld.%06lld rem=%lld.%06lld FAIL\n",
               name, (long)getpid(), g_sig, g_count, (long long)elapsed,
               (long long)init_rem.it_value.tv_sec, (long long)init_rem.it_value.tv_usec,
               (long long)rem.it_value.tv_sec, (long long)rem.it_value.tv_usec);
        fflush(stdout);
        _exit(1);
    }

    int status = 0;
    return waitpid(pid, &status, 0) == pid &&
           WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static int test_getitimer_readback(void)
{
    struct itimerval it = {
        .it_interval = { 0, 0 },
        .it_value = { 1, 500000 },
    };
    struct itimerval cur = {0};
    if (setitimer(ITIMER_REAL, &it, NULL) != 0 ||
        getitimer(ITIMER_REAL, &cur) != 0) {
        printf("itimer-probe: getitimer syscall FAIL\n");
        return 0;
    }
    uint64_t rem_us = (uint64_t)cur.it_value.tv_sec * 1000000ULL +
                      (uint64_t)cur.it_value.tv_usec;

    struct itimerval zero = { { 0, 0 }, { 0, 0 } };
    struct itimerval after = {0};
    if (setitimer(ITIMER_REAL, &zero, NULL) != 0 ||
        getitimer(ITIMER_REAL, &after) != 0) {
        printf("itimer-probe: getitimer disarm FAIL\n");
        return 0;
    }
    if (rem_us > 0 && rem_us <= 1500000ULL &&
        after.it_value.tv_sec == 0 && after.it_value.tv_usec == 0) {
        printf("itimer-probe: getitimer PASS\n");
        return 1;
    }
    printf("itimer-probe: getitimer rem_us=%llu FAIL\n",
           (unsigned long long)rem_us);
    return 0;
}

static int test_alarm_old(void)
{
    unsigned int prev1 = alarm(3);
    unsigned int prev2 = alarm(1);
    unsigned int prev3 = alarm(0);
    if (prev1 == 0 && prev2 >= 1 && prev2 <= 3 && prev3 <= 1) {
        printf("itimer-probe: alarm_old prev1=%u prev2=%u prev3=%u PASS\n",
               prev1, prev2, prev3);
        return 1;
    }
    printf("itimer-probe: alarm_old prev1=%u prev2=%u prev3=%u FAIL\n",
           prev1, prev2, prev3);
    return 0;
}

int main(void)
{
    int ok = 1;
    ok &= test_real_handlers();
    ok &= test_real_default_term();
    ok &= test_cpu_timer(ITIMER_VIRTUAL, SIGVTALRM, "virtual");
    ok &= test_cpu_timer(ITIMER_PROF, SIGPROF, "prof");
    ok &= test_getitimer_readback();
    ok &= test_alarm_old();
    printf("itimer-probe: %s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
