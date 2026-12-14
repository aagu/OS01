/*
 * user/test_af_unix.c — userspace E2E probe for named AF_UNIX SOCK_STREAM
 * sockets, SO_PEERCRED, poll(POLLHUP), MSG_NOSIGNAL, and listener cleanup.
 *
 * Prints the single success line "test_af_unix: PASS" and exits 0 on success.
 * Any stage failure prints "test_af_unix: FAIL <stage>" and exits non-zero.
 */
#include <errno.h>
#include <fcntl.h>
#include <sys/mman.h>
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


    /* ── Phase 4: memfd_create + seals + SCM_RIGHTS fd passing ── */
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) != 0)
        fail("scm-socketpair");

    pid_t pid_c = fork();
    if (pid_c < 0)
        fail("fork-c");

    if (pid_c == 0) {
        close(sv[0]);
        int mfd = memfd_create("e2e-shm", MFD_CLOEXEC | MFD_ALLOW_SEALING);
        if (mfd < 0)
            fail("child-memfd-create");
        if (ftruncate(mfd, 4096) != 0)
            fail("child-memfd-ftruncate");
        uint32_t *map = (uint32_t *)mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                                         MAP_SHARED, mfd, 0);
        if (map == MAP_FAILED)
            fail("child-memfd-mmap");
        map[0] = 0x11223344u;
        map[1] = 0x55667788u;
        munmap(map, 4096);

        if (fcntl(mfd, F_ADD_SEALS,
                  F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL) != 0)
            fail("child-memfd-add-seals");
        errno = 0;
        if (ftruncate(mfd, 2048) != -1 || errno != EPERM)
            fail("child-memfd-shrink-sealed");

        char tag[4] = {'m', 'f', 'd', '1'};
        struct iovec iov = { .iov_base = tag, .iov_len = sizeof(tag) };
        union {
            char buf[CMSG_SPACE(sizeof(int))];
            struct cmsghdr align;
        } cbuf;
        memset(&cbuf, 0, sizeof(cbuf));
        struct msghdr msg;
        memset(&msg, 0, sizeof(msg));
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        msg.msg_control = cbuf.buf;
        msg.msg_controllen = sizeof(cbuf.buf);
        struct cmsghdr *cm = CMSG_FIRSTHDR(&msg);
        cm->cmsg_level = SOL_SOCKET;
        cm->cmsg_type = SCM_RIGHTS;
        cm->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(cm), &mfd, sizeof(int));

        if (sendmsg(sv[1], &msg, MSG_NOSIGNAL) != (ssize_t)sizeof(tag))
            fail("child-sendmsg");
        close(mfd);
        close(sv[1]);
        _exit(0);
    }

    close(sv[1]);
    char rtag[4] = {0};
    struct iovec riov = { .iov_base = rtag, .iov_len = sizeof(rtag) };
    union {
        char buf[CMSG_SPACE(sizeof(int))];
        struct cmsghdr align;
    } rcbuf;
    memset(&rcbuf, 0, sizeof(rcbuf));
    struct msghdr rmsg;
    memset(&rmsg, 0, sizeof(rmsg));
    rmsg.msg_iov = &riov;
    rmsg.msg_iovlen = 1;
    rmsg.msg_control = rcbuf.buf;
    rmsg.msg_controllen = sizeof(rcbuf.buf);

    ssize_t rn = recvmsg(sv[0], &rmsg, MSG_CMSG_CLOEXEC);
    if (rn != (ssize_t)sizeof(rtag) || memcmp(rtag, "mfd1", 4) != 0)
        fail("parent-recvmsg");

    int rfd = -1;
    for (struct cmsghdr *cm = CMSG_FIRSTHDR(&rmsg);
         cm != NULL;
         cm = CMSG_NXTHDR(&rmsg, cm)) {
        if (cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS &&
            cm->cmsg_len >= CMSG_LEN(sizeof(int))) {
            memcpy(&rfd, CMSG_DATA(cm), sizeof(int));
        }
    }
    if (rfd < 0)
        fail("parent-no-scm-fd");

    int fd_flags = fcntl(rfd, F_GETFD);
    if (fd_flags < 0 || (fd_flags & FD_CLOEXEC) == 0)
        fail("parent-fd-cloexec");

    int seals = fcntl(rfd, F_GET_SEALS);
    if (seals < 0 ||
        (seals & (F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL)) !=
        (F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL))
        fail("parent-get-seals");

    errno = 0;
    if (ftruncate(rfd, 1024) != -1 || errno != EPERM)
        fail("parent-shrink-sealed");

    const uint32_t *rmap = (const uint32_t *)mmap(NULL, 4096, PROT_READ,
                                                  MAP_SHARED, rfd, 0);
    if (rmap == MAP_FAILED)
        fail("parent-memfd-mmap");
    if (rmap[0] != 0x11223344u || rmap[1] != 0x55667788u)
        fail("parent-memfd-content");
    munmap((void *)rmap, 4096);
    close(rfd);
    close(sv[0]);

    int st_c = 0;
    if (waitpid(pid_c, &st_c, 0) != pid_c ||
        !WIFEXITED(st_c) || WEXITSTATUS(st_c) != 0)
        fail("waitpid-c");

    printf("test_af_unix: PASS\n");
    fflush(stdout);
    return 0;
}
