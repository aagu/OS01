// nettest.c — deterministic QEMU network regression test.
#include <sys/socket.h>
#include <sys/select.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <poll.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/time.h>
#include <errno.h>
#include <unistd.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#define HOST_IP "10.0.2.2"
#define UDP_PORT 10001
#define TCP_PORT 10002
#define SHUTDOWN_PORT 10003
#define COORD_PORT 10004
#define ACCEPT_PORT 10005
#define HTTP_PORT 18080
#define STALLED_HTTP_PORT 18081
#define HTTPS_PORT 18443
#define REFUSED_PORT 19999
#define TIMEOUT_TEST_IP "192.0.2.1"
#define TIMEOUT_TEST_PORT 81

#define COORD_REQ_TOKEN "OS01-COORD-REQ\n"
#define COORD_DELAY_TOKEN "OS01-COORD-DELAY\n"
#define COORD_REPLY "OS01-COORD-OK\n"

/* The fixed answer the controlled half-close service sends AFTER it has
 * seen the client's EOF.  Its arrival proves that the client's own
 * shutdown(fd, SHUT_WR) reached the kernel and that the read side of
 * the socket stayed open. */
#define SHUTDOWN_CONFIRMATION "OS01-SHUTDOWN-OK\n"

static int passed;
static int failed;

static void result(const char *name, int ok)
{
    printf("[NET TEST] %s: %s\n", name, ok ? "PASS" : "FAIL");
    if (ok) passed++; else failed++;
}

static int wait_for_dhcp(void)
{
    struct in_addr expected;
    if (!inet_aton("10.0.2.20", &expected))
        return 0;
    for (int i = 0; i < 40; i++) {
        uint32_t current = (uint32_t)syscall(SYS_getifaddr, 0, 0, 0);
        if (current == expected.s_addr)
            return 1;
        if (poll(NULL, 0, 250) < 0)
            return 0;
    }
    return 0;
}

static int wait_readable(int fd)
{
    struct pollfd pfd = { .fd = fd, .events = POLLIN };
    int ready = poll(&pfd, 1, 5000);
    return ready == 1 && (pfd.revents & POLLIN);
}

static int test_udp(void)
{
    static const char message[] = "os01-udp";
    char reply[32];
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return 0;
    struct sockaddr_in peer = {0};
    peer.sin_family = AF_INET;
    peer.sin_port = htons(UDP_PORT);
    if (!inet_aton(HOST_IP, &peer.sin_addr) ||
        sendto(fd, message, sizeof(message), 0,
               (struct sockaddr *)&peer, sizeof(peer)) != (int)sizeof(message) ||
        !wait_readable(fd)) {
        close(fd);
        return 0;
    }
    int n = recvfrom(fd, reply, sizeof(reply), 0, NULL, NULL);
    close(fd);
    return n == (int)sizeof(message) && !memcmp(reply, message, sizeof(message));
}

static int test_dns(void)
{
    struct addrinfo hints = {0};
    struct addrinfo *answer = NULL;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    int rc = getaddrinfo("localhost", "80", &hints, &answer);
    printf("[NET TEST] DNS diagnostic: rc=%d", rc);
    int ok = 0;
    if (rc == 0 && answer && answer->ai_family == AF_INET &&
        answer->ai_addr && answer->ai_addrlen == sizeof(struct sockaddr_in)) {
        const struct sockaddr_in *resolved =
            (const struct sockaddr_in *)answer->ai_addr;
        const unsigned char *octet =
            (const unsigned char *)&resolved->sin_addr.s_addr;
        printf(" address=%u.%u.%u.%u", octet[0], octet[1], octet[2], octet[3]);
        struct in_addr loopback;
        ok = inet_aton("127.0.0.1", &loopback) &&
             resolved->sin_addr.s_addr == loopback.s_addr;
    }
    printf("\n");
    if (answer) freeaddrinfo(answer);
    return ok;
}

