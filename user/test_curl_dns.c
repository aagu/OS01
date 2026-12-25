// test_curl_dns.c — CURL-2 synchronous IPv4 getaddrinfo probe (testd only).
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <unistd.h>

#include "curl_dns_check.h"

#define SILENT_MIN_MS 4500LL
#define SILENT_MAX_MS 7000LL

static int failures;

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

static int elapsed_ms(const struct timespec *start, const struct timespec *end,
                      long long *out)
{
    if (end->tv_sec < start->tv_sec ||
        (end->tv_sec == start->tv_sec && end->tv_nsec < start->tv_nsec))
        return -1;
    int64_t sec = (int64_t)end->tv_sec - (int64_t)start->tv_sec;
    int64_t nsec = (int64_t)end->tv_nsec - (int64_t)start->tv_nsec;
    int64_t total_ns = sec * 1000000000LL + nsec;
    if (total_ns < 0)
        return -1;
    *out = (long long)(total_ns / 1000000LL);
    return 0;
}

static void emit_case(const char *name, int rc, long long ms, const char *addr,
                      int port, int ok)
{
    if (!ok)
        failures++;
    printf("%s %d %lld %s %d %s\n", name, rc, ms, addr, port,
           ok ? "PASS" : "FAIL");
}

static void extract_endpoint(const struct addrinfo *res, char *buf, size_t buflen,
                             const char **addr_out, int *port_out)
{
    *addr_out = "-";
    *port_out = 0;
    if (res == NULL || res->ai_next != NULL || res->ai_addr == NULL ||
        res->ai_family != AF_INET ||
        res->ai_addrlen != sizeof(struct sockaddr_in))
        return;
    const struct sockaddr_in *sin =
        (const struct sockaddr_in *)(const void *)res->ai_addr;
    if (sin->sin_family != AF_INET)
        return;
    const unsigned char *octet =
        (const unsigned char *)&sin->sin_addr.s_addr;
    snprintf(buf, buflen, "%u.%u.%u.%u", octet[0], octet[1], octet[2],
             octet[3]);
    *addr_out = buf;
    *port_out = (int)ntohs(sin->sin_port);
}

static int run_case(const char *name, const char *node, int expected_rc,
                    const char *expected_ip_text)
{
    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;

    struct in_addr expected_addr;
    memset(&expected_addr, 0, sizeof(expected_addr));
    if (expected_ip_text != NULL &&
        !inet_aton(expected_ip_text, &expected_addr)) {
        emit_case(name, 0, 0, "-", 0, 0);
        return 0;
    }

    struct addrinfo *res = NULL;
    struct timespec start, end;
    if (clock_gettime(CLOCK_MONOTONIC, &start) != 0) {
        emit_case(name, 0, 0, "-", 0, 0);
        return 0;
    }
    int rc = getaddrinfo(node, "80", &hints, &res);
    if (clock_gettime(CLOCK_MONOTONIC, &end) != 0) {
        if (res != NULL)
            freeaddrinfo(res);
        emit_case(name, rc, 0, "-", 0, 0);
        return 0;
    }

    long long ms = 0;
    if (elapsed_ms(&start, &end, &ms) != 0) {
        if (res != NULL)
            freeaddrinfo(res);
        emit_case(name, rc, 0, "-", 0, 0);
        return 0;
    }

    int ok = curl_dns_check(rc, expected_rc, res, expected_addr.s_addr);
    if (ok && strcmp(name, "silent") == 0 &&
        (ms < SILENT_MIN_MS || ms > SILENT_MAX_MS))
        ok = 0;

    char addrbuf[64];
    const char *addr_text = "-";
    int port = 0;
    extract_endpoint(res, addrbuf, sizeof(addrbuf), &addr_text, &port);
    emit_case(name, rc, ms, addr_text, port, ok);

    if (res != NULL)
        freeaddrinfo(res);
    return ok;
}

int main(void)
{
    if (!wait_for_dhcp()) {
        printf("dhcp 10.0.2.20 FAIL\n");
        return 1;
    }
    printf("dhcp 10.0.2.20 PASS\n");

    run_case("literal", "192.0.2.10", 0, "192.0.2.10");
    run_case("a", "web.os01.test", 0, "10.0.2.2");
    run_case("missing", "missing.os01.test", EAI_NONAME, NULL);
    run_case("silent", "silent.os01.test", EAI_AGAIN, NULL);

    return failures ? 1 : 0;
}
