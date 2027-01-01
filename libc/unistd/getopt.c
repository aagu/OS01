#include <getopt.h>
#include <stddef.h>
#include <string.h>

#if defined(__is_libc)
#include <unistd.h>
#endif

char *optarg = NULL;
int optind = 1;
int opterr = 1;
int optopt = 0;

static int optpos = 1;
static int permute_resume = 0;
static int permute_src = 0;

static void getopt_diag(const char *prog, const char *msg, const char *item, size_t item_len)
{
#if defined(__is_libc)
    if (!prog) prog = "getopt";
    (void)write(2, prog, strlen(prog));
    (void)write(2, ": ", 2);
    (void)write(2, msg, strlen(msg));
    if (item && item_len > 0) {
        (void)write(2, item, item_len);
    }
    (void)write(2, "\n", 1);
#else
    (void)prog;
    (void)msg;
    (void)item;
    (void)item_len;
#endif
}

/* Rotate argv[src .. end-1] down to argv[dest], shifting argv[dest .. src-1]
 * right by (end - src) slots while preserving relative order of both ranges. */
static void permute_range(char **argv, int dest, int src, int end)
{
    int count = end - src;
    for (int i = 0; i < count; i++) {
        char *tmp = argv[src + i];
        for (int j = src + i; j > dest + i; j--) {
            argv[j] = argv[j - 1];
        }
        argv[dest + i] = tmp;
    }
}

static void finish_permute_if_done(char *const argv[])
{
    if (permute_resume > 0 && optpos == 1) {
        int consumed = optind - permute_src;
        if (consumed > 0) {
            permute_range((char **)argv, permute_resume, permute_src, optind);
            optind = permute_resume + consumed;
        }
        permute_resume = 0;
        permute_src = 0;
    }
}

static int parse_long_option(int argc, char *const argv[],
                             const struct option *longopts, int *longindex,
                             int colon_mode, int long_only, int *handled)
{
    const char *arg = argv[optind];
    int is_double_dash = (arg[0] == '-' && arg[1] == '-');
    const char *name_start = is_double_dash ? (arg + 2) : (arg + 1);
    const char *eq = strchr(name_start, '=');
    size_t name_len = eq ? (size_t)(eq - name_start) : strlen(name_start);

    int exact_idx = -1;
    int prefix_idx = -1;
    int prefix_count = 0;

    if (longopts && name_len > 0) {
        for (int i = 0; longopts[i].name != NULL; i++) {
            size_t opt_len = strlen(longopts[i].name);
            if (opt_len == name_len && memcmp(longopts[i].name, name_start, name_len) == 0) {
                exact_idx = i;
                break;
            }
            if (opt_len > name_len && memcmp(longopts[i].name, name_start, name_len) == 0) {
                prefix_idx = i;
                prefix_count++;
            }
        }
    }

    int match_idx = -1;
    if (exact_idx >= 0) {
        match_idx = exact_idx;
    } else if (prefix_count == 1) {
        match_idx = prefix_idx;
    } else if (prefix_count > 1) {
        *handled = 1;
        optopt = 0;
        optind++;
        optpos = 1;
        if (opterr && !colon_mode) {
            getopt_diag(argv[0], "ambiguous option: ", arg, strlen(arg));
        }
        return '?';
    } else {
        /* No match */
        if (long_only && !is_double_dash) {
            *handled = 0;
            return -1;
        }
        *handled = 1;
        optopt = 0;
        optind++;
        optpos = 1;
        if (opterr && !colon_mode) {
            getopt_diag(argv[0], "unrecognized option: ", arg, strlen(arg));
        }
        return '?';
    }

    *handled = 1;
    const struct option *opt = &longopts[match_idx];

    if (eq) {
        if (opt->has_arg == no_argument) {
            optopt = opt->flag ? 0 : opt->val;
            optind++;
            optpos = 1;
            if (opterr && !colon_mode) {
                getopt_diag(argv[0], "option does not take an argument: ", opt->name, strlen(opt->name));
            }
            return '?';
        }
        optarg = (char *)(eq + 1);
        optind++;
        optpos = 1;
    } else if (opt->has_arg == required_argument) {
        if (optind + 1 < argc && argv[optind + 1] != NULL) {
            optarg = (char *)argv[optind + 1];
            optind += 2;
            optpos = 1;
        } else {
            optopt = opt->flag ? 0 : opt->val;
            optind++;
            optpos = 1;
            if (opterr && !colon_mode) {
                getopt_diag(argv[0], "option requires an argument: ", opt->name, strlen(opt->name));
            }
            return colon_mode ? ':' : '?';
        }
    } else {
        optarg = NULL;
        optind++;
        optpos = 1;
    }

    if (longindex) {
        *longindex = match_idx;
    }
    if (opt->flag) {
        *opt->flag = opt->val;
        return 0;
    }
    return opt->val;
}