static int test_tcp(void)
{
    static const char message[] = "os01-tcp";
    char reply[32];
    size_t sent = 0;
    size_t received = 0;
    int ok = 0;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return 0;
    struct sockaddr_in peer = {0};
    peer.sin_family = AF_INET;
    peer.sin_port = htons(TCP_PORT);
    if (!inet_aton(HOST_IP, &peer.sin_addr) ||
        connect(fd, (struct sockaddr *)&peer, sizeof(peer)) < 0)
        goto out;

    struct pollfd out_ready = { .fd = fd, .events = POLLOUT, .revents = 0 };
    if (poll(&out_ready, 1, 0) != 1 || !(out_ready.revents & POLLOUT))
        goto out;

    struct pollfd both = {
        .fd = fd,
        .events = POLLIN | POLLOUT,
        .revents = 0,
    };
    if (poll(&both, 1, 0) != 1 || !(both.revents & POLLOUT))
        goto out;

    while (sent < sizeof(message)) {
        int n = (int)write(fd, message + sent, sizeof(message) - sent);
        if (n <= 0 || (size_t)n > sizeof(message) - sent)
            goto out;
        sent += (size_t)n;
    }

    fd_set rfds, wfds;
    FD_ZERO(&rfds);
    FD_ZERO(&wfds);
    FD_SET(fd, &rfds);
    FD_SET(fd, &wfds);
    struct timeval tv = {0, 0};
    if (select(fd + 1, &rfds, &wfds, NULL, &tv) != 1 ||
        !FD_ISSET(fd, &wfds))
        goto out;

    while (received < sizeof(message)) {
        if (!wait_readable(fd))
            goto out;
        int n = (int)read(fd, reply + received, sizeof(message) - received);
        if (n <= 0 || (size_t)n > sizeof(message) - received)
            goto out;
        received += (size_t)n;
    }

    ok = !memcmp(reply, message, sizeof(message));
out:
    close(fd);
    return ok;
}

// shutdown(fd, SHUT_WR) half-closes the write side: the controlled
// service on port 10003 reads until it sees the EOF and only then
// answers with a fixed confirmation.  Receiving that answer proves
// both that the half-close reached the kernel and that the read side
// of the socket is still open.
static int test_shutdown(void)
{
    static const char message[] = "os01-shutdown";
    char reply[64];
    size_t received = 0;
    int ok = 0;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return 0;
    struct sockaddr_in peer = {0};
    peer.sin_family = AF_INET;
    peer.sin_port = htons(SHUTDOWN_PORT);
    if (!inet_aton(HOST_IP, &peer.sin_addr) ||
        connect(fd, (struct sockaddr *)&peer, sizeof(peer)) < 0)
        goto out;

    if (write(fd, message, sizeof(message)) != (int)sizeof(message))
        goto out;

    // Half-close the write side.  The service sees the EOF only if the
    // syscall really reached the kernel.
    if (shutdown(fd, SHUT_WR) < 0)
        goto out;

    // The answer must still arrive after our own SHUT_WR: the read
    // side is untouched.  Read until the service closes the connection.
    for (;;) {
        if (!wait_readable(fd))
            goto out;
        int n = (int)read(fd, reply + received, sizeof(reply) - 1 - received);
        if (n < 0)
            goto out;
        if (n == 0)
            break;                 /* the service closed: complete answer */
        received += (size_t)n;
        if (received >= sizeof(reply) - 1)
            goto out;              /* longer than the fixed confirmation */
    }
    reply[received] = '\0';
    ok = !strcmp(reply, SHUTDOWN_CONFIRMATION);
out:
    close(fd);
    return ok;
}

