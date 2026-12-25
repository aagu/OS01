#ifndef OS01_USER_SYSTEST_H
#define OS01_USER_SYSTEST_H

#include <stdio.h>
#include <unistd.h>
#include <signal.h>
#include <string.h>
#include <stdlib.h>
#include <limits.h>
#include <poll.h>
#include <sys/event.h>
#include <sys/syscall.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/select.h>
#include <sys/times.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <dirent.h>
#include <fcntl.h>
#include <errno.h>
#include <termios.h>
#include <stdint.h>
#include <stddef.h>
#include <inttypes.h>
#include <rbtree.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/mman.h>
#include <sys/ssp.h>
#include <sys/pledge.h>
#include <time.h>

typedef void (*test_fn)(void);

/* Declarative subcase registration descriptor placed in .systest_cases
 * (inside the writable :data PT_LOAD segment so PIE relocations stay valid)
 * and scanned by tools/tests/scan_tests.py. */
typedef struct {
    const char *suite;
    const char *id;      /* stable machine ID, [A-Za-z0-9_.-]+ */
    const char *name;    /* human-readable display name */
    test_fn fn;
    int required;        /* 1 = mandatory case (SELECT required=1) */
    int quick;           /* 1 = included by --quick */
} systest_case_desc_t;

_Static_assert(sizeof(systest_case_desc_t) % _Alignof(systest_case_desc_t) == 0,
               "systest_case_desc_t must pack cleanly in .systest_cases");

#define SYSTEST_CASE_EX(_suite, _id, _name, _fn, _required, _quick) \
    static systest_case_desc_t __systest_case_##_suite##_##_id \
        __attribute__((used, aligned(8), section(".systest_cases"))) = { \
            .suite = #_suite, \
            .id = #_id, \
            .name = (_name), \
            .fn = (_fn), \
            .required = (_required), \
            .quick = (_quick), \
        }

#define SYSTEST_CASE(_suite, _id, _fn) \
    SYSTEST_CASE_EX(_suite, _id, #_id, _fn, 1, 0)

extern const systest_case_desc_t __systest_cases_start[];
extern const systest_case_desc_t __systest_cases_end[];

extern int fail_count;
extern int pass_count;
extern const char *case_skip_reason;
extern int g_argc;
extern char **g_argv;

#define PASS(msg, ...) do { printf("[PASS] " msg "\n", ##__VA_ARGS__); pass_count++; } while(0)
#define FAIL(msg, ...) do { printf("[FAIL] " msg "\n", ##__VA_ARGS__); fail_count++; } while(0)
#define skip_case(reason) do { case_skip_reason = (reason); } while(0)
#define CHECK3(cond, name, detail) do { \
    if (cond) PASS("%s (%s)", name, detail); \
    else FAIL("%s: %s", name, detail); \
} while(0)
#define CHECKF(cond, name, pfmt, ffmt, ...) do { \
    if (cond) PASS("%s (" pfmt ")", name, ##__VA_ARGS__); \
    else FAIL("%s: " ffmt, name, ##__VA_ARGS__); \
} while(0)

/* Cross-TU startup / re-exec probe entrypoints. */
int run_startup_probe_case(char **argv, char **envp, int expect_code);
void aslr_pie_probe(int argc, char **argv);
void itimer_exec_probe(int argc, char **argv);
void unix_socketpair_exec_probe(int argc, char **argv);
void stack_payload_probe(int argc, char **argv, char **envp);
void pledge_exec_probe(int argc, char **argv);

#endif /* OS01_USER_SYSTEST_H */
