/* @os01-test
 * id: test_netmodeltest_probe
 * layer: host
 * subsystem: net
 * timing: strict
 * tier: pr
 * link: netmodeltest-probe
 * scenarios: [net.probe.udp_retry, net.dns.curl_result_shape]
 */
/*
 * hosttests/cases/test_netmodeltest_probe.c — regression test for the
 * driver-model in-guest UDP probe's re-send behaviour.
 *
 * CI run 47959669551 failed the driver-model matrix case `mixed` at
 * SMP=2 with "udp: card1 mismatch".  The guest cannot observe per-NIC
 * DHCP readiness: SYS_getifaddr is a no-arg syscall that reports the
 * DEFAULT interface's IPv4 only (kernel/net/socket.c do_getifaddr ->
 * net_default_ipv4), so the datagram aimed at the second card can
 * leave before that card holds its lease.  It then goes out the default
 * NIC, slirp's net0 has no route to the second network, and the echo
 * is dropped — a card that is perfectly healthy reports a mismatch.
 *
 * The production fix lives in user/common/netmodeltest_probe.h: the
 * exchange re-sends until the echoed bytes match the nonce or the
 * deadline expires.  This test compiles that SAME production header
 * and drives it against a real loopback UDP peer, so it pins exactly
 * the behaviour the fix introduced:
 *
 *   1. a peer that loses the first datagram is still answered by a
 *      later attempt (the lost-datagram case the CI failure hit);
 *   2. a peer that never answers makes the exchange give up at the
 *      deadline instead of hanging;
 *   3. a peer that answers with the wrong bytes is not accepted;
 *   4. an unusable socket is reported as an error, not as a timeout.
 *
 * The peer runs in a thread and drives real UDP sockets, so the test
 * exercises the production retry loop end to end — no syscall is
 * stubbed, and the assertion is on observed behaviour.
 */
#include "test_framework.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "netmodeltest_probe.h"

/* ── Loopback UDP peer ───────────────────────────────────────────── */

typedef enum {
    PEER_ECHO = 0,       /* echo the payload back verbatim */
    PEER_DROP_FIRST = 1, /* swallow the first N datagrams, echo the rest */
    PEER_CORRUPT = 2,    /* echo with one byte flipped */
    PEER_SILENT = 3,     /* receive but never answer */
} peer_mode_t;

typedef struct {
    int fd;
    peer_mode_t mode;
    int drop_count;
    atomic_int received;
    atomic_int stop;
} peer_t;

static void *peer_thread(void *arg)
{
    peer_t *p = (peer_t *)arg;

    while (!atomic_load(&p->stop)) {
        unsigned char buf[128];
        struct sockaddr_storage from;
        socklen_t from_len = sizeof(from);

        ssize_t n = recvfrom(p->fd, buf, sizeof(buf), 0,
                             (struct sockaddr *)&from, &from_len);
        if (n <= 0)
            continue;

        int seen = atomic_fetch_add(&p->received, 1) + 1;

        if (p->mode == PEER_SILENT)
            continue;
        if (p->mode == PEER_DROP_FIRST && seen <= p->drop_count)
            continue;

        unsigned char out[128];
        memcpy(out, buf, (size_t)n);
        if (p->mode == PEER_CORRUPT && n > 0)
            out[0] ^= 0xFF;

        sendto(p->fd, out, (size_t)n, 0, (struct sockaddr *)&from, from_len);
    }
    return NULL;
}

/* Start a peer on 127.0.0.1 and fill `addr` with its address. */
static bool peer_start(peer_t *peer, peer_mode_t mode, int drop_count,
                       struct sockaddr_in *addr)
{
    memset(peer, 0, sizeof(*peer));
    peer->mode = mode;
    peer->drop_count = drop_count;
    atomic_init(&peer->received, 0);
    atomic_init(&peer->stop, 0);

    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0)
        return false;

    struct sockaddr_in bind_addr;
    memset(&bind_addr, 0, sizeof(bind_addr));
    bind_addr.sin_family = AF_INET;
    bind_addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bind_addr.sin_port = 0;
    if (bind(fd, (struct sockaddr *)&bind_addr, sizeof(bind_addr)) != 0) {
        close(fd);
        return false;
    }

    /* A short receive timeout keeps the thread responsive to stop. */
    struct timeval tv = { .tv_sec = 0, .tv_usec = 20000 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    socklen_t len = sizeof(*addr);
    if (getsockname(fd, (struct sockaddr *)addr, &len) != 0) {
        close(fd);
        return false;
    }

    peer->fd = fd;
    pthread_t tid;
    if (pthread_create(&tid, NULL, peer_thread, peer) != 0) {
        close(fd);
        return false;
    }
    return true;
}