static int test_wget(void)
{
    const char *output = "/home/nettest.out";
    static const char payload[] = "OS01 network test\n";
    const size_t payload_len = sizeof(payload) - 1;
    unlink(output);
    int64_t pid = fork();
    if (pid < 0) return 0;
    if (pid == 0) {
        char url[64];
        snprintf(url, sizeof(url), "http://%s:%d/payload", HOST_IP, HTTP_PORT);
        char *argv[] = { "/bin/wget", "-q", "-O", (char *)output, url, NULL };
        exec("/bin/wget", argv, NULL);
        _exit(127);
    }
    int status = 0;
    if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 0)
        return 0;
    int fd = open(output, O_RDONLY);
    char data[32] = {0};
    int n = fd >= 0 ? (int)read(fd, data, sizeof(data)) : -1;
    if (fd >= 0) close(fd);
    unlink(output);
    return n == (int)payload_len && !memcmp(data, payload, payload_len);
}

// BusyBox built-in TLS over the native AF_UNIX/TCP stack: the wget TLS
// helper is driven by fork/dup2/shutdown(SHUT_WR).  x86_64 only; the
// aarch64 matrix keeps its existing 11-case count.
#if defined(__x86_64__)
static int test_wget_https(void)
{
    const char *output = "/home/nettest_https.out";
    static const char payload[] = "OS01 HTTPS test\n";
    const size_t payload_len = sizeof(payload) - 1;
    unlink(output);
    int64_t pid = fork();
    if (pid < 0) return 0;
    if (pid == 0) {
        char url[64];
        snprintf(url, sizeof(url), "https://%s:%d/payload", HOST_IP, HTTPS_PORT);
        char *argv[] = { "/bin/wget", "-q", "-O", (char *)output, url, NULL };
        exec("/bin/wget", argv, NULL);
        _exit(127);
    }
    int status = 0;
    if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) ||
        WEXITSTATUS(status) != 0)
        return 0;
    int fd = open(output, O_RDONLY);
    char data[32] = {0};
    int n = fd >= 0 ? (int)read(fd, data, sizeof(data)) : -1;
    if (fd >= 0) close(fd);
    unlink(output);
    return n == (int)payload_len && !memcmp(data, payload, payload_len);
}
#endif

