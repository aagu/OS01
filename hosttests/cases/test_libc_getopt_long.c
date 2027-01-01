/* @os01-test
 * id: test_libc_getopt_long
 * layer: host
 * subsystem: libc
 * timing: strict
 * tier: nightly
 * link: libc-getopt-long
 * scenarios: [libc.getopt.long]
 */
/*
 * test_libc_getopt_long.c — host unit tests for OS01's GNU-compatible
 * getopt_long() and getopt_long_only() in libc/unistd/getopt.c.
 *
 * Production libc/unistd/getopt.c is compiled host-native with
 * OS01_GETOPT_PREFIX_DEFS so all calls and globals resolve strictly
 * to OS01's implementation and never host glibc.
 */

#include "test_framework.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../libc/include/getopt.h"

static void reset_getopt(void)
{
    optind = 0;
    opterr = 0;
    optarg = NULL;
    optopt = 0;
}

TEST_FUNC(test_long_basic_args)
{
    int flag_verbose = 0;
    const struct option opts[] = {
        {"verbose", no_argument,       &flag_verbose, 1},
        {"file",    required_argument, NULL,          'f'},
        {"color",   optional_argument, NULL,          'C'},
        {"help",    no_argument,       NULL,          'h'},
        {NULL,      0,                 NULL,          0}
    };

    char a0[] = "prog";
    char a1[] = "--verbose";
    char a2[] = "--file=out.txt";
    char a3[] = "--file";
    char a4[] = "next.txt";
    char a5[] = "--color=always";
    char a6[] = "--color";
    char a7[] = "--help";
    char *argv[] = {a0, a1, a2, a3, a4, a5, a6, a7, NULL};
    int argc = 8;
    int idx = -1;

    reset_getopt();

    assert_eq(0, getopt_long(argc, argv, "f:h", opts, &idx));
    assert_eq(1, flag_verbose);
    assert_eq(0, idx);

    idx = -1;
    assert_eq('f', getopt_long(argc, argv, "f:h", opts, &idx));
    assert_true((optarg) != NULL);
    assert_str_eq("out.txt", optarg);
    assert_eq(1, idx);

    idx = -1;
    assert_eq('f', getopt_long(argc, argv, "f:h", opts, &idx));
    assert_true((optarg) != NULL);
    assert_str_eq("next.txt", optarg);
    assert_eq(1, idx);

    idx = -1;
    assert_eq('C', getopt_long(argc, argv, "f:h", opts, &idx));
    assert_true((optarg) != NULL);
    assert_str_eq("always", optarg);
    assert_eq(2, idx);

    idx = -1;
    assert_eq('C', getopt_long(argc, argv, "f:h", opts, &idx));
    assert_true(optarg == NULL);
    assert_eq(2, idx);

    idx = -1;
    assert_eq('h', getopt_long(argc, argv, "f:h", opts, &idx));
    assert_eq(3, idx);

    assert_eq(-1, getopt_long(argc, argv, "f:h", opts, &idx));
    assert_eq(8, optind);
}

TEST_FUNC(test_long_prefix_and_ambiguity)
{
    static const struct option opts[] = {
        {"ignore-case", no_argument, NULL, 'i'},
        {"invert-match", no_argument, NULL, 'v'},
        {"count", no_argument, NULL, 'c'},
        {NULL, 0, NULL, 0}
    };

    /* Unambiguous prefixes --ig and --co match */
    char a0[] = "grep";
    char a1[] = "--ig";
    char a2[] = "--co";
    char *argv1[] = {a0, a1, a2, NULL};
    int idx = -1;

    reset_getopt();
    assert_eq('i', getopt_long(3, argv1, "ivc", opts, &idx));
    assert_eq(0, idx);
    assert_eq('c', getopt_long(3, argv1, "ivc", opts, &idx));
    assert_eq(2, idx);
    assert_eq(-1, getopt_long(3, argv1, "ivc", opts, &idx));

    /* Ambiguous prefix --i matches both ignore-case and invert-match -> '?' */
    char b0[] = "grep";
    char b1[] = "--i";
    char *argv2[] = {b0, b1, NULL};

    reset_getopt();
    assert_eq('?', getopt_long(2, argv2, "ivc", opts, NULL));
    assert_eq(0, optopt);
    assert_eq(-1, getopt_long(2, argv2, "ivc", opts, NULL));
}

