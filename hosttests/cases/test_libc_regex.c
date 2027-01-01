/* @os01-test
 * id: test_libc_regex
 * layer: host
 * subsystem: libc
 * timing: strict
 * tier: nightly
 * link: libc-regex
 * scenarios: [libc.regex.posix]
 */
/*
 * test_libc_regex.c — host unit tests for OS01's vendored musl 1.2.5
 * POSIX BRE/ERE regex engine (regcomp/regexec/regerror/regfree).
 *
 * Compiled with OS01_REGEX_PREFIX_DEFS (-Dregcomp=os01_regcomp etc.)
 * against production libc/regex/ sources objects so calls never resolve
 * to host glibc.
 */

#include "test_framework.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../libc/include/regex.h"

TEST_FUNC(test_bre_basic)
{
    regex_t re;
    regmatch_t pm[4];

    assert_eq(0, regcomp(&re, "^abc$", 0));
    assert_eq(0, regexec(&re, "abc", 0, NULL, 0));
    assert_eq(REG_NOMATCH, regexec(&re, "hello", 0, NULL, 0));
    assert_eq(REG_NOMATCH, regexec(&re, "abcd", 0, NULL, 0));
    regfree(&re);

    /* BRE grouping \(...\) and backreference \1 */
    assert_eq(0, regcomp(&re, "\\([a-z][a-z]*\\)-\\1", 0));
    assert_eq(1, (int)re.re_nsub);
    assert_eq(0, regexec(&re, "xx foo-foo yy", 4, pm, 0));
    assert_eq(3, (int)pm[0].rm_so);
    assert_eq(10, (int)pm[0].rm_eo);
    assert_eq(3, (int)pm[1].rm_so);
    assert_eq(6, (int)pm[1].rm_eo);
    assert_eq(REG_NOMATCH, regexec(&re, "foo-bar", 4, pm, 0));
    regfree(&re);
}

TEST_FUNC(test_ere_and_captures)
{
    regex_t re;
    regmatch_t pm[5];

    assert_eq(0, regcomp(&re, "([a-z]+)=([0-9]+)|(empty)", REG_EXTENDED));
    assert_eq(3, (int)re.re_nsub);

    assert_eq(0, regexec(&re, "key=42;", 5, pm, 0));
    assert_eq(0, (int)pm[0].rm_so);
    assert_eq(6, (int)pm[0].rm_eo);
    assert_eq(0, (int)pm[1].rm_so);
    assert_eq(3, (int)pm[1].rm_eo);
    assert_eq(4, (int)pm[2].rm_so);
    assert_eq(6, (int)pm[2].rm_eo);
    assert_eq(-1, (int)pm[3].rm_so);
    assert_eq(-1, (int)pm[3].rm_eo);

    assert_eq(0, regexec(&re, "prefix empty suffix", 5, pm, 0));
    assert_eq(7, (int)pm[3].rm_so);
    assert_eq(12, (int)pm[3].rm_eo);
    assert_eq(-1, (int)pm[1].rm_so);
    assert_eq(-1, (int)pm[2].rm_so);
    regfree(&re);
}

