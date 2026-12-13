/*
 * user/test_af_unix.c — userspace E2E probe for named AF_UNIX SOCK_STREAM
 * sockets, SO_PEERCRED, poll(POLLHUP), MSG_NOSIGNAL, and listener cleanup.
 *
 * Prints the single success line "test_af_unix: PASS" and exits 0 on success.
 * Any stage failure prints "test_af_unix: FAIL <stage>" and exits non-zero.
 */
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#define SOCK_PATH "/tmp/test_af_unix.sock"

static void fail(const char *stage)
{
    printf("test_af_unix: FAIL %s (errno=%d)\n", stage, errno);
    fflush(stdout);
    _exit(1);
}

static void xwrite(int fd, const void *buf, size_t n, const char *stage)
{
    const char *p = (const char *)buf;
    while (n > 0) {
        ssize_t w = write(fd, p, n);
        if (w <= 0)
            fail(stage);
        p += w;
        n -= (size_t)w;
    }
}

static void xread(int fd, void *buf, size_t n, const char *stage)
{
    char *p = (char *)buf;
    while (n > 0) {
        ssize_t r = read(fd, p, n);
        if (r <= 0)
            fail(stage);
        p += r;
        n -= (size_t)r;
    }
}

static void fill_addr(struct sockaddr_un *sa, const char *path)
{
    memset(sa, 0, sizeof(*sa));
    sa->sun_family = AF_UNIX;
    strncpy(sa->sun_path, path, sizeof(sa->sun_path) - 1);
}