TEST_FUNC(test_long_errors_and_colon_mode)
{
    static const struct option opts[] = {
        {"output", required_argument, NULL, 'o'},
        {"quiet",  no_argument,       NULL, 'q'},
        {NULL, 0, NULL, 0}
    };

    /* Missing required argument: '?' normally, ':' when optstring starts with ':' */
    char a0[] = "prog";
    char a1[] = "--output";
    char *argv1[] = {a0, a1, NULL};

    reset_getopt();
    assert_eq('?', getopt_long(2, argv1, "o:q", opts, NULL));
    assert_eq('o', optopt);

    reset_getopt();
    assert_eq(':', getopt_long(2, argv1, ":o:q", opts, NULL));
    assert_eq('o', optopt);

    /* Unexpected argument to no_argument option (--quiet=1) -> '?' */
    char b0[] = "prog";
    char b1[] = "--quiet=1";
    char *argv2[] = {b0, b1, NULL};

    reset_getopt();
    assert_eq('?', getopt_long(2, argv2, "o:q", opts, NULL));

    /* Unknown long option -> '?' */
    char c0[] = "prog";
    char c1[] = "--unknown";
    char *argv3[] = {c0, c1, NULL};

    reset_getopt();
    assert_eq('?', getopt_long(2, argv3, "o:q", opts, NULL));
}

TEST_FUNC(test_argv_permutation_and_double_dash)
{
    static const struct option opts[] = {
        {"file", required_argument, NULL, 'f'},
        {"line", no_argument,       NULL, 'n'},
        {NULL, 0, NULL, 0}
    };

    /* Mix non-options, bundled short opts with separate arg, long opt, and -- */
    char a0[] = "ag";
    char a1[] = "pattern";
    char a2[] = "-nf";
    char a3[] = "pat.txt";
    char a4[] = "dir1";
    char a5[] = "--line";
    char a6[] = "--";
    char a7[] = "-not-an-opt";
    char *argv[] = {a0, a1, a2, a3, a4, a5, a6, a7, NULL};
    int argc = 8;

    reset_getopt();
    assert_eq('n', getopt_long(argc, argv, "nf:", opts, NULL));
    assert_eq('f', getopt_long(argc, argv, "nf:", opts, NULL));
    assert_true((optarg) != NULL);
    assert_str_eq("pat.txt", optarg);
    assert_eq('n', getopt_long(argc, argv, "nf:", opts, NULL));
    assert_eq(-1, getopt_long(argc, argv, "nf:", opts, NULL));

    /* Remaining non-option arguments must be in original relative order */
    assert_eq(5, optind);
    assert_str_eq("pattern", argv[optind]);
    assert_str_eq("dir1", argv[optind + 1]);
    assert_str_eq("-not-an-opt", argv[optind + 2]);
}

TEST_FUNC(test_posix_plus_and_in_order_minus)
{
    static const struct option opts[] = {
        {"all", no_argument, NULL, 'a'},
        {NULL, 0, NULL, 0}
    };

    /* '+' stops at first non-option without permuting */
    char a0[] = "prog";
    char a1[] = "pos1";
    char a2[] = "--all";
    char *argv1[] = {a0, a1, a2, NULL};

    reset_getopt();
    assert_eq(-1, getopt_long(3, argv1, "+a", opts, NULL));
    assert_eq(1, optind);
    assert_str_eq("pos1", argv1[1]);
    assert_str_eq("--all", argv1[2]);

    /* '-' returns non-options as code 1 in order */
    char b0[] = "prog";
    char b1[] = "pos1";
    char b2[] = "--all";
    char b3[] = "pos2";
    char *argv2[] = {b0, b1, b2, b3, NULL};

    reset_getopt();
    assert_eq(1, getopt_long(4, argv2, "-a", opts, NULL));
    assert_str_eq("pos1", optarg);
    assert_eq('a', getopt_long(4, argv2, "-a", opts, NULL));
    assert_eq(1, getopt_long(4, argv2, "-a", opts, NULL));
    assert_str_eq("pos2", optarg);
    assert_eq(-1, getopt_long(4, argv2, "-a", opts, NULL));
}