TEST_FUNC(test_flags)
{
    regex_t re;
    regmatch_t pm[2];

    /* REG_ICASE */
    assert_eq(0, regcomp(&re, "HeLLo", REG_EXTENDED | REG_ICASE));
    assert_eq(0, regexec(&re, "say hello world", 2, pm, 0));
    assert_eq(4, (int)pm[0].rm_so);
    assert_eq(9, (int)pm[0].rm_eo);
    regfree(&re);

    /* REG_NEWLINE */
    assert_eq(0, regcomp(&re, "^line2$", REG_EXTENDED | REG_NEWLINE));
    assert_eq(0, regexec(&re, "line1\nline2\nline3", 2, pm, 0));
    assert_eq(6, (int)pm[0].rm_so);
    assert_eq(11, (int)pm[0].rm_eo);
    regfree(&re);

    assert_eq(0, regcomp(&re, "a.b", REG_EXTENDED | REG_NEWLINE));
    assert_eq(REG_NOMATCH, regexec(&re, "a\nb", 0, NULL, 0));
    regfree(&re);

    /* REG_NOSUB */
    assert_eq(0, regcomp(&re, "(foo)", REG_EXTENDED | REG_NOSUB));
    pm[0].rm_so = 99;
    pm[0].rm_eo = 99;
    assert_eq(0, regexec(&re, "foo", 2, pm, 0));
    assert_eq(99, (int)pm[0].rm_so);
    assert_eq(99, (int)pm[0].rm_eo);
    regfree(&re);

    /* REG_NOTBOL / REG_NOTEOL */
    assert_eq(0, regcomp(&re, "^abc$", REG_EXTENDED));
    assert_eq(REG_NOMATCH, regexec(&re, "abc", 0, NULL, REG_NOTBOL));
    assert_eq(REG_NOMATCH, regexec(&re, "abc", 0, NULL, REG_NOTEOL));
    regfree(&re);
}

TEST_FUNC(test_char_classes_and_bounds)
{
    static const struct {
        const char *pat;
        const char *yes;
        const char *no;
    } cases[] = {
        { "^[[:alnum:]]+$",  "Ab09",       "a-b" },
        { "^[[:alpha:]]+$",  "AbYz",       "abc1" },
        { "^[[:blank:]]+$",  " \t",        "\n" },
        { "^[[:cntrl:]]+$",  "\x01\x1f",   "A" },
        { "^[[:digit:]]+$",  "0123456789", "12a" },
        { "^[[:graph:]]+$",  "a!~",        " " },
        { "^[[:lower:]]+$",  "abcxyz",     "abC" },
        { "^[[:print:]]+$",  "a ~",        "\x07" },
        { "^[[:punct:]]+$",  "!.,;:",      "a!" },
        { "^[[:space:]]+$",  " \t\r\n",    "x" },
        { "^[[:upper:]]+$",  "ABCXYZ",     "ABc" },
        { "^[[:xdigit:]]+$", "09afAF",     "09g" },
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        regex_t re;
        assert_eq(0, regcomp(&re, cases[i].pat, REG_EXTENDED));
        assert_eq(0, regexec(&re, cases[i].yes, 0, NULL, 0));
        assert_eq(REG_NOMATCH, regexec(&re, cases[i].no, 0, NULL, 0));
        regfree(&re);
    }

    /* OS01 RE_DUP_MAX == 255 boundary (255 OK, 256 -> REG_BADBR) */
    regex_t re;
    assert_eq(0, regcomp(&re, "a{255}", REG_EXTENDED));
    regfree(&re);
    assert_eq(REG_BADBR, regcomp(&re, "a{256}", REG_EXTENDED));
}

TEST_FUNC(test_errors_and_regerror)
{
    regex_t re;
    char buf[64];

    assert_eq(REG_EBRACK, regcomp(&re, "[abc", REG_EXTENDED));
    assert_eq(REG_EPAREN, regcomp(&re, "(abc", REG_EXTENDED));
    assert_eq(REG_BADBR, regcomp(&re, "a{3,1}", REG_EXTENDED));
    assert_eq(REG_ERANGE, regcomp(&re, "[z-a]", REG_EXTENDED));
    assert_eq(REG_ECTYPE, regcomp(&re, "[[:bogus:]]", REG_EXTENDED));
    assert_eq(REG_EESCAPE, regcomp(&re, "abc\\", REG_EXTENDED));
    assert_eq(REG_ESUBREG, regcomp(&re, "\\1", 0));
    assert_eq(REG_BADRPT, regcomp(&re, "*abc", REG_EXTENDED));

    size_t need = regerror(REG_EBRACK, NULL, buf, sizeof(buf));
    assert_true(need > 1 && need == strlen(buf) + 1);

    char small[5];
    size_t need_small = regerror(REG_EBRACK, NULL, small, sizeof(small));
    assert_eq((int)need, (int)need_small);
    assert_eq('\0', small[4]);

    /* Negative errcode (REG_ENOSYS = -1) must not walk off messages table */
    size_t neg = regerror(REG_ENOSYS, NULL, buf, sizeof(buf));
    assert_true(neg > 1);
    assert_eq(0, strcmp(buf, "Unknown error"));
}

