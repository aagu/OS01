#ifndef OS01_USER_COMMON_CURL_DNS_CHECK_H
#define OS01_USER_COMMON_CURL_DNS_CHECK_H

#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdint.h>
#include <sys/socket.h>

/*
 * Shared CURL-2 getaddrinfo result assertion used by both the guest probe
 * (libc headers) and the host regression test (glibc headers).
 *
 * expected_ip is in network byte order.  A nonzero expected_rc accepts only
 * that exact code with a NULL result; success requires exactly one AF_INET
 * SOCK_STREAM result for port 80 at expected_ip.
 */
static inline int curl_dns_check(int rc, int expected_rc,
                                 const struct addrinfo *res,
                                 uint32_t expected_ip)
{
    if (expected_rc != 0)
        return rc == expected_rc && res == NULL;
    if (rc != 0 || res == NULL)
        return 0;
    if (res->ai_next != NULL)
        return 0;
    if (res->ai_family != AF_INET || res->ai_socktype != SOCK_STREAM)
        return 0;
    if (res->ai_addrlen != sizeof(struct sockaddr_in))
        return 0;
    if (res->ai_addr == NULL)
        return 0;
    const struct sockaddr_in *sin =
        (const struct sockaddr_in *)(const void *)res->ai_addr;
    if (sin->sin_family != AF_INET)
        return 0;
    if (sin->sin_port != htons(80))
        return 0;
    if (sin->sin_addr.s_addr != expected_ip)
        return 0;
    return 1;
}

#endif /* OS01_USER_COMMON_CURL_DNS_CHECK_H */
