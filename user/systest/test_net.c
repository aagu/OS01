#include "systest.h"


// ── Network syscall boundary checks ─────────────────────────
// socket() accepts only AF_INET: any other domain is rejected before the
// network-ready check, so the answer does not depend on NIC presence.
void test_socket_domain(void)
{
    errno = 0;
    int unix_fd = socket(AF_UNIX, SOCK_STREAM, 0);
    CHECKF(unix_fd == -1 && errno == EAFNOSUPPORT,
           "socket(AF_UNIX) rejected with EAFNOSUPPORT",
           "fd=%d errno=%d", "fd=%d errno=%d", unix_fd, errno);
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