// A task holding an open socket exits WITHOUT closing it: its do_exit →
// files_unpin → file_free → netconn_delete must complete (blocking on a
// tcpip_thread round-trip) without hanging or crashing.
static int test_socket_exit(void)
{
    int64_t pid = fork();
    if (pid < 0) return 0;
    if (pid == 0) {
        int fd = socket(AF_INET, SOCK_DGRAM, 0);  // open, deliberately not closed
        if (fd < 0) _exit(127);   // socket must succeed to exercise the path
        _exit(0);   // do_exit frees the open socket → netconn_delete
    }
    int status = 0;
    if (waitpid(pid, &status, 0) != pid)
        return 0;
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static volatile int g_sigalrm_count = 0;

static void on_sigalrm(int sig)
{
    (void)sig;
    g_sigalrm_count++;
}

static void install_sigalrm_handler(void)
{
    struct sigaction sa = {0};
    sa.sa_handler = on_sigalrm;
    sa.sa_flags = 0;
    sigaction(SIGALRM, &sa, NULL);
}

static void arm_real_ms(int ms)
{
    struct itimerval it = {
        .it_interval = { 0, 0 },
        .it_value = { ms / 1000, (ms % 1000) * 1000 },
    };
    setitimer(ITIMER_REAL, &it, NULL);
}

static void disarm_real(void)
{
    struct itimerval zero = { { 0, 0 }, { 0, 0 } };
    setitimer(ITIMER_REAL, &zero, NULL);
}

static int connect_host_tcp(uint16_t port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_in peer = {0};
    peer.sin_family = AF_INET;
    peer.sin_port = htons(port);
    if (!inet_aton(HOST_IP, &peer.sin_addr) ||
        connect(fd, (struct sockaddr *)&peer, sizeof(peer)) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int write_all(int fd, const void *buf, size_t len)
{
    const char *p = (const char *)buf;
    size_t sent = 0;
    while (sent < len) {
        int n = (int)write(fd, p + sent, len - sent);
        if (n <= 0)
            return 0;
        sent += (size_t)n;
    }
    return 1;
}

static int read_coord_reply(int fd)
{
    const size_t expected_len = sizeof(COORD_REPLY) - 1;
    char reply[32] = {0};
    size_t received = 0;
    while (received < expected_len) {
        int n = (int)read(fd, reply + received, expected_len - received);
        if (n <= 0)
            return 0;
        received += (size_t)n;
    }
    return !memcmp(reply, COORD_REPLY, expected_len);
}

static int test_sock_eintr(void)
{
    int fd = connect_host_tcp(COORD_PORT);
    if (fd < 0) return 0;

    char buf[32];
    int ok = 0;
    g_sigalrm_count = 0;
    install_sigalrm_handler();
    arm_real_ms(150);

    errno = 0;
    int n = (int)read(fd, buf, sizeof(buf));
    disarm_real();
    if (n != -1 || errno != EINTR || g_sigalrm_count != 1)
        goto out;

    if (!write_all(fd, COORD_REQ_TOKEN, sizeof(COORD_REQ_TOKEN) - 1))
        goto out;
    if (!read_coord_reply(fd))
        goto out;

    ok = (g_sigalrm_count == 1);
out:
    disarm_real();
    signal(SIGALRM, SIG_DFL);
    close(fd);
    return ok;
}

static int test_sock_accept_eintr(void)
{
    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    if (lfd < 0) return 0;

    int yes = 1;
    (void)setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(ACCEPT_PORT);

    int ok = 0;
    if (bind(lfd, (struct sockaddr *)&addr, sizeof(addr)) < 0 ||
        listen(lfd, 4) < 0)
        goto out;

    g_sigalrm_count = 0;
    install_sigalrm_handler();
    arm_real_ms(150);

    errno = 0;
    int cfd = accept(lfd, NULL, NULL);
    disarm_real();
    if (cfd >= 0 || errno != EINTR || g_sigalrm_count != 1) {
        if (cfd >= 0) close(cfd);
        goto out;
    }

    printf("[NET TEST] accept_ready\n");
    fflush(stdout);

    cfd = accept(lfd, NULL, NULL);
    if (cfd < 0)
        goto out;
    close(cfd);
    ok = (g_sigalrm_count == 1);
out:
    disarm_real();
    signal(SIGALRM, SIG_DFL);
    close(lfd);
    return ok;
}

static int test_sock_masked(void)
{
    int ok = 0;
    int fd = -1;
    sigset_t alrm_mask = 0, term_mask = 0, old_mask = 0;

    /* 1. Blocked default SIGALRM: send SIGALRM while masked (explicitly pending),
     *    read from coord endpoint must succeed; install handler before unmasking. */
    signal(SIGALRM, SIG_DFL);
    sigaddset(&alrm_mask, SIGALRM);
    if (sigprocmask(SIG_BLOCK, &alrm_mask, &old_mask) != 0)
        return 0;
    if (kill(getpid(), SIGALRM) != 0)
        goto restore_mask;

    fd = connect_host_tcp(COORD_PORT);
    if (fd < 0)
        goto restore_mask;
    if (!write_all(fd, COORD_REQ_TOKEN, sizeof(COORD_REQ_TOKEN) - 1) ||
        !read_coord_reply(fd)) {
        printf("[NET TEST] sock_masked: step1 io failed errno=%d\n", errno);
        goto out;
    }
    close(fd);
    fd = -1;

    g_sigalrm_count = 0;
    install_sigalrm_handler();
    if (sigprocmask(SIG_SETMASK, &old_mask, NULL) != 0 || g_sigalrm_count != 1) {
        printf("[NET TEST] sock_masked: step1 unmask failed count=%d\n", g_sigalrm_count);
        goto out;
    }

    /* 2. SIG_IGN: timer fires while read is blocked, must not interrupt read. */
    signal(SIGALRM, SIG_IGN);
    fd = connect_host_tcp(COORD_PORT);
    if (fd < 0) {
        printf("[NET TEST] sock_masked: step2 connect failed\n");
        goto out;
    }
    arm_real_ms(50);
    if (!write_all(fd, COORD_DELAY_TOKEN, sizeof(COORD_DELAY_TOKEN) - 1) ||
        !read_coord_reply(fd)) {
        printf("[NET TEST] sock_masked: step2 io failed errno=%d\n", errno);
        goto out;
    }
    disarm_real();
    close(fd);
    fd = -1;

    /* 3. Only SIGTERM blocked: SIGALRM handler still interrupts blocking read. */
    sigaddset(&term_mask, SIGTERM);
    if (sigprocmask(SIG_BLOCK, &term_mask, &old_mask) != 0) {
        printf("[NET TEST] sock_masked: step3 sigprocmask failed\n");
        goto out;
    }
    g_sigalrm_count = 0;
    install_sigalrm_handler();
    fd = connect_host_tcp(COORD_PORT);
    if (fd < 0) {
        printf("[NET TEST] sock_masked: step3 connect failed\n");
        goto restore_mask;
    }
    arm_real_ms(150);
    char buf[32];
    errno = 0;
    int n = (int)read(fd, buf, sizeof(buf));
    disarm_real();
    if (n != -1 || errno != EINTR || g_sigalrm_count != 1) {
        printf("[NET TEST] sock_masked: step3 read n=%d errno=%d count=%d\n",
               n, errno, g_sigalrm_count);
        goto restore_mask;
    }

    ok = 1;
restore_mask:
    sigprocmask(SIG_SETMASK, &old_mask, NULL);
out:
    disarm_real();
    signal(SIGALRM, SIG_DFL);
    if (fd >= 0) close(fd);
    return ok;
}

static int test_wget_stalled(void)
{
    const char *output = "/home/nettest_stalled.out";
    unlink(output);
    int64_t pid = fork();
    if (pid < 0) return 0;
    if (pid == 0) {
        char url[64];
        snprintf(url, sizeof(url), "http://%s:%d/stalled", HOST_IP, STALLED_HTTP_PORT);
        char *argv[] = { "/bin/wget", "-T", "2", "-O", (char *)output, url, NULL };
        exec("/bin/wget", argv, NULL);
        _exit(127);
    }
    int status = 0;
    int ok = (waitpid(pid, &status, 0) == pid &&
              WIFEXITED(status) &&
              WEXITSTATUS(status) != 0);
    unlink(output);
    return ok;
}

static long elapsed_ms(const struct timeval *start, const struct timeval *end)
{
    return (long)(end->tv_sec - start->tv_sec) * 1000L +
           (long)(end->tv_usec - start->tv_usec) / 1000L;
}

static int test_tcp_nonblock_so_error(void)
{
    /* 1. Success: non-blocking connect to live host TCP echo service */
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    if (fd < 0) return 0;

    struct sockaddr_in peer = {0};
    peer.sin_family = AF_INET;
    peer.sin_port = htons(TCP_PORT);
    if (!inet_aton(HOST_IP, &peer.sin_addr)) {
        close(fd);
        return 0;
    }

    errno = 0;
    int rc = connect(fd, (struct sockaddr *)&peer, sizeof(peer));
    if (rc < 0) {
        if (errno != EINPROGRESS) {
            printf("[NET TEST] nb_connect ok fail: rc=%d errno=%d\n", rc, errno);
            close(fd);
            return 0;
        }
        struct pollfd pfd = { .fd = fd, .events = POLLOUT, .revents = 0 };
        int pr = poll(&pfd, 1, 3000);
        if (pr != 1 || !(pfd.revents & POLLOUT) || (pfd.revents & (POLLERR | POLLHUP))) {
            printf("[NET TEST] nb_connect ok poll: pr=%d revents=0x%x\n", pr, pfd.revents);
            close(fd);
            return 0;
        }
    }
    int so_err = -1;
    socklen_t so_len = sizeof(so_err);
    if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &so_len) != 0 ||
        so_len != sizeof(int) || so_err != 0) {
        printf("[NET TEST] nb_connect ok SO_ERROR: err=%d len=%u errno=%d\n",
               so_err, so_len, errno);
        close(fd);
        return 0;
    }
    close(fd);

    /* 2. Refused: non-blocking connect to closed loopback port */
    fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    if (fd < 0) return 0;

    memset(&peer, 0, sizeof(peer));
    peer.sin_family = AF_INET;
    peer.sin_port = htons(REFUSED_PORT);
    if (!inet_aton("127.0.0.1", &peer.sin_addr)) {
        close(fd);
        return 0;
    }

    errno = 0;
    rc = connect(fd, (struct sockaddr *)&peer, sizeof(peer));
    if (rc == 0) {
        printf("[NET TEST] nb_connect refused unexpectedly connected\n");
        close(fd);
        return 0;
    }
    if (errno == EINPROGRESS) {
        struct pollfd pfd = { .fd = fd, .events = POLLOUT, .revents = 0 };
        int pr = poll(&pfd, 1, 3000);
        if (pr != 1 || !(pfd.revents & (POLLERR | POLLHUP))) {
            printf("[NET TEST] nb_connect refused poll: pr=%d revents=0x%x\n",
                   pr, pfd.revents);
            close(fd);
            return 0;
        }
        so_err = -1;
        so_len = sizeof(so_err);
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &so_len) != 0 ||
            so_len != sizeof(int) || so_err != ECONNREFUSED) {
            printf("[NET TEST] nb_connect refused SO_ERROR: err=%d len=%u errno=%d\n",
                   so_err, so_len, errno);
            close(fd);
            return 0;
        }
        /* Consume-once check */
        so_err = -1;
        so_len = sizeof(so_err);
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &so_len) != 0 ||
            so_err != 0) {
            printf("[NET TEST] nb_connect refused SO_ERROR clear: err=%d errno=%d\n",
                   so_err, errno);
            close(fd);
            return 0;
        }
    } else if (errno != ECONNREFUSED) {
        printf("[NET TEST] nb_connect refused errno=%d\n", errno);
        close(fd);
        return 0;
    }
    close(fd);

    /* 3. Timeout: non-blocking connect to RFC 5737 blackhole waits for poll timeout */
    fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    if (fd < 0) return 0;

    memset(&peer, 0, sizeof(peer));
    peer.sin_family = AF_INET;
    peer.sin_port = htons(TIMEOUT_TEST_PORT);
    if (!inet_aton(TIMEOUT_TEST_IP, &peer.sin_addr)) {
        close(fd);
        return 0;
    }

    struct timeval t0 = {0}, t1 = {0};
    gettimeofday(&t0, NULL);
    errno = 0;
    rc = connect(fd, (struct sockaddr *)&peer, sizeof(peer));
    if (rc != -1 || errno != EINPROGRESS) {
        printf("[NET TEST] nb_connect timeout connect: rc=%d errno=%d\n", rc, errno);
        close(fd);
        return 0;
    }
    struct pollfd pfd = { .fd = fd, .events = POLLOUT, .revents = 0 };
    int pr = poll(&pfd, 1, 500);
    gettimeofday(&t1, NULL);
    long ms = elapsed_ms(&t0, &t1);
    close(fd);
    if (pr != 0 || ms < 350 || ms > 2000) {
        printf("[NET TEST] nb_connect timeout poll: pr=%d elapsed_ms=%ld\n", pr, ms);
        return 0;
    }
    return 1;
}

int main(void)
{
    printf("[NET TEST] starting\n");
    result("DHCP", wait_for_dhcp());
    result("UDP", test_udp());
    result("DNS", test_dns());
    result("TCP", test_tcp());
    result("tcp_nonblock", test_tcp_nonblock_so_error());
    result("shutdown", test_shutdown());
    result("wget", test_wget());
    result("socket_exit", test_socket_exit());
    result("sock_eintr", test_sock_eintr());
    result("sock_accept_eintr", test_sock_accept_eintr());
    result("sock_masked", test_sock_masked());
#if defined(__x86_64__)
    result("wget_https", test_wget_https());
#endif
    result("wget_stalled", test_wget_stalled());
    printf("[NET TEST] RESULT: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