static int getopt_internal(int argc, char *const argv[], const char *optstring,
                           const struct option *longopts, int *longindex,
                           int allow_permute, int long_only)
{
    /* optind == 0 is a request to re-initialize the scan. */
    if (optind == 0) {
        optind = 1;
        optpos = 1;
        optarg = NULL;
        optopt = 0;
        permute_resume = 0;
        permute_src = 0;
    }

    if (!optstring) {
        return -1;
    }

    const char *os = optstring;
    char mode = 0;
    if (os[0] == '+' || os[0] == '-') {
        mode = os[0];
        os++;
    }
    int colon_mode = (os[0] == ':') ? 1 : 0;
    if (colon_mode) {
        os++;
    }

    if (mode == '+' || mode == '-') {
        allow_permute = 0;
    }

    if (optind >= argc || argv[optind] == NULL) {
        finish_permute_if_done(argv);
        return -1;
    }

    const char *arg = argv[optind];

    /* If we are not in the middle of a short-option bundle and encounter a
     * non-option token while permutation is enabled, scan ahead for the next
     * option token (or "--"). */
    if (optpos == 1 && (arg[0] != '-' || arg[1] == '\0')) {
        if (mode == '-') {
            optarg = (char *)argv[optind];
            optind++;
            optpos = 1;
            return 1;
        }
        if (!allow_permute) {
            return -1;
        }
        int k = optind + 1;
        while (k < argc && argv[k] != NULL &&
               (argv[k][0] != '-' || argv[k][1] == '\0')) {
            k++;
        }
        if (k >= argc || argv[k] == NULL) {
            return -1;
        }
        if (strcmp(argv[k], "--") == 0) {
            permute_range((char **)argv, optind, k, k + 1);
            optind++;
            optpos = 1;
            return -1;
        }
        permute_resume = optind;
        permute_src = k;
        optind = k;
        arg = argv[optind];
    }

    /* GNU/POSIX "--" terminator. */
    if (optpos == 1 && strcmp(arg, "--") == 0) {
        optind++;
        optpos = 1;
        finish_permute_if_done(argv);
        return -1;
    }

    /* Long option: "--foo" or (under getopt_long_only) "-foo" */
    if (optpos == 1 && longopts != NULL &&
        ((arg[0] == '-' && arg[1] == '-' && arg[2] != '\0') ||
         (long_only && arg[0] == '-' && arg[1] != '\0' && arg[1] != '-'))) {
        int handled = 0;
        int rc = parse_long_option(argc, argv, longopts, longindex,
                                   colon_mode, long_only, &handled);
        if (handled) {
            finish_permute_if_done(argv);
            return rc;
        }
    }

    /* Short option parsing */
    char c = arg[optpos];
    optopt = (unsigned char)c;

    const char *p = os;
    while (*p && *p != c) {
        p++;
    }

    if (*p != c || c == ':') {
        optpos++;
        if (arg[optpos] == '\0') {
            optind++;
            optpos = 1;
        }
        if (opterr && !colon_mode) {
            getopt_diag(argv[0], "invalid option -- ", &c, 1);
        }
        finish_permute_if_done(argv);
        return '?';
    }

    int has_arg = 0;
    if (p[1] == ':') {
        has_arg = (p[2] == ':') ? 2 : 1;
    }

    if (has_arg == 2) {
        /* GNU optional argument "::": only attached value counts */
        if (arg[optpos + 1] != '\0') {
            optarg = (char *)&arg[optpos + 1];
        } else {
            optarg = NULL;
        }
        optind++;
        optpos = 1;
        finish_permute_if_done(argv);
        return (unsigned char)c;
    }

    if (has_arg == 1) {
        if (arg[optpos + 1] != '\0') {
            /* attached value: -dVAL */
            optarg = (char *)&arg[optpos + 1];
            optind++;
            optpos = 1;
        } else if (optind + 1 < argc && argv[optind + 1] != NULL) {
            /* separate value: -d VAL */
            optarg = (char *)argv[optind + 1];
            optind += 2;
            optpos = 1;
        } else {
            /* missing argument */
            optpos = 1;
            optind++;
            if (opterr && !colon_mode) {
                getopt_diag(argv[0], "option requires an argument -- ", &c, 1);
            }
            finish_permute_if_done(argv);
            return colon_mode ? ':' : '?';
        }
        finish_permute_if_done(argv);
        return (unsigned char)c;
    }

    /* No-argument option: advance within a bundled token. */
    optarg = NULL;
    optpos++;
    if (arg[optpos] == '\0') {
        optind++;
        optpos = 1;
    }
    finish_permute_if_done(argv);
    return (unsigned char)c;
}

int getopt(int argc, char *const argv[], const char *optstring)
{
    return getopt_internal(argc, argv, optstring, NULL, NULL, 0, 0);
}

int getopt_long(int argc, char *const argv[], const char *optstring,
                const struct option *longopts, int *longindex)
{
    return getopt_internal(argc, argv, optstring, longopts, longindex, 1, 0);
}

int getopt_long_only(int argc, char *const argv[], const char *optstring,
                     const struct option *longopts, int *longindex)
{
    return getopt_internal(argc, argv, optstring, longopts, longindex, 1, 1);
}
