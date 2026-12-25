#include "systest.h"
#include <sys/uio.h>
#include <sys/resource.h>

// ── Local AF_UNIX socketpair helpers ────────────────────────

#define MSG_UNSUPPORTED_FLAG 0x1  // MSG_OOB (unsupported)

static int net_write_all(int fd, const char *buf, size_t n)
{
    size_t off = 0;
    while (off < n) {
        ssize_t r = write(fd, buf + off, n - off);
        if (r <= 0) return -1;
        off += (size_t)r;
    }
    return 0;
}

static int net_read_exact(int fd, char *buf, size_t n)
{
    size_t off = 0;
    while (off < n) {
        ssize_t r = read(fd, buf + off, n - off);
        if (r <= 0) return -1;
        off += (size_t)r;
    }
    return 0;
}

// Exec probe: the re-execed /bin/systest writes one payload to fd 3 and
// exits, proving fork+dup2+exec hands the pair endpoint over intact.
void unix_socketpair_exec_probe(int argc, char **argv)
{
    if (argc < 1 || !argv || !argv[0] ||
        strcmp(argv[0], "socketpair-exec-probe") != 0)
        return;
    const char payload[] = "probe-through-exec";
    ssize_t n = write(3, payload, sizeof(payload) - 1);
    _exit(n == (ssize_t)(sizeof(payload) - 1) ? 0 : 99);
}

// ── Network syscall boundary checks ─────────────────────────
// socket() accepts AF_UNIX and AF_INET: any other domain is rejected before
// the network-ready check, so the answer does not depend on NIC presence.
void test_socket_domain(void)
{
    errno = 0;
    int bad_fd = socket(99, SOCK_STREAM, 0);
    CHECKF(bad_fd == -1 && errno == EAFNOSUPPORT,
           "socket(unknown domain) rejected with EAFNOSUPPORT",
           "fd=%d errno=%d", "fd=%d errno=%d", bad_fd, errno);
    if (bad_fd >= 0) close(bad_fd);

    errno = 0;
    int unix_fd = socket(AF_UNIX, SOCK_STREAM, 0);
    CHECKF(unix_fd >= 0,
           "socket(AF_UNIX, SOCK_STREAM) succeeds",
           "fd=%d", "fd=%d errno=%d", unix_fd, errno);
    if (unix_fd >= 0) close(unix_fd);

    // This suite boots without a NIC, so a legal AF_INET request reports
    // the stack as down rather than creating a netconn.
    errno = 0;
    int inet_fd = socket(AF_INET, SOCK_DGRAM, 0);
    CHECKF(inet_fd == -1 && errno == ENETDOWN,
           "socket(AF_INET) reports ENETDOWN",
           "fd=%d errno=%d", "fd=%d errno=%d", inet_fd, errno);
    if (inet_fd >= 0) close(inet_fd);
}