TEST_FUNC(test_utf8)
{
    regex_t re;
    regmatch_t pm[2];

    /* Valid 3-byte UTF-8 CJK characters */
    assert_eq(0, regcomp(&re, "中.文", REG_EXTENDED));
    assert_eq(0, regexec(&re, "prefix 中X文 suffix", 2, pm, 0));
    assert_eq(0, regexec(&re, "prefix 中好文 suffix", 2, pm, 0));
    assert_eq(7, (int)pm[0].rm_so);
    assert_eq(16, (int)pm[0].rm_eo);
    regfree(&re);

    /* Invalid UTF-8 sequences (overlong, surrogate, >U+10FFFF, truncated) */
    assert_eq(0, regcomp(&re, "abc", REG_EXTENDED));
    assert_eq(REG_NOMATCH, regexec(&re, "\xC0\xAF" "abc", 0, NULL, 0));
    assert_eq(REG_NOMATCH, regexec(&re, "\xED\xA0\x80" "abc", 0, NULL, 0));
    assert_eq(REG_NOMATCH, regexec(&re, "\xF4\x90\x80\x80" "abc", 0, NULL, 0));
    assert_eq(REG_NOMATCH, regexec(&re, "\xE4\xB8", 0, NULL, 0));
    regfree(&re);

    assert_eq(REG_BADPAT, regcomp(&re, "\xC0\xAF", REG_EXTENDED));
}

struct mt_arg {
    const regex_t *re;
    int id;
    int ok;
};

static void *mt_worker(void *arg)
{
    struct mt_arg *a = (struct mt_arg *)arg;
    char input[32];
    regmatch_t pm[3];
    a->ok = 1;
    for (int i = 0; i < 200; i++) {
        snprintf(input, sizeof(input), "item_%d_%d", a->id, i);
        if (regexec(a->re, input, 3, pm, 0) != 0 || pm[0].rm_so != 0) {
            a->ok = 0;
            break;
        }
    }
    return NULL;
}

TEST_FUNC(test_thread_safety)
{
    regex_t re;
    assert_eq(0, regcomp(&re, "^item_([0-9]+)_([0-9]+)$", REG_EXTENDED));

    pthread_t tids[4];
    struct mt_arg args[4];
    for (int i = 0; i < 4; i++) {
        args[i].re = &re;
        args[i].id = i;
        args[i].ok = 0;
        assert_eq(0, pthread_create(&tids[i], NULL, mt_worker, &args[i]));
    }
    for (int i = 0; i < 4; i++) {
        pthread_join(tids[i], NULL);
        assert_eq(1, args[i].ok);
    }
    regfree(&re);
}

HOST_CASE(libc_regex, test_bre_basic, NULL, test_bre_basic, NULL);
HOST_CASE(libc_regex, test_ere_and_captures, NULL, test_ere_and_captures, NULL);
HOST_CASE(libc_regex, test_flags, NULL, test_flags, NULL);
HOST_CASE(libc_regex, test_char_classes_and_bounds, NULL, test_char_classes_and_bounds, NULL);
HOST_CASE(libc_regex, test_errors_and_regerror, NULL, test_errors_and_regerror, NULL);
HOST_CASE(libc_regex, test_utf8, NULL, test_utf8, NULL);
HOST_CASE(libc_regex, test_thread_safety, NULL, test_thread_safety, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
