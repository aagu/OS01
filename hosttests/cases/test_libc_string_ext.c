/* @os01-test
 * id: test_libc_string_ext
 * layer: host
 * subsystem: libc
 * timing: strict
 * tier: nightly
 * link: libc-string-ext
 * scenarios: [libc.string.ext]
 */
/*
 * test_libc_string_ext.c — host unit tests for OS01's string search
 * extensions: memmem(), memrchr(), and strcasestr().
 *
 * Production libc/string/{memmem,memrchr,strcasestr}.c are compiled
 * host-native with symbol renames (os01_memmem, os01_memrchr,
 * os01_strcasestr) so calls resolve strictly to OS01's implementation.
 */

#include "test_framework.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern void *os01_memmem(const void *haystack, size_t haystacklen,
                         const void *needle, size_t needlelen);
extern void *os01_memrchr(const void *s, int c, size_t n);
extern char *os01_strcasestr(const char *haystack, const char *needle);

TEST_FUNC(test_memmem_basic_and_edges)
{
    const char *hay = "hello world, hello os01";
    const char *p;

    /* Empty needle returns haystack */
    assert_true(os01_memmem(hay, strlen(hay), "", 0) == (const void *)hay);
    assert_true(os01_memmem(hay, 0, "", 0) == (const void *)hay);

    /* Needle longer than haystack -> NULL */
    assert_true(os01_memmem("abc", 3, "abcd", 4) == NULL);
    assert_true(os01_memmem("", 0, "a", 1) == NULL);

    /* Single-byte needle */
    p = (const char *)os01_memmem(hay, strlen(hay), "w", 1);
    assert_true((p) != NULL);
    assert_eq(6, (int)(p - hay));

    /* 2, 3, 4-byte needles (exercises short-needle fast paths) */
    p = (const char *)os01_memmem(hay, strlen(hay), "lo", 2);
    assert_true((p) != NULL);
    assert_eq(3, (int)(p - hay));

    p = (const char *)os01_memmem(hay, strlen(hay), "wor", 3);
    assert_true((p) != NULL);
    assert_eq(6, (int)(p - hay));

    p = (const char *)os01_memmem(hay, strlen(hay), "os01", 4);
    assert_true((p) != NULL);
    assert_eq(19, (int)(p - hay));

    /* Longer needle (>= 5 bytes, exercises Two-Way path) */
    p = (const char *)os01_memmem(hay, strlen(hay), "world, hello", 12);
    assert_true((p) != NULL);
    assert_eq(6, (int)(p - hay));

    /* Not found */
    assert_true(os01_memmem(hay, strlen(hay), "xyzzy", 5) == NULL);
}

TEST_FUNC(test_memmem_embedded_nul_and_adversarial)
{
    /* Embedded NUL bytes must be matched literally */
    const unsigned char bin[] = {'a', 0, 'b', 0, 'c', 'd', 0, 'e'};
    const unsigned char pat[] = {0, 'c', 'd', 0};
    const unsigned char *r = (const unsigned char *)os01_memmem(
        bin, sizeof(bin), pat, sizeof(pat));
    assert_true((r) != NULL);
    assert_eq(3, (int)(r - bin));

    /* Adversarial periodic input: "a"*4096 + "b" vs "a"*512 + "b" */
    enum { HLEN = 4097, NLEN = 513 };
    char *big = (char *)malloc(HLEN);
    char *ndl = (char *)malloc(NLEN);
    assert_true((big) != NULL);
    assert_true((ndl) != NULL);

    memset(big, 'a', HLEN - 1);
    big[HLEN - 1] = 'b';
    memset(ndl, 'a', NLEN - 1);
    ndl[NLEN - 1] = 'b';

    char *hit = (char *)os01_memmem(big, HLEN, ndl, NLEN);
    assert_true((hit) != NULL);
    assert_eq(HLEN - NLEN, (int)(hit - big));

    /* No match when trailing 'b' is missing */
    big[HLEN - 1] = 'a';
    assert_true(os01_memmem(big, HLEN, ndl, NLEN) == NULL);

    free(ndl);
    free(big);
}

TEST_FUNC(test_memrchr_cases)
{
    const char buf[] = {'a', '/', 'b', 0, 'c', '/', 'd'};
    const char *p;

    /* Last '/' at index 5 */
    p = (const char *)os01_memrchr(buf, '/', sizeof(buf));
    assert_true((p) != NULL);
    assert_eq(5, (int)(p - buf));

    /* Restricted length sees earlier '/' at index 1 */
    p = (const char *)os01_memrchr(buf, '/', 5);
    assert_true((p) != NULL);
    assert_eq(1, (int)(p - buf));

    /* Embedded NUL byte */
    p = (const char *)os01_memrchr(buf, '\0', sizeof(buf));
    assert_true((p) != NULL);
    assert_eq(3, (int)(p - buf));

    /* First byte match (index 0 — verifies no pointer underflow) */
    p = (const char *)os01_memrchr(buf, 'a', sizeof(buf));
    assert_true((p) != NULL);
    assert_eq(0, (int)(p - buf));

    /* Not found & zero-length buffer */
    assert_true(os01_memrchr(buf, 'z', sizeof(buf)) == NULL);
    assert_true(os01_memrchr(buf, 'a', 0) == NULL);

    /* High-bit byte masking ((unsigned char)c) */
    const unsigned char hi[] = {0x10, 0xFE, 0x20};
    const unsigned char *hp = (const unsigned char *)os01_memrchr(hi, 0x1FE, 3);
    assert_true((hp) != NULL);
    assert_eq(1, (int)(hp - hi));
}

TEST_FUNC(test_strcasestr_cases)
{
    const char *s = "The Quick Brown Fox Jumps Over The Lazy Dog";
    const char *p;

    /* Empty needle returns haystack */
    assert_true(os01_strcasestr(s, "") == s);
    assert_true(os01_strcasestr("", "")[0] == '\0');

    /* Mixed-case matches */
    p = os01_strcasestr(s, "brown fox");
    assert_true((p) != NULL);
    assert_eq(10, (int)(p - s));

    p = os01_strcasestr(s, "THE LAZY");
    assert_true((p) != NULL);
    assert_eq(31, (int)(p - s));

    /* Exact match at start and end */
    assert_true(os01_strcasestr(s, "the quick") == s);
    p = os01_strcasestr(s, "dOg");
    assert_true((p) != NULL);
    assert_str_eq("Dog", p);

    /* Non-letter ASCII punctuation must not fold (e.g. '[' vs '{') */
    assert_true(os01_strcasestr("a[b", "a{b") == NULL);
    assert_true(os01_strcasestr("short", "longer_needle") == NULL);
    assert_true(os01_strcasestr(s, "cat") == NULL);
}

HOST_CASE(libc_string_ext, memmem_basic_and_edges, NULL, test_memmem_basic_and_edges, NULL);
HOST_CASE(libc_string_ext, memmem_embedded_nul_and_adversarial, NULL, test_memmem_embedded_nul_and_adversarial, NULL);
HOST_CASE(libc_string_ext, memrchr_cases, NULL, test_memrchr_cases, NULL);
HOST_CASE(libc_string_ext, strcasestr_cases, NULL, test_strcasestr_cases, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