void test_unix_socketpair(void)
{
    int sv[2] = { -1, -1 };
    errno = 0;
    int rc = socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
    CHECKF(rc == 0, "socketpair creates a pair", "rc=%d errno=%d", "rc=%d errno=%d", rc, errno);
    if (rc != 0) return;

    // ── Bidirectional byte stream ──────────────────────────
    char out[] = "hello-peer";
    char in[sizeof(out)];
    memset(in, 0, sizeof(in));
    CHECK3(net_write_all(sv[0], out, sizeof(out)) == 0 &&
           net_read_exact(sv[1], in, sizeof(out)) == 0 &&
           memcmp(in, out, sizeof(out)) == 0,
           "stream 0->1", "known payload");
    memset(in, 0, sizeof(in));
    CHECK3(net_write_all(sv[1], out, sizeof(out)) == 0 &&
           net_read_exact(sv[0], in, sizeof(out)) == 0 &&
           memcmp(in, out, sizeof(out)) == 0,
           "stream 1->0", "known payload");

    // ── send/recv with flags 0 ─────────────────────────────
    CHECK3(send(sv[0], "snd", 3, 0) == 3 &&
           recv(sv[1], in, 3, 0) == 3 && memcmp(in, "snd", 3) == 0,
           "send/recv flags 0", "same byte stream");

    // ── readv/writev scatter/gather ────────────────────────
    struct iovec wv[2] = {
        { (void *)"AB", 2 },
        { (void *)"CD", 2 },
    };
    char g1[3] = { 0 }, g2[3] = { 0 };
    struct iovec rv[2] = { { g1, 2 }, { g2, 2 } };
    CHECK3(writev(sv[0], wv, 2) == 4 && readv(sv[1], rv, 2) == 4 &&
           memcmp(g1, "AB", 2) == 0 && memcmp(g2, "CD", 2) == 0,
           "scatter/gather", "writev+readv");

    // ── dup shares fcntl state; the other end is independent ──
    int alias = dup(sv[0]);
    CHECK3(alias >= 0 && fcntl(alias, F_SETFL, O_NONBLOCK) == 0 &&
           (fcntl(sv[0], F_GETFL) & O_NONBLOCK) != 0 &&
           (fcntl(sv[1], F_GETFL) & O_NONBLOCK) == 0,
           "dup shares open file status", "same end only");
    if (alias >= 0) {
        fcntl(alias, F_SETFL, 0);
        close(alias);
    }

    // ── fstat reports a socket ─────────────────────────────
    struct stat st;
    CHECK3(fstat(sv[0], &st) == 0 && S_ISSOCK(st.st_mode),
           "fstat socket type", "S_ISSOCK");

    // ── /proc/self/fd renders socket:[?] ───────────────────
    char path[64];
    char target[64];
    memset(target, 0, sizeof(target));
    snprintf(path, sizeof(path), "/proc/self/fd/%d", sv[0]);
    int proc_fd = open(path, O_RDONLY);
    ssize_t link_len = proc_fd >= 0 ? read(proc_fd, target, sizeof(target) - 1)
                                    : -1;
    if (proc_fd >= 0) close(proc_fd);
    CHECK3(link_len > 0 && strcmp(target, "socket:[?]\n") == 0,
           "/proc/self/fd socket", target);

    // ── Zero-length transfers succeed, including NULL buffers ──
    CHECK3(read(sv[0], NULL, 0) == 0 && write(sv[0], NULL, 0) == 0 &&
           send(sv[1], NULL, 0, 0) == 0 && recv(sv[0], NULL, 0, 0) == 0,
           "zero-length transfer", "NULL buffer is a no-op");

    close(sv[0]);
    close(sv[1]);

    // ── fork + dup2 + exec keeps both aliases alive ────────
    int ex[2] = { -1, -1 };
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, ex) == 0) {
        const char expect[] = "probe-through-exec";
        pid_t pid = fork();
        if (pid == 0) {
            if (ex[0] != 3) {
                dup2(ex[0], 3);
                close(ex[0]);
            }
            close(ex[1]);
            char *av[2] = { (char *)"socketpair-exec-probe", NULL };
            execve("/bin/systest", av, NULL);
            _exit(127);
        }
        close(ex[0]);   // the child's dup'd fd 3 still holds the endpoint
        char got[sizeof(expect)];
        memset(got, 0, sizeof(got));
        int read_rc = (pid > 0) ? net_read_exact(ex[1], got,
                                                 sizeof(expect) - 1) : -1;
        int status = 0;
        if (pid > 0) waitpid(pid, &status, 0);
        CHECK3(pid > 0 && read_rc == 0 &&
               memcmp(got, expect, sizeof(expect) - 1) == 0 &&
               WIFEXITED(status) && WEXITSTATUS(status) == 0,
               "exec probe via dup2", "alias close did not send EOF");
        close(ex[1]);
    } else {
        FAIL("exec probe via dup2: socketpair failed");
    }

    // ── Own SHUT_WR keeps zero-length writes successful ────
    int hw[2] = { -1, -1 };
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, hw) == 0) {
        shutdown(hw[0], SHUT_WR);
        CHECK3(write(hw[0], NULL, 0) == 0,
               "zero-length write after SHUT_WR", "still 0");
        close(hw[0]);
        close(hw[1]);
    } else {
        FAIL("zero-length write after SHUT_WR: socketpair failed");
    }
}