TEST_FUNC(test_short_optional_arg_double_colon)
{
    static const struct option opts[] = {{NULL, 0, NULL, 0}};
    char a0[] = "prog";
    char a1[] = "-c10";
    char a2[] = "-c";
    char a3[] = "file";
    char *argv[] = {a0, a1, a2, a3, NULL};

    reset_getopt();
    assert_eq('c', getopt_long(4, argv, "c::", opts, NULL));
    assert_true((optarg) != NULL);
    assert_str_eq("10", optarg);

    assert_eq('c', getopt_long(4, argv, "c::", opts, NULL));
    assert_true(optarg == NULL);

    assert_eq(-1, getopt_long(4, argv, "c::", opts, NULL));
    assert_eq(3, optind);
    assert_str_eq("file", argv[3]);
}

TEST_FUNC(test_getopt_long_only_mode)
{
    static const struct option opts[] = {
        {"depth", required_argument, NULL, 'd'},
        {"fast",  no_argument,       NULL, 'F'},
        {NULL, 0, NULL, 0}
    };

    /* Single-dash long option -depth=3 and fallback to short options -ab */
    char a0[] = "prog";
    char a1[] = "-depth=3";
    char a2[] = "-fast";
    char a3[] = "-ab";
    char *argv[] = {a0, a1, a2, a3, NULL};
    int idx = -1;

    reset_getopt();
    assert_eq('d', getopt_long_only(4, argv, "abd:", opts, &idx));
    assert_true((optarg) != NULL);
    assert_str_eq("3", optarg);
    assert_eq(0, idx);

    assert_eq('F', getopt_long_only(4, argv, "abd:", opts, &idx));
    assert_eq(1, idx);

    assert_eq('a', getopt_long_only(4, argv, "abd:", opts, NULL));
    assert_eq('b', getopt_long_only(4, argv, "abd:", opts, NULL));
    assert_eq(-1, getopt_long_only(4, argv, "abd:", opts, NULL));
}

TEST_FUNC(test_classic_getopt_no_permute_compat)
{
    /* Classic getopt() must remain non-permuting for OS01 compat */
    char a0[] = "cmd";
    char a1[] = "arg1";
    char a2[] = "-x";
    char *argv[] = {a0, a1, a2, NULL};

    reset_getopt();
    assert_eq(-1, getopt(3, argv, "x"));
    assert_eq(1, optind);
    assert_str_eq("arg1", argv[1]);
}

HOST_CASE(libc_getopt_long, long_basic_args, NULL, test_long_basic_args, NULL);
HOST_CASE(libc_getopt_long, long_prefix_and_ambiguity, NULL, test_long_prefix_and_ambiguity, NULL);
HOST_CASE(libc_getopt_long, long_errors_and_colon_mode, NULL, test_long_errors_and_colon_mode, NULL);
HOST_CASE(libc_getopt_long, argv_permutation_and_double_dash, NULL, test_argv_permutation_and_double_dash, NULL);
HOST_CASE(libc_getopt_long, posix_plus_and_in_order_minus, NULL, test_posix_plus_and_in_order_minus, NULL);
HOST_CASE(libc_getopt_long, short_optional_arg_double_colon, NULL, test_short_optional_arg_double_colon, NULL);
HOST_CASE(libc_getopt_long, getopt_long_only_mode, NULL, test_getopt_long_only_mode, NULL);
HOST_CASE(libc_getopt_long, classic_getopt_no_permute_compat, NULL, test_classic_getopt_no_permute_compat, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
