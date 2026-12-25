/* @os01-test
 * id: test_curl_dns_check
 * layer: host
 * subsystem: net
 * timing: strict
 * tier: pr
 * link: curl-dns-check
 * scenarios: [net.dns.curl_result_shape]
 */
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