void test_unix_socketpair_errors(void)
{
    int sv[2] = { -1, -1 };

    errno = 0;
    CHECKF(socketpair(AF_INET, SOCK_STREAM, 0, sv) == -1 &&
           errno == EAFNOSUPPORT,
           "socketpair rejects AF_INET", "errno=%d", "errno=%d", errno);

    errno = 0;
    CHECKF(socketpair(AF_UNIX, SOCK_DGRAM, 0, sv) == -1 &&
           errno == ESOCKTNOSUPPORT,
           "socketpair rejects SOCK_DGRAM", "errno=%d", "errno=%d", errno);

    errno = 0;
    CHECKF(socketpair(AF_UNIX, SOCK_STREAM | 0x100000, 0, sv) == -1 &&
           errno == ESOCKTNOSUPPORT,
           "socketpair rejects unknown type flags", "errno=%d", "errno=%d", errno);

    errno = 0;
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) == 0) {
        PASS("socketpair accepts SOCK_CLOEXEC");
        close(sv[0]);
        close(sv[1]);
    } else {
        FAIL("socketpair accepts SOCK_CLOEXEC");
    }

    errno = 0;
    CHECKF(socketpair(AF_UNIX, SOCK_STREAM, 1, sv) == -1 &&
           errno == EPROTONOSUPPORT,
           "socketpair rejects nonzero protocol", "errno=%d", "errno=%d", errno);

    errno = 0;
    CHECKF(socketpair(AF_UNIX, SOCK_STREAM, 0, NULL) == -1 &&
           errno == EFAULT,
           "socketpair rejects NULL output", "errno=%d", "errno=%d", errno);

    // ── errno priority: domain, type, protocol, output ─────
    errno = 0;
    CHECKF(socketpair(AF_INET, SOCK_DGRAM, 1, NULL) == -1 &&
           errno == EAFNOSUPPORT,
           "domain checked first", "errno=%d", "errno=%d", errno);
    errno = 0;
    CHECKF(socketpair(AF_UNIX, SOCK_DGRAM, 1, NULL) == -1 &&
           errno == ESOCKTNOSUPPORT,
           "type checked before protocol", "errno=%d", "errno=%d", errno);
    errno = 0;
    CHECKF(socketpair(AF_UNIX, SOCK_STREAM, 1, NULL) == -1 &&
           errno == EPROTONOSUPPORT,
           "protocol checked before output", "errno=%d", "errno=%d", errno);
    errno = 0;
    CHECKF(socketpair(AF_UNIX, SOCK_STREAM, 0, NULL) == -1 &&
           errno == EFAULT,
           "output checked last", "errno=%d", "errno=%d", errno);

    // ── Cross-page output: only the first int fits ─────────
    void *pages = mmap(NULL, 8192, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (pages != MAP_FAILED && mprotect((char *)pages + 4096, 4096,
                                        PROT_NONE) == 0) {
        int *straddle = (int *)((char *)pages + 4096 - sizeof(int));
        errno = 0;
        CHECKF(socketpair(AF_UNIX, SOCK_STREAM, 0, straddle) == -1 &&
               errno == EFAULT,
               "cross-page output is EFAULT", "errno=%d", "errno=%d", errno);
    } else {
        FAIL("cross-page output is EFAULT: mmap/mprotect failed");
    }
    if (pages != MAP_FAILED) munmap(pages, 8192);

    // ── Message flags and addresses ────────────────────────
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0) {
        errno = 0;
        CHECKF(send(sv[0], "x", 1, MSG_UNSUPPORTED_FLAG) == -1 &&
               errno == EOPNOTSUPP,
               "send rejects unsupported message flags", "errno=%d", "errno=%d", errno);
        errno = 0;
        CHECKF(recv(sv[1], sv, 1, MSG_UNSUPPORTED_FLAG) == -1 &&
               errno == EOPNOTSUPP,
               "recv rejects unsupported message flags", "errno=%d", "errno=%d", errno);

        char mch = 0;
        errno = 0;
        CHECKF(recv(sv[1], &mch, 1, MSG_DONTWAIT) == -1 && errno == EAGAIN,
               "recv(MSG_DONTWAIT) returns EAGAIN on empty", "errno=%d", "errno=%d", errno);
        CHECK3(send(sv[0], "m", 1, MSG_DONTWAIT) == 1 &&
               recv(sv[1], &mch, 1, MSG_DONTWAIT) == 1 && mch == 'm',
               "send/recv(MSG_DONTWAIT) transfers byte", "m");

        struct sockaddr_in dst;
        memset(&dst, 0, sizeof(dst));
        dst.sin_family = AF_INET;
        errno = 0;
        CHECKF(sendto(sv[0], "x", 1, 0, (struct sockaddr *)&dst,
                      sizeof(dst)) == -1 && errno == EISCONN,
               "sendto rejects a destination address", "errno=%d", "errno=%d", errno);

        socklen_t addrlen = sizeof(dst);
        errno = 0;
        CHECKF(recvfrom(sv[1], sv, 1, 0, (struct sockaddr *)&dst,
                        &addrlen) == -1 && errno == EOPNOTSUPP,
               "recvfrom rejects a source address", "errno=%d", "errno=%d", errno);

        errno = 0;
        CHECKF(shutdown(sv[0], 3) == -1 && errno == EINVAL,
               "shutdown rejects invalid how", "errno=%d", "errno=%d", errno);
        close(sv[0]);
        close(sv[1]);
    } else {
        FAIL("message flag cases: socketpair failed");
    }

    // ── One free descriptor slot is not enough ─────────────
    struct rlimit old_lim;
    int maxfd = 2;
    for (int fd = 3; fd < 256; fd++) {
        errno = 0;
        if (fcntl(fd, F_GETFL) != -1) maxfd = fd;
    }
    if (getrlimit(RLIMIT_NOFILE, &old_lim) == 0) {
        struct rlimit narrow = {
            .rlim_cur = (rlim_t)maxfd + 2,   // exactly one free slot
            .rlim_max = old_lim.rlim_max,
        };
        if (setrlimit(RLIMIT_NOFILE, &narrow) == 0) {
            errno = 0;
            CHECKF(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == -1 &&
                   errno == EMFILE,
                   "socketpair needs two slots", "errno=%d", "errno=%d", errno);
            CHECK3(setrlimit(RLIMIT_NOFILE, &old_lim) == 0 &&
                   socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0,
                   "socketpair retries after limit restore", "pair created");
            if (sv[0] >= 0) { close(sv[0]); close(sv[1]); }
        } else {
            FAIL("socketpair needs two slots: setrlimit failed");
        }
    } else {
        FAIL("socketpair needs two slots: getrlimit failed");
    }
}

