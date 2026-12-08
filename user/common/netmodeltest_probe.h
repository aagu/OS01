/* user/common/netmodeltest_probe.h — shared UDP echo exchange for the
 * driver-model in-guest probe.
 *
 * The driver-model matrix runs multi-NIC cases where one datagram goes
 * to each NIC's own slirp network (NIC 0 -> 10.0.2.2:10001, NIC 1 ->
 * 10.0.3.1:10002).  The guest cannot observe per-NIC DHCP readiness:
 * SYS_getifaddr is a no-arg syscall that returns the DEFAULT
 * interface's IPv4 only (kernel/net/socket.c do_getifaddr ->
 * net_default_ipv4), so the probe cannot learn when the second card
 * has its lease.  A datagram sent before that lease exists leaves
 * through the default NIC, slirp's net0 has no route to the second
 * network, and the echo never comes back — the probe then reports a
 * card mismatch that has nothing to do with the card.
 *
 * The exchange therefore retries: it re-sends until the echoed bytes
 * match the nonce or the deadline expires.  lwIP's ip4_route() keeps no
 * route cache, so a re-send is re-routed and leaves through the card
 * that owns the destination once that card holds its lease.  This is
 * the same "wait for the observable condition, not for a proxy" shape
 * the poll-busy probe already uses.
 *
 * This is a header-only helper so the guest program and the host
 * regression test compile the SAME production logic (it is NOT a
 * standalone program).  It uses nothing beyond POSIX sockets, poll and
 * clock_gettime, so it builds against both the OS01 libc and glibc. */
#ifndef _NETMODELTEST_PROBE_H
#define _NETMODELTEST_PROBE_H

#include <poll.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>

/* How long one exchange may keep re-sending before it gives up.  The
 * second NIC's lease lands one DHCP SELECT timeout (2s) plus a
 * rediscovery round trip after the first card is leased, so the window
 * has to exceed that with margin. */
#define NETMODELTEST_PROBE_DEADLINE_MS 8000

/* How long one attempt waits for the echo before the exchange
 * re-sends.  Short enough that a re-send follows the lease closely,
 * long enough not to spam the wire. */
#define NETMODELTEST_PROBE_ATTEMPT_MS 250

/* The outcome of one exchange (one target, one nonce). */
typedef enum {
    NETMODELTEST_PROBE_OK      =  0,  /* the echoed bytes matched the nonce */
    NETMODELTEST_PROBE_RETRY   =  1,  /* no usable reply yet — send it again */
    NETMODELTEST_PROBE_TIMEOUT = -1,  /* the deadline expired, no usable reply */
    NETMODELTEST_PROBE_ERROR   = -2,  /* the socket is unusable */
} netmodeltest_probe_result_t;

/* Monotonic milliseconds — the same clock the guest's other probes
 * use for their deadlines. */
static inline long netmodeltest_probe_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000L + (long)(ts.tv_nsec / 1000000L);
}

/* Send `nonce` to `peer` once and wait up to `wait_ms` for the echo.
 * Returns NETMODELTEST_PROBE_OK when the echoed bytes match, and
 * NETMODELTEST_PROBE_RETRY when the attempt produced no usable reply
 * (nothing arrived, or the bytes did not match).  A failed send is
 * reported as NETMODELTEST_PROBE_ERROR — the socket itself is gone. */
static inline netmodeltest_probe_result_t
netmodeltest_probe_attempt(int fd, const struct sockaddr *peer,
                            socklen_t peer_len, const unsigned char *nonce,
                            size_t nonce_len, int wait_ms)
{
    ssize_t sent = sendto(fd, nonce, nonce_len, 0, peer, peer_len);
    if (sent != (ssize_t)nonce_len)
        return NETMODELTEST_PROBE_ERROR;

    struct pollfd pfd = { .fd = fd, .events = POLLIN };
    int ready = poll(&pfd, 1, wait_ms);
    if (ready <= 0)
        return NETMODELTEST_PROBE_RETRY;

    unsigned char reply[64];
    ssize_t got = recvfrom(fd, reply, sizeof(reply), 0, NULL, NULL);
    if (got != (ssize_t)nonce_len || memcmp(reply, nonce, nonce_len) != 0)
        return NETMODELTEST_PROBE_RETRY;

    return NETMODELTEST_PROBE_OK;
}

/* Exchange one nonce with one peer until the echo matches or the
 * deadline expires.  `deadline_ms` is an absolute monotonic timestamp
 * (see netmodeltest_probe_now_ms).  `attempts_out`, when not NULL,
 * receives the number of datagrams that were sent. */
static inline netmodeltest_probe_result_t
netmodeltest_probe_exchange(int fd, const struct sockaddr *peer,
                             socklen_t peer_len, const unsigned char *nonce,
                             size_t nonce_len, long deadline_ms,
                             int *attempts_out)
{
    int attempts = 0;

    for (;;) {
        long remain = deadline_ms - netmodeltest_probe_now_ms();
        if (remain <= 0) {
            if (attempts_out)
                *attempts_out = attempts;
            return NETMODELTEST_PROBE_TIMEOUT;
        }

        int wait_ms = NETMODELTEST_PROBE_ATTEMPT_MS;
        if (remain < wait_ms)
            wait_ms = (int)remain;

        netmodeltest_probe_result_t r =
            netmodeltest_probe_attempt(fd, peer, peer_len, nonce, nonce_len,
                                       wait_ms);
        if (r == NETMODELTEST_PROBE_OK) {
            if (attempts_out)
                *attempts_out = attempts + 1;
            return NETMODELTEST_PROBE_OK;
        }
        if (r == NETMODELTEST_PROBE_ERROR) {
            if (attempts_out)
                *attempts_out = attempts + 1;
            return NETMODELTEST_PROBE_ERROR;
        }

        /* RETRY: the datagram was lost (or the route was not ready
         * yet) — send it again. */
        attempts++;
    }
}

#endif /* _NETMODELTEST_PROBE_H */