static void peer_stop(peer_t *peer)
{
    atomic_store(&peer->stop, 1);
    /* The peer blocks in recvfor at most SO_RCVTIMEO; nudge it so the
     * thread notices the stop flag without a long sleep. */
    shutdown(peer->fd, SHUT_RDWR);
    close(peer->fd);
}

/* ── Cases ───────────────────────────────────────────────────────── */

/* A lost datagram must not be fatal: the exchange re-sends and the
 * echo that comes back on a later attempt is accepted. */
static void test_lost_datagram_is_retried(void)
{
    peer_t peer;
    struct sockaddr_in addr;
    assert_true(peer_start(&peer, PEER_DROP_FIRST, 1, &addr));

    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    assert_true(fd >= 0);

    unsigned char nonce[32];
    for (int i = 0; i < 32; i++)
        nonce[i] = (unsigned char)(i * 7 + 10001);

    long deadline = netmodeltest_probe_now_ms() + 5000;
    int attempts = 0;
    netmodeltest_probe_result_t r =
        netmodeltest_probe_exchange(fd, (struct sockaddr *)&addr,
                                     sizeof(addr), nonce, sizeof(nonce),
                                     deadline, &attempts);

    assert_eq(NETMODELTEST_PROBE_OK, r);
    assert_true(attempts >= 2);
    assert_true(atomic_load(&peer.received) >= 2);

    close(fd);
    peer_stop(&peer);
}

/* A peer that never answers must make the exchange give up at its
 * deadline — bounded, not hanging, and not reporting a card mismatch
 * on a later attempt. */
static void test_silent_peer_times_out(void)
{
    peer_t peer;
    struct sockaddr_in addr;
    assert_true(peer_start(&peer, PEER_SILENT, 0, &addr));

    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    assert_true(fd >= 0);

    unsigned char nonce[32];
    for (int i = 0; i < 32; i++)
        nonce[i] = (unsigned char)(i * 7 + 10002);

    long start = netmodeltest_probe_now_ms();
    long deadline = start + 700;
    int attempts = 0;
    netmodeltest_probe_result_t r =
        netmodeltest_probe_exchange(fd, (struct sockaddr *)&addr,
                                     sizeof(addr), nonce, sizeof(nonce),
                                     deadline, &attempts);
    long elapsed = netmodeltest_probe_now_ms() - start;

    assert_eq(NETMODELTEST_PROBE_TIMEOUT, r);
    assert_true(attempts >= 1);
    assert_true(elapsed >= 600);
    assert_true(elapsed < 5000);

    close(fd);
    peer_stop(&peer);
}

/* Bytes that do not match the nonce are not an answer: the exchange
 * must keep trying and eventually give up, never reporting success. */
static void test_wrong_nonce_is_not_accepted(void)
{
    peer_t peer;
    struct sockaddr_in addr;
    assert_true(peer_start(&peer, PEER_CORRUPT, 0, &addr));

    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    assert_true(fd >= 0);

    unsigned char nonce[32];
    for (int i = 0; i < 32; i++)
        nonce[i] = (unsigned char)(i * 7 + 10003);

    long deadline = netmodeltest_probe_now_ms() + 700;
    int attempts = 0;
    netmodeltest_probe_result_t r =
        netmodeltest_probe_exchange(fd, (struct sockaddr *)&addr,
                                     sizeof(addr), nonce, sizeof(nonce),
                                     deadline, &attempts);

    assert_eq(NETMODELTEST_PROBE_TIMEOUT, r);
    assert_true(attempts >= 1);

    close(fd);
    peer_stop(&peer);
}

/* A socket that cannot send is an error, not a timeout: the exchange
 * must not spin until the deadline on a dead socket. */
static void test_dead_socket_is_an_error(void)
{
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(9);

    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    assert_true(fd >= 0);
    close(fd);

    unsigned char nonce[32];
    for (int i = 0; i < 32; i++)
        nonce[i] = (unsigned char)(i * 7 + 10004);

    long deadline = netmodeltest_probe_now_ms() + 5000;
    int attempts = 0;
    netmodeltest_probe_result_t r =
        netmodeltest_probe_exchange(fd, (struct sockaddr *)&addr,
                                     sizeof(addr), nonce, sizeof(nonce),
                                     deadline, &attempts);

    assert_eq(NETMODELTEST_PROBE_ERROR, r);
}