// Fill the send direction until the kernel reports EAGAIN.
static int fill_send(int fd)
{
    char chunk[512];
    memset(chunk, 'F', sizeof(chunk));
    int total = 0;
    while (total < 64 * 1024) {
        ssize_t r = write(fd, chunk, sizeof(chunk));
        if (r < 0) {
            if (errno == EAGAIN) break;
            return -1;
        }
        total += (int)r;
    }
    return total;
}

void test_unix_socketpair_shutdown(void)
{
    int sv[2] = { -1, -1 };
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) {
        FAIL("shutdown test: socketpair failed");
        return;
    }
    fcntl(sv[0], F_SETFL, O_NONBLOCK);
    fcntl(sv[1], F_SETFL, O_NONBLOCK);

    // ── Non-blocking fill, EAGAIN, and poll masks ──────────
    int filled = fill_send(sv[0]);
    CHECKF(filled > 0, "non-blocking fill", "bytes=%d", "bytes=%d", filled);
    errno = 0;
    CHECKF(write(sv[0], "x", 1) == -1 && errno == EAGAIN,
           "full send direction reports EAGAIN", "errno=%d", "errno=%d", errno);

    struct pollfd pfd = { .fd = sv[0], .events = POLLOUT, .revents = 0 };
    CHECKF(poll(&pfd, 1, 0) == 0 && pfd.revents == 0,
           "poll does not report a full send direction writable", "revents=%d", "revents=%d",
           pfd.revents);

    char drain;
    pfd = (struct pollfd){ .fd = sv[1], .events = POLLIN, .revents = 0 };
    CHECK3(poll(&pfd, 1, 0) == 1 && (pfd.revents & POLLIN) != 0 &&
           read(sv[1], &drain, 1) == 1,
           "poll reports a readable receive direction", "POLLIN");

    pfd = (struct pollfd){ .fd = sv[0], .events = POLLOUT, .revents = 0 };
    CHECK3(poll(&pfd, 1, 0) == 1 && (pfd.revents & POLLOUT) != 0,
           "space after a read reports writable", "POLLOUT");

    // ── Blocking write resumes once the peer reads ─────────
    int ctl[2] = { -1, -1 };
    if (fill_send(sv[0]) > 0 && pipe(ctl) == 0) {
        fcntl(sv[0], F_SETFL, 0);   // blocking write
        pid_t pid = fork();
        if (pid == 0) {
            close(ctl[1]);
            char go;
            read(ctl[0], &go, 1);
            int need = 1024, got = 0;
            char tmp[256];
            while (got < need) {
                ssize_t r = read(sv[1], tmp, (size_t)(need - got) < sizeof(tmp)
                                               ? (size_t)(need - got)
                                               : sizeof(tmp));
                if (r <= 0) break;
                got += (int)r;
            }
            close(ctl[0]);
            _exit(got == need ? 0 : 1);
        }
        close(ctl[0]);
        if (pid > 0) {
            char big[1024];
            memset(big, 'W', sizeof(big));
            write(ctl[1], "g", 1);
            ssize_t wr = write(sv[0], big, sizeof(big));
            int status = 0;
            waitpid(pid, &status, 0);
            CHECKF(wr == (ssize_t)sizeof(big) &&
                   WIFEXITED(status) && WEXITSTATUS(status) == 0,
                   "blocking write resumes after peer read", "wrote=%ld", "wrote=%ld",
                   (long)wr);
        }
        close(ctl[1]);
    } else {
        FAIL("blocking write resumes after peer read: setup failed");
    }
    close(sv[0]);
    close(sv[1]);

    // ── Blocking read resumes once the peer writes ─────────
    int br[2] = { -1, -1 };
    int ctl2[2] = { -1, -1 };
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, br) == 0 && pipe(ctl2) == 0) {
        pid_t pid = fork();
        if (pid == 0) {
            close(ctl2[1]);
            char go;
            read(ctl2[0], &go, 1);
            write(br[1], "R", 1);
            close(ctl2[0]);
            _exit(0);
        }
        close(ctl2[0]);
        close(br[1]);   // the child owns the peer endpoint now
        if (pid > 0) {
            write(ctl2[1], "g", 1);
            char got = 0;
            ssize_t rd = read(br[0], &got, 1);
            int status = 0;
            waitpid(pid, &status, 0);
            CHECK3(rd == 1 && got == 'R', "blocking read resumes after peer write",
                   "one byte");
        }
        close(ctl2[1]);
    } else {
        FAIL("blocking read resumes after peer write: setup failed");
    }
    close(br[0]);

    // ── Half-close, EOF, EPIPE and idempotent shutdown ─────
    int h[2] = { -1, -1 };
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, h) != 0) {
        FAIL("half-close: socketpair failed");
        return;
    }
    char buf[8];
    CHECK3(write(h[0], "abc", 3) == 3 && shutdown(h[0], SHUT_WR) == 0 &&
           net_read_exact(h[1], buf, 3) == 0 && memcmp(buf, "abc", 3) == 0 &&
           read(h[1], buf, 1) == 0,
           "SHUT_WR delivers queued bytes then EOF", "abc then 0");
    CHECK3(write(h[1], "XYZ", 3) == 3 &&
           net_read_exact(h[0], buf, 3) == 0 && memcmp(buf, "XYZ", 3) == 0,
           "reverse stream survives SHUT_WR", "XYZ");
    void (*old_sigpipe)(int) = signal(SIGPIPE, SIG_IGN);
    errno = 0;
    CHECKF(write(h[0], "x", 1) == -1 && errno == EPIPE,
           "write after SHUT_WR is EPIPE", "errno=%d", "errno=%d", errno);
    pfd = (struct pollfd){ .fd = h[0], .events = POLLOUT, .revents = 0 };
    CHECK3(poll(&pfd, 1, 0) == 1 && (pfd.revents & POLLOUT) != 0,
           "shut send direction polls writable", "POLLOUT");

    CHECK3(shutdown(h[1], SHUT_RD) == 0 && read(h[1], buf, 1) == 0,
           "SHUT_RD makes local reads EOF", "EOF");
    errno = 0;
    CHECKF(write(h[0], "y", 1) == -1 && errno == EPIPE,
           "peer SHUT_RD makes writes EPIPE", "errno=%d", "errno=%d", errno);
    signal(SIGPIPE, old_sigpipe);
    pfd = (struct pollfd){ .fd = h[0], .events = POLLOUT, .revents = 0 };
    CHECK3(poll(&pfd, 1, 0) == 1 && (pfd.revents & POLLERR) != 0,
           "peer SHUT_RD reports POLLERR", "POLLERR");

    CHECK3(shutdown(h[0], SHUT_RDWR) == 0 &&
           shutdown(h[0], SHUT_RDWR) == 0 &&
           shutdown(h[1], SHUT_RDWR) == 0 &&
           shutdown(h[1], SHUT_RDWR) == 0,
           "SHUT_RDWR is idempotent", "repeated");
    close(h[0]);
    close(h[1]);

    // ── SIGPIPE default termination vs MSG_NOSIGNAL ────────
    {
        pid_t pid = fork();
        if (pid == 0) {
            int sp1[2] = { -1, -1 };
            signal(SIGPIPE, SIG_DFL);
            if (socketpair(AF_UNIX, SOCK_STREAM, 0, sp1) != 0)
                _exit(2);
            close(sp1[1]);
            (void)write(sp1[0], "z", 1);
            _exit(0);
        }
        int st = 0;
        if (pid > 0) waitpid(pid, &st, 0);
        CHECKF(pid > 0 && WIFSIGNALED(st) && WTERMSIG(st) == SIGPIPE,
               "write to closed peer delivers SIGPIPE",
               "sig=%d", "st=0x%x", WTERMSIG(st), st);
    }

    {
        pid_t pid = fork();
        if (pid == 0) {
            int sp2[2] = { -1, -1 };
            signal(SIGPIPE, SIG_DFL);
            if (socketpair(AF_UNIX, SOCK_STREAM, 0, sp2) != 0)
                _exit(2);
            close(sp2[1]);
            errno = 0;
            ssize_t r = send(sp2[0], "z", 1, MSG_NOSIGNAL);
            _exit((r == -1 && errno == EPIPE) ? 0 : 1);
        }
        int st = 0;
        if (pid > 0) waitpid(pid, &st, 0);
        CHECKF(pid > 0 && WIFEXITED(st) && WEXITSTATUS(st) == 0,
               "send(MSG_NOSIGNAL) returns EPIPE without SIGPIPE",
               "rc=%d", "st=0x%x", WEXITSTATUS(st), st);
    }

    // ── events=0 poll wakes on peer close ──────────────────
    int ev[2] = { -1, -1 };
    int ctl3[2] = { -1, -1 };
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, ev) == 0 && pipe(ctl3) == 0) {
        pid_t pid = fork();
        if (pid == 0) {
            close(ctl3[1]);
            char go;
            read(ctl3[0], &go, 1);
            close(ev[1]);
            close(ctl3[0]);
            _exit(0);
        }
        close(ctl3[0]);
        close(ev[1]);
        if (pid > 0) {
            write(ctl3[1], "g", 1);
            pfd = (struct pollfd){ .fd = ev[0], .events = 0, .revents = 0 };
            int pr = poll(&pfd, 1, 2000);
            int status = 0;
            waitpid(pid, &status, 0);
            CHECKF(pr == 1 &&
                   (pfd.revents & POLLHUP) != 0 &&
                   (pfd.revents & POLLERR) != 0,
                   "events=0 poll wakes on peer close", "rc=%d revents=%d", "rc=%d revents=%d",
                   pr, pfd.revents);
        }
        close(ctl3[1]);
    } else {
        FAIL("events=0 poll wakes on peer close: setup failed");
    }
    close(ev[0]);

    // ── Own SHUT_WR makes write-only select return at once ─
    int w[2] = { -1, -1 };
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, w) == 0) {
        shutdown(w[0], SHUT_WR);
        fd_set wr;
        FD_ZERO(&wr);
        FD_SET(w[0], &wr);
        struct timeval tv = { 0, 0 };
        CHECK3(select(w[0] + 1, NULL, &wr, NULL, &tv) == 1,
               "write-only select after own SHUT_WR", "immediate");
        close(w[0]);
        close(w[1]);
    } else {
        FAIL("write-only select after own SHUT_WR: socketpair failed");
    }

    // ── Peer SHUT_WR alone does not end a full write wait ──
    int f2[2] = { -1, -1 };
    int ctl4[2] = { -1, -1 };
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, f2) == 0 && pipe(ctl4) == 0) {
        fcntl(f2[0], F_SETFL, O_NONBLOCK);
        int full = fill_send(f2[0]);
        fcntl(f2[0], F_SETFL, 0);
        pid_t pid = fork();
        if (pid == 0) {
            close(ctl4[1]);
            char go;
            read(ctl4[0], &go, 1);
            shutdown(f2[1], SHUT_WR);
            struct timespec ts = { 0, 100000000 };  // let the parent observe
            nanosleep(&ts, NULL);
            char tmp[512];
            read(f2[1], tmp, sizeof(tmp));
            close(ctl4[0]);
            _exit(0);
        }
        close(ctl4[0]);
        close(f2[1]);
        if (pid > 0 && full > 0) {
            write(ctl4[1], "g", 1);
            fd_set wr;
            struct timeval tv = { 0, 0 };
            FD_ZERO(&wr);
            FD_SET(f2[0], &wr);
            int early = select(f2[0] + 1, NULL, &wr, NULL, &tv);
            int ready = 0;
            for (int i = 0; i < 40 && ready == 0; i++) {
                FD_ZERO(&wr);
                FD_SET(f2[0], &wr);
                tv = (struct timeval){ 0, 50000 };
                ready = (int)select(f2[0] + 1, NULL, &wr, NULL, &tv);
            }
            int status = 0;
            waitpid(pid, &status, 0);
            CHECKF(early == 0 && ready == 1,
                   "peer SHUT_WR does not end a full write wait",
                   "early=%d later=%d", "early=%d later=%d", early, ready);
        }
        close(ctl4[1]);
    } else {
        FAIL("peer SHUT_WR does not end a full write wait: setup failed");
    }
    close(f2[0]);

    // ── Invalid how is EINVAL ──────────────────────────────
    int iv[2] = { -1, -1 };
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, iv) == 0) {
        errno = 0;
        CHECKF(shutdown(iv[0], 9) == -1 && errno == EINVAL,
               "invalid shutdown how", "errno=%d", "errno=%d", errno);
        close(iv[0]);
        close(iv[1]);
    } else {
        FAIL("invalid shutdown how: socketpair failed");
    }
}

