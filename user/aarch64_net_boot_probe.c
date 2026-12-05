/* user/aarch64_net_boot_probe.c — aarch64 product acceptance probe for the
 * MMIO network boot and the socket fd ABI.
 *
 *   aarch64_net_boot_probe on PORT   NIC present: DHCP lease + TCP round trip
 *   aarch64_net_boot_probe off       no NIC: socket() must answer ENETDOWN
 *
 * Every failed step prints the step name and errno; the mode PASS line is
 * printed only after every assertion of that mode succeeded.  The runner
 * additionally requires the host-side TCP record, so a probe that talks to
 * itself can never produce an accepted run.
 */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define REQUEST_LINE     "OS01-A64-REQUEST\n"
#define REPLY_LINE       "OS01-A64-REPLY\n"
#define LEASE_TIMEOUT_MS 20000
#define IO_DEADLINE_MS   5000
#define LEASE_POLL_MS    50
#define READ_CHUNK       3

static void fail(const char *step, int err)
{
    printf("aarch64-net-boot: FAIL step=%s errno=%d\n", step, err);
}

static int64_t mono_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return -1;
    return (int64_t)ts.tv_sec * 1000 + (int64_t)ts.tv_nsec / 1000000;
}

/* Bounded wait on one fd; the caller owns the shared absolute deadline. */
static int wait_fd(int fd, short events, int64_t deadline_ms, int *err)
{
    for (;;) {
        int64_t now = mono_ms();
        if (now < 0) {
            *err = errno;
            return -1;
        }
        int remaining = (int)(deadline_ms - now);
        if (remaining <= 0) {
            *err = ETIMEDOUT;
            return -1;
        }
        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = events;
        pfd.revents = 0;
        int rc = poll(&pfd, 1, remaining);
        if (rc < 0) {
            *err = errno;
            return -1;
        }
        if (rc == 0) {
            *err = ETIMEDOUT;
            return -1;
        }
        if (pfd.revents & POLLNVAL) {
            *err = EBADF;
            return -1;
        }
        if (pfd.revents & (events | POLLERR | POLLHUP))
            return 0;
    }
}

static int run_off(void)
{
    /* No NIC: the product kernel still serves the syscall, and a legal
     * socket() request must answer ENETDOWN rather than ENOSYS. */
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd != -1 || errno != ENETDOWN) {
        fail("socket-enetdown", (fd == -1) ? errno : EIO);
        if (fd >= 0)
            close(fd);
        return 1;
    }

    /* The stack is not online, so the raw interface address is 0. */
    int64_t addr = syscall(SYS_getifaddr, 0, 0, 0);
    if (addr != 0) {
        fail("getifaddr-off", EIO);
        return 1;
    }

    printf("aarch64-net-boot: PASS mode=off\n");
    return 0;
}