HOST_CASE(netmodeltest_probe, test_lost_datagram_is_retried, NULL, test_lost_datagram_is_retried, NULL);
HOST_CASE(netmodeltest_probe, test_silent_peer_times_out, NULL, test_silent_peer_times_out, NULL);
HOST_CASE(netmodeltest_probe, test_wrong_nonce_is_not_accepted, NULL, test_wrong_nonce_is_not_accepted, NULL);
HOST_CASE(netmodeltest_probe, test_dead_socket_is_an_error, NULL, test_dead_socket_is_an_error, NULL);

/* ======================================================================
 * Folded from hosttests/cases/test_curl_dns_check.c
 * ====================================================================== */

/*
 * hosttests/cases/test_curl_dns_check.c — shared CURL-2 getaddrinfo result
 * assertion helper (user/common/curl_dns_check.h).
 *
 * The guest probe and this host test compile the same header so the guest
 * cannot accept a malformed addrinfo layout or a non-NULL result on an error
 * path.
 */
#include "test_framework.h"

#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <string.h>

#include "curl_dns_check.h"

static uint32_t make_valid(struct addrinfo *ai, struct addrinfo *next,
                           struct sockaddr_in *sin)
{
    memset(ai, 0, sizeof(*ai));
    memset(sin, 0, sizeof(*sin));
    memset(next, 0, sizeof(*next));
    sin->sin_family = AF_INET;
    sin->sin_port = htons(80);
    assert_eq(1, inet_pton(AF_INET, "10.0.2.2", &sin->sin_addr));
    ai->ai_family = AF_INET;
    ai->ai_socktype = SOCK_STREAM;
    ai->ai_protocol = 0;
    ai->ai_addrlen = sizeof(*sin);
    ai->ai_addr = (struct sockaddr *)sin;
    ai->ai_next = NULL;
    return sin->sin_addr.s_addr;
}

static void test_result_shape(void)
{
    struct addrinfo ai;
    struct addrinfo next;
    struct sockaddr_in sin;

    uint32_t expected_ip = make_valid(&ai, &next, &sin);
    assert_true(curl_dns_check(0, 0, &ai, expected_ip));

    make_valid(&ai, &next, &sin);
    ai.ai_next = &next;
    assert_false(curl_dns_check(0, 0, &ai, expected_ip));

    make_valid(&ai, &next, &sin);
    ai.ai_addrlen = sizeof(sin) - 1;
    assert_false(curl_dns_check(0, 0, &ai, expected_ip));

    make_valid(&ai, &next, &sin);
    ai.ai_family = AF_INET6;
    assert_false(curl_dns_check(0, 0, &ai, expected_ip));

    make_valid(&ai, &next, &sin);
    ai.ai_socktype = SOCK_DGRAM;
    assert_false(curl_dns_check(0, 0, &ai, expected_ip));

    make_valid(&ai, &next, &sin);
    ai.ai_addr = NULL;
    assert_false(curl_dns_check(0, 0, &ai, expected_ip));

    make_valid(&ai, &next, &sin);
    sin.sin_family = AF_INET6;
    assert_false(curl_dns_check(0, 0, &ai, expected_ip));

    make_valid(&ai, &next, &sin);
    sin.sin_addr.s_addr = inet_addr("10.0.2.3");
    assert_false(curl_dns_check(0, 0, &ai, expected_ip));

    make_valid(&ai, &next, &sin);
    assert_false(curl_dns_check(0, 0, &ai, expected_ip ^ 1u));

    make_valid(&ai, &next, &sin);
    sin.sin_port = htons(81);
    assert_false(curl_dns_check(0, 0, &ai, expected_ip));

    make_valid(&ai, &next, &sin);
    assert_false(curl_dns_check(0, 0, NULL, expected_ip));
    assert_false(curl_dns_check(EAI_AGAIN, 0, NULL, 0));
    assert_false(curl_dns_check(0, EAI_NONAME, &ai, expected_ip));

    assert_true(curl_dns_check(EAI_AGAIN, EAI_AGAIN, NULL, 0));
    assert_false(curl_dns_check(EAI_AGAIN, EAI_AGAIN, &ai, expected_ip));
    assert_false(curl_dns_check(EAI_NONAME, EAI_AGAIN, NULL, 0));

    assert_true(curl_dns_check(EAI_NONAME, EAI_NONAME, NULL, 0));
    assert_false(curl_dns_check(EAI_NONAME, EAI_NONAME, &ai, expected_ip));
    assert_false(curl_dns_check(EAI_AGAIN, EAI_NONAME, NULL, 0));
}

HOST_CASE(curl_dns_check, test_result_shape, NULL, test_result_shape, NULL);


HOST_CASE_MAIN(HOSTTEST_SUITE_ID)