// Use the six-argument entry directly so sendto's destination and
// addrlen arrive in arguments five and six at the common dispatcher.
void test_sendto_user_boundaries(void)
{
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        // No UDP stack in this boot (the systest QEMU runs without a
        // NIC, so the kernel has no netdev to bring up).  The EFAULT
        // boundary checks below only need a socket fd, not a working
        // network — skip rather than fail; the case is required=0.
        skip_case("no_udp_socket");
        return;
    }

    char payload = 'x';
    int64_t bad_pointer = syscall6(SYS_sendto, (uint64_t)fd,
                                   (uint64_t)&payload, sizeof(payload), 0,
                                   1, sizeof(struct sockaddr_in));
    CHECKF(bad_pointer == -EFAULT, "sendto invalid sockaddr pointer",
           "%lld", "%lld", (long long)bad_pointer);

    struct sockaddr_in destination = { 0 };
    destination.sin_family = AF_INET;
    int64_t short_length = syscall6(SYS_sendto, (uint64_t)fd,
                                    (uint64_t)&payload, sizeof(payload), 0,
                                    (uint64_t)&destination,
                                    sizeof(destination) - 1);
    CHECKF(short_length == -EFAULT, "sendto short sockaddr length",
           "%lld", "%lld", (long long)short_length);

    close(fd);
}

/* Declarative .systest_cases registrations (auto-discovered at link time). */
SYSTEST_CASE_EX(net, socket_domain, "socket domain validation", test_socket_domain, 1, 0);
SYSTEST_CASE_EX(net, unix_socketpair, "unix stream socketpair", test_unix_socketpair, 1, 0);
SYSTEST_CASE_EX(net, unix_socketpair_errors, "unix socketpair errors", test_unix_socketpair_errors, 1, 0);
SYSTEST_CASE_EX(net, unix_socketpair_shutdown, "unix socketpair shutdown", test_unix_socketpair_shutdown, 1, 0);
SYSTEST_CASE_EX(net, sendto_user_boundaries, "sendto user boundaries", test_sendto_user_boundaries, 0, 0);