static int run_on(int port)
{
    struct in_addr lease;
    if (inet_aton("10.0.2.20", &lease) != 1) {
        fail("inet_aton-lease", EINVAL);
        return 1;
    }

    /* 1. Wait for the QEMU DHCP lease through the raw SYS_getifaddr. */
    int64_t lease_deadline = mono_ms() + LEASE_TIMEOUT_MS;
    if (lease_deadline < 0) {
        fail("clock", errno);
        return 1;
    }
    for (;;) {
        int64_t got = syscall(SYS_getifaddr, 0, 0, 0);
        if (got < 0) {
            fail("getifaddr", (int)(-got));
            return 1;
        }
        if ((uint32_t)got == lease.s_addr)
            break;
        if (mono_ms() >= lease_deadline) {
            fail("dhcp-lease", ETIMEDOUT);
            return 1;
        }
        (void)poll(NULL, 0, LEASE_POLL_MS);
    }

    /* 2. Blocking connect to the host-side service behind 10.0.2.2. */
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        fail("socket", errno);
        return 1;
    }

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    if (inet_aton("10.0.2.2", &addr.sin_addr) != 1) {
        fail("inet_aton-host", EINVAL);
        close(fd);
        return 1;
    }
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        fail("connect", errno);
        close(fd);
        return 1;
    }

    /* 3. Switch to non-blocking and read the flag back. */
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) {
        fail("F_GETFL", errno);
        close(fd);
        return 1;
    }
    if (fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        fail("F_SETFL", errno);
        close(fd);
        return 1;
    }
    int readback = fcntl(fd, F_GETFL, 0);
    if (readback < 0 || (readback & O_NONBLOCK) == 0) {
        fail("F_GETFL-readback", (readback < 0) ? errno : EINVAL);
        close(fd);
        return 1;
    }

    /* 4. Nothing is queued yet: an empty read must be EAGAIN and a
     *    zero-timeout POLLIN must report nothing, while POLLOUT is ready. */
    char byte = 0;
    ssize_t empty = read(fd, &byte, 1);
    if (empty != -1 || errno != EAGAIN) {
        fail("empty-read", (empty == -1) ? errno : EIO);
        close(fd);
        return 1;
    }

    struct pollfd idle;
    idle.fd = fd;
    idle.events = POLLIN;
    idle.revents = 0;
    int idle_rc = poll(&idle, 1, 0);
    if (idle_rc != 0 || idle.revents != 0) {
        fail("poll-idle", (idle_rc < 0) ? errno : EIO);
        close(fd);
        return 1;
    }

    struct pollfd ready;
    ready.fd = fd;
    ready.events = POLLOUT;
    ready.revents = 0;
    int ready_rc = poll(&ready, 1, 0);
    if (ready_rc != 1 || (ready.revents & POLLOUT) == 0) {
        fail("poll-writable", (ready_rc < 0) ? errno : EIO);
        close(fd);
        return 1;
    }

    /* 5. Request and reply share ONE absolute deadline; every short I/O
     *    advances by the byte count and every EAGAIN waits on the
     *    remaining time. */
    int64_t io_deadline = mono_ms() + IO_DEADLINE_MS;
    if (io_deadline < 0) {
        fail("clock", errno);
        close(fd);
        return 1;
    }

    const char *request = REQUEST_LINE;
    const size_t request_len = strlen(request);
    size_t sent = 0;
    while (sent < request_len) {
        ssize_t w = write(fd, request + sent, request_len - sent);
        if (w > 0) {
            sent += (size_t)w;
            continue;
        }
        if (w < 0 && errno == EAGAIN) {
            int err = 0;
            if (wait_fd(fd, POLLOUT, io_deadline, &err) != 0) {
                fail("write-wait", err);
                close(fd);
                return 1;
            }
            continue;
        }
        fail("write", (w < 0) ? errno : EIO);
        close(fd);
        return 1;
    }

    /* Reads are capped at READ_CHUNK bytes so a segmented reply is
     * actively exercised; an early EOF is a failure, not a short read. */
    const char *expected = REPLY_LINE;
    const size_t reply_len = strlen(expected);
    char reply[sizeof(REPLY_LINE)];
    size_t have = 0;
    while (have < reply_len) {
        size_t chunk = reply_len - have;
        if (chunk > READ_CHUNK)
            chunk = READ_CHUNK;
        ssize_t r = read(fd, reply + have, chunk);
        if (r > 0) {
            have += (size_t)r;
            continue;
        }
        if (r == 0) {
            fail("read-eof", ECONNRESET);
            close(fd);
            return 1;
        }
        if (errno == EAGAIN) {
            int err = 0;
            if (wait_fd(fd, POLLIN, io_deadline, &err) != 0) {
                fail("read-wait", err);
                close(fd);
                return 1;
            }
            continue;
        }
        fail("read", errno);
        close(fd);
        return 1;
    }
    if (memcmp(reply, expected, reply_len) != 0) {
        fail("reply-mismatch", EIO);
        close(fd);
        return 1;
    }

    /* 6. close() must retire the fd for good: the same positive fd then
     *    answers EBADF and poll() reports POLLNVAL. */
    if (close(fd) != 0) {
        fail("close", errno);
        return 1;
    }

    char after = 0;
    ssize_t after_read = read(fd, &after, 1);
    if (after_read != -1 || errno != EBADF) {
        fail("read-after-close", (after_read == -1) ? errno : EIO);
        return 1;
    }

    struct pollfd stale;
    stale.fd = fd;
    stale.events = POLLIN;
    stale.revents = 0;
    int stale_rc = poll(&stale, 1, 0);
    if (stale_rc != 1 || (stale.revents & POLLNVAL) == 0) {
        fail("poll-after-close", (stale_rc < 0) ? errno : EIO);
        return 1;
    }

    printf("aarch64-net-boot: PASS mode=on\n");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "off") == 0)
        return run_off();

    if (argc >= 3 && strcmp(argv[1], "on") == 0) {
        char *end = NULL;
        long port = strtol(argv[2], &end, 10);
        if (end == argv[2] || *end != 0 || port <= 0 || port > 65535) {
            fail("port", EINVAL);
            return 1;
        }
        return run_on((int)port);
    }

    fail("usage", EINVAL);
    return 1;
}
