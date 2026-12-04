#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

static uint64_t spin_now_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return 0;
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static int spin_wait_byte(int rfd, char expected)
{
    struct pollfd pfd = { .fd = rfd, .events = POLLIN, .revents = 0 };
    int pr = poll(&pfd, 1, 5000);
    if (pr <= 0 || !(pfd.revents & POLLIN))
        return -1;
    char ch = 0;
    if (read(rfd, &ch, 1) != 1 || ch != expected)
        return -1;
    return 0;
}

static int run_exec_replace_mode(int rfd, int wfd)
{
    void *p = mmap((void *)0x44000000UL, 4096, PROT_READ | PROT_WRITE,
                   MAP_FIXED | MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p != (void *)0x44000000UL)
        return 10;
    *(volatile uint32_t *)p = 0x44440001U;

    char ready = 'R';
    if (write(wfd, &ready, 1) != 1)
        return 11;

    if (spin_wait_byte(rfd, 'E') != 0)
        return 12;

    char started = 'S';
    if (write(wfd, &started, 1) != 1)
        return 13;

    uint32_t edits = 0;
    uint64_t deadline = spin_now_ms() + 5000ULL;
    int mapped = 0;
    for (;;) {
        void *ep = mmap((void *)0x45000000UL, 4096, PROT_READ | PROT_WRITE,
                        MAP_FIXED | MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (ep != (void *)0x45000000UL)
            return 14;
        mapped = 1;
        if (munmap((void *)0x45000000UL, 4096) != 0)
            return 15;
        mapped = 0;
        edits++;

        struct pollfd pfd = { .fd = rfd, .events = POLLIN, .revents = 0 };
        int pr = poll(&pfd, 1, 0);
        if (pr > 0 && (pfd.revents & POLLIN)) {
            char cmd = 0;
            if (read(rfd, &cmd, 1) == 1 && cmd == 'Q')
                break;
            return 16;
        }
        if (pr < 0 || spin_now_ms() >= deadline)
            return 17;
    }
    if (mapped)
        (void)munmap((void *)0x45000000UL, 4096);

    if (write(wfd, &edits, sizeof(edits)) != (ssize_t)sizeof(edits))
        return 18;

    if (spin_wait_byte(rfd, 'T') != 0)
        return 19;

    for (int i = 0; i < 128; i++) {
        uintptr_t va = 0x46000000UL + (uintptr_t)i * 0x2000UL;
        void *tp = mmap((void *)va, 4096, PROT_READ | PROT_WRITE,
                        MAP_FIXED | MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (tp != (void *)va)
            return 20;
    }

    char done = 'D';
    if (write(wfd, &done, 1) != 1)
        return 21;

    if (spin_wait_byte(rfd, 'X') != 0)
        return 22;

    return 0;
}

/* Report this process's VmRSS (kB) to wfd, then exit.  Used by the
 * systest exec check: the post-exec image must not inherit the parent's
 * address-space pages. */
static int run_rss_probe(int wfd)
{
    int fd = open("/proc/self/status", O_RDONLY);
    if (fd < 0)
        return 20;
    char buf[1024];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0)
        return 21;
    buf[n] = '\0';

    const char *p = strstr(buf, "VmRSS:\t");
    if (!p)
        return 22;
    p += 7;
    if (*p < '0' || *p > '9')
        return 23;
    uint64_t kb = 0;
    while (*p >= '0' && *p <= '9')
        kb = kb * 10 + (uint64_t)(*p++ - '0');
    if (write(wfd, &kb, sizeof(kb)) != (ssize_t)sizeof(kb))
        return 24;
    return 0;
}

static int run_exec_retire_probe(const char *mode)
{
    int rfd = open("/tmp/os01-exec-retire-ready",
                   O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (rfd < 0)
        return 90;
    (void)write(rfd, "1", 1);
    close(rfd);

    uint64_t deadline = spin_now_ms() + 5000ULL;
    int go = 0;
    while (spin_now_ms() < deadline) {
        int gfd = open("/tmp/os01-exec-retire-go", O_RDONLY);
        if (gfd >= 0) {
            close(gfd);
            go = 1;
            break;
        }
        struct timespec ts = { .tv_sec = 0, .tv_nsec = 1000000L };
        nanosleep(&ts, NULL);
    }
    if (!go)
        return 91;

    if (strcmp(mode, "exec") == 0) {
        char *const argv[] = { (char *)"/bin/x86_fork_probe", NULL };
        exec("/bin/x86_fork_probe", argv, NULL);
        return 92;
    }
    if (strcmp(mode, "exit") == 0)
        return 42;
    return 93;
}

int main(int argc, char **argv)
{
    if (argc == 4 && strcmp(argv[1], "--exec-replace") == 0) {
        int rfd = atoi(argv[2]);
        int wfd = atoi(argv[3]);
        if (rfd < 0 || wfd < 0)
            return 1;
        return run_exec_replace_mode(rfd, wfd);
    }
    if (argc == 3 && strcmp(argv[1], "--exec-retire-probe") == 0)
        return run_exec_retire_probe(argv[2]);
    if (argc == 3 && strcmp(argv[1], "--rss-probe") == 0) {
        int wfd = atoi(argv[2]);
        if (wfd < 0)
            return 1;
        return run_rss_probe(wfd);
    }

    return 42;  // exit immediately — no printf, no syscall except exit
}