int main(void)
{
    /* Keep SIGPIPE at SIG_DFL so MSG_NOSIGNAL suppression is genuinely tested. */
    signal(SIGPIPE, SIG_DFL);

    (void)unlink(SOCK_PATH);

    int listen_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (listen_fd < 0)
        fail("socket");

    struct sockaddr_un addr;
    fill_addr(&addr, SOCK_PATH);

    if (bind(listen_fd, (const struct sockaddr *)&addr, sizeof(addr)) != 0)
        fail("bind");

    if (listen(listen_fd, 4) != 0)
        fail("listen");

    struct sockaddr_un got_name;
    socklen_t got_len = sizeof(got_name);
    memset(&got_name, 0, sizeof(got_name));
    if (getsockname(listen_fd, (struct sockaddr *)&got_name, &got_len) != 0 ||
        got_name.sun_family != AF_UNIX ||
        strcmp(got_name.sun_path, SOCK_PATH) != 0)
        fail("getsockname-listener");

    pid_t parent_pid = getpid();

    /* ── Phase 1: Client A connects, exchanges data, checks SO_PEERCRED, then SIGKILL ── */
    pid_t pid_a = fork();
    if (pid_a < 0)
        fail("fork-a");

    if (pid_a == 0) {
        close(listen_fd);
        int c = socket(AF_UNIX, SOCK_STREAM, 0);
        if (c < 0)
            fail("client-a-socket");

        if (connect(c, (const struct sockaddr *)&addr, sizeof(addr)) != 0)
            fail("client-a-connect");

        struct sockaddr_un peer;
        socklen_t plen = sizeof(peer);
        memset(&peer, 0, sizeof(peer));
        if (getpeername(c, (struct sockaddr *)&peer, &plen) != 0 ||
            peer.sun_family != AF_UNIX ||
            strcmp(peer.sun_path, SOCK_PATH) != 0)
            fail("client-a-getpeername");

        struct ucred cred;
        socklen_t clen = sizeof(cred);
        memset(&cred, 0, sizeof(cred));
        if (getsockopt(c, SOL_SOCKET, SO_PEERCRED, &cred, &clen) != 0 ||
            cred.pid != parent_pid)
            fail("client-a-peercred");

        xwrite(c, "ping-a", 6, "client-a-write");
        char reply[6];
        xread(c, reply, 6, "client-a-read");
        if (memcmp(reply, "pong-a", 6) != 0)
            fail("client-a-payload");

        /* Block until parent sends SIGKILL. */
        char wait_ch;
        (void)read(c, &wait_ch, 1);
        _exit(0);
    }

    struct pollfd lpfd = { .fd = listen_fd, .events = POLLIN, .revents = 0 };
    if (poll(&lpfd, 1, 5000) != 1 || !(lpfd.revents & POLLIN))
        fail("poll-accept-a");

    int conn_a = accept(listen_fd, NULL, NULL);
    if (conn_a < 0)
        fail("accept-a");

    struct ucred cred_a;
    socklen_t cred_a_len = sizeof(cred_a);
    memset(&cred_a, 0, sizeof(cred_a));
    if (getsockopt(conn_a, SOL_SOCKET, SO_PEERCRED, &cred_a, &cred_a_len) != 0 ||
        cred_a.pid != pid_a)
        fail("server-a-peercred");

    char buf[8];
    xread(conn_a, buf, 6, "server-a-read");
    if (memcmp(buf, "ping-a", 6) != 0)
        fail("server-a-payload");
    xwrite(conn_a, "pong-a", 6, "server-a-write");

    /* Kill Client A and verify POLLHUP + MSG_NOSIGNAL EPIPE without SIGPIPE. */
    if (kill(pid_a, SIGKILL) != 0)
        fail("kill-a");
    int st_a = 0;
    if (waitpid(pid_a, &st_a, 0) != pid_a)
        fail("waitpid-a");

    struct pollfd cpfd = { .fd = conn_a, .events = POLLIN | POLLOUT, .revents = 0 };
    if (poll(&cpfd, 1, 2000) != 1 || !(cpfd.revents & POLLHUP))
        fail("poll-hup-a");

    errno = 0;
    ssize_t dead_w = send(conn_a, "dead", 4, MSG_NOSIGNAL);
    if (dead_w != -1 || errno != EPIPE)
        fail("send-nosignal-epipe");

    close(conn_a);

    /* ── Phase 2: Client B reconnects to the same path ── */
    pid_t pid_b = fork();
    if (pid_b < 0)
        fail("fork-b");

    if (pid_b == 0) {
        close(listen_fd);
        int c = socket(AF_UNIX, SOCK_STREAM, 0);
        if (c < 0)
            fail("client-b-socket");

        if (connect(c, (const struct sockaddr *)&addr, sizeof(addr)) != 0)
            fail("client-b-connect");

        xwrite(c, "ping-b", 6, "client-b-write");
        char reply[6];
        xread(c, reply, 6, "client-b-read");
        if (memcmp(reply, "pong-b", 6) != 0)
            fail("client-b-payload");

        close(c);
        _exit(0);
    }

    lpfd = (struct pollfd){ .fd = listen_fd, .events = POLLIN, .revents = 0 };
    if (poll(&lpfd, 1, 5000) != 1 || !(lpfd.revents & POLLIN))
        fail("poll-accept-b");

    int conn_b = accept(listen_fd, NULL, NULL);
    if (conn_b < 0)
        fail("accept-b");

    struct ucred cred_b;
    socklen_t cred_b_len = sizeof(cred_b);
    memset(&cred_b, 0, sizeof(cred_b));
    if (getsockopt(conn_b, SOL_SOCKET, SO_PEERCRED, &cred_b, &cred_b_len) != 0 ||
        cred_b.pid != pid_b)
        fail("server-b-peercred");

    xread(conn_b, buf, 6, "server-b-read");
    if (memcmp(buf, "ping-b", 6) != 0)
        fail("server-b-payload");
    xwrite(conn_b, "pong-b", 6, "server-b-write");

    close(conn_b);

    int st_b = 0;
    if (waitpid(pid_b, &st_b, 0) != pid_b ||
        !WIFEXITED(st_b) || WEXITSTATUS(st_b) != 0)
        fail("waitpid-b");

    /* ── Phase 3: Closing listener releases path for immediate re-bind ── */
    close(listen_fd);

    int listen_fd2 = socket(AF_UNIX, SOCK_STREAM, 0);
    if (listen_fd2 < 0)
        fail("rebind-socket");
    if (bind(listen_fd2, (const struct sockaddr *)&addr, sizeof(addr)) != 0)
        fail("rebind-bind");
    close(listen_fd2);

    printf("test_af_unix: PASS\n");
    fflush(stdout);
    return 0;
}
