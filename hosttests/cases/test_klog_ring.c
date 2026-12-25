/* @os01-test
 * id: test_klog_ring
 * layer: host
 * subsystem: fs
 * timing: strict
 * tier: pr
 * link: klog-ring
 * framework: none
 * scenarios: [log.klog_ring.host]
 */

#include <assert.h>
#include "../include/test_framework.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <log/klog_ring.h>

static void test_empty_ring(void)
{
    klog_ring_reset_for_test();
    struct klog_reader r;
    klog_reader_init(&r);
    char buf[64];
    assert(klog_reader_read(&r, buf, sizeof(buf)) == 0);
    assert(klog_reader_read(&r, buf, 0) == 0);
}

static void test_basic_and_chunked_read(void)
{
    klog_ring_reset_for_test();
    const char *msg = "boot: hello os01 kernel log\nline 2\n";
    klog_ring_append(msg, strlen(msg));

    struct klog_reader r;
    klog_reader_init(&r);

    char out[128];
    size_t total = 0;
    for (;;) {
        int64_t n = klog_reader_read(&r, out + total, 7);
        assert(n >= 0);
        if (n == 0)
            break;
        total += (size_t)n;
        assert(total < sizeof(out));
    }
    out[total] = '\0';
    assert(total == strlen(msg));
    assert(strcmp(out, msg) == 0);
}

static void test_wraparound(void)
{
    klog_ring_reset_for_test();
    char chunk[1024];
    memset(chunk, 'A', sizeof(chunk));

    /* Write 63 KiB of 'A' */
    for (int i = 0; i < 63; i++)
        klog_ring_append(chunk, sizeof(chunk));

    /* Write 2 KiB of 'B' so ring wraps past 64 KiB */
    char chunk_b[1024];
    memset(chunk_b, 'B', sizeof(chunk_b));
    klog_ring_append(chunk_b, sizeof(chunk_b));
    klog_ring_append(chunk_b, sizeof(chunk_b));

    assert(klog_ring_write_seq_for_test() == 65u * 1024u);

    struct klog_reader r;
    klog_reader_init(&r);

    char *out = malloc(KLOG_RING_SIZE);
    assert(out != NULL);
    size_t total = 0;
    for (;;) {
        int64_t n = klog_reader_read(&r, out + total, KLOG_RING_SIZE - total);
        assert(n >= 0);
        if (n == 0)
            break;
        total += (size_t)n;
    }
    assert(total == KLOG_RING_SIZE);
    for (size_t i = 0; i < 62u * 1024u; i++)
        assert(out[i] == 'A');
    for (size_t i = 62u * 1024u; i < KLOG_RING_SIZE; i++)
        assert(out[i] == 'B');
    free(out);
}

static void test_oversized_single_write(void)
{
    klog_ring_reset_for_test();
    size_t big_len = KLOG_RING_SIZE + 1234u;
    char *big = malloc(big_len);
    assert(big != NULL);
    for (size_t i = 0; i < big_len; i++)
        big[i] = (char)('a' + (i % 26u));

    klog_ring_append(big, big_len);
    assert(klog_ring_write_seq_for_test() == (uint64_t)big_len);

    struct klog_reader r;
    klog_reader_init(&r);

    char *out = malloc(KLOG_RING_SIZE);
    assert(out != NULL);
    size_t total = 0;
    for (;;) {
        int64_t n = klog_reader_read(&r, out + total, KLOG_RING_SIZE - total);
        assert(n >= 0);
        if (n == 0)
            break;
        total += (size_t)n;
    }
    assert(total == KLOG_RING_SIZE);
    assert(memcmp(out, big + 1234u, KLOG_RING_SIZE) == 0);
    free(out);
    free(big);
}

static void test_open_snapshot_eof_and_overrun(void)
{
    klog_ring_reset_for_test();
    const char *first = "initial-line\n";
    klog_ring_append(first, strlen(first));

    struct klog_reader r;
    klog_reader_init(&r);

    /* Append more after open: must NOT extend r.end_seq */
    const char *later = "later-line\n";
    klog_ring_append(later, strlen(later));

    char buf[128];
    int64_t n = klog_reader_read(&r, buf, sizeof(buf));
    assert(n == (int64_t)strlen(first));
    buf[n] = '\0';
    assert(strcmp(buf, first) == 0);
    assert(klog_reader_read(&r, buf, sizeof(buf)) == 0);

    /* Overrun test: open reader, then overwrite entire ring before reading */
    klog_ring_reset_for_test();
    char pad[1024];
    memset(pad, 'X', sizeof(pad));
    for (int i = 0; i < 4; i++)
        klog_ring_append(pad, sizeof(pad));

    klog_reader_init(&r);

    memset(pad, 'Y', sizeof(pad));
    for (int i = 0; i < 66; i++)
        klog_ring_append(pad, sizeof(pad));

    n = klog_reader_read(&r, buf, sizeof(buf) - 1u);
    assert(n > 0);
    buf[n] = '\0';
    assert(strstr(buf, "[klog:") != NULL);
    assert(strstr(buf, "bytes dropped]") != NULL);
    /* After overrun past end_seq, subsequent read hits EOF */
    assert(klog_reader_read(&r, buf, sizeof(buf)) == 0);
}

HOST_CASE(klog_ring, test_empty_ring, NULL, test_empty_ring, NULL);
HOST_CASE(klog_ring, test_basic_and_chunked_read, NULL, test_basic_and_chunked_read, NULL);
HOST_CASE(klog_ring, test_wraparound, NULL, test_wraparound, NULL);
HOST_CASE(klog_ring, test_oversized_single_write, NULL, test_oversized_single_write, NULL);
HOST_CASE(klog_ring, test_open_snapshot_eof_and_overrun, NULL, test_open_snapshot_eof_and_overrun, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
