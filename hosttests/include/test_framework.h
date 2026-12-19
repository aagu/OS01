#ifndef TEST_FRAMEWORK_H
#define TEST_FRAMEWORK_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#if defined(TEST_ISOLATION_FORK) && TEST_ISOLATION_FORK
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

/* ── Test result tracking ──────────────────────────── */
typedef struct {
    int total;
    int passed;
    int failed;
    int skipped;
    const char *current_suite;
} test_stats_t;

static test_stats_t __test_stats;

#define TEST_SUITE(name) \
    do { \
        __test_stats.current_suite = name; \
        printf("\n  == %s ==\n", name); \
    } while(0)

/* ── Core assertions ───────────────────────────────── */
#define assert_true(cond) do { \
    __test_stats.total++; \
    if (!(cond)) { \
        __test_stats.failed++; \
        printf("  [FAIL] %s:%d: assert_true(%s)\n", __FILE__, __LINE__, #cond); \
    } else { \
        __test_stats.passed++; \
    } \
} while(0)

#define assert_false(cond) assert_true(!(cond))

/* Labeled variant of assert_eq: table-driven cases pass the ROW label so a
 * failure names the row (vector, CPL, error code) instead of only the
 * expression.  Same discipline as assert_eq: every argument is evaluated
 * exactly ONCE, also on the failure-print path. */
#define assert_eq_lbl(expected, actual, label) do { \
    long __e = (long)(expected); \
    long __a = (long)(actual); \
    __test_stats.total++; \
    if (__e != __a) { \
        __test_stats.failed++; \
        printf("  [FAIL] %s:%d: assert_eq(%s=%ld, %s=%ld) [%s]\n", \
               __FILE__, __LINE__, #expected, __e, #actual, __a, \
               (label) ? (label) : "?"); \
    } else { \
        __test_stats.passed++; \
    } \
} while(0)

#define assert_eq(expected, actual) do { \
    long __e = (long)(expected); \
    long __a = (long)(actual); \
    __test_stats.total++; \
    if (__e != __a) { \
        __test_stats.failed++; \
        printf("  [FAIL] %s:%d: assert_eq(%s=%ld, %s=%ld)\n", \
               __FILE__, __LINE__, #expected, __e, #actual, __a); \
    } else { \
        __test_stats.passed++; \
    } \
} while(0)

#define assert_str_eq(expected, actual) do { \
    const char *__se = (expected); \
    const char *__sa = (actual); \
    __test_stats.total++; \
    if (__se == NULL || __sa == NULL) { \
        /* A NULL must be a clear ASSERTION FAILURE, never a crash: \
         * strcmp(NULL, …) would segfault and take the whole suite \
         * with it, hiding every later case. */ \
        __test_stats.failed++; \
        printf("  [FAIL] %s:%d: assert_str_eq(expected=%s, actual=%s)\n", \
               __FILE__, __LINE__, \
               __se ? __se : "(null)", __sa ? __sa : "(null)"); \
    } else if (strcmp(__se, __sa) != 0) { \
        __test_stats.failed++; \
        printf("  [FAIL] %s:%d: assert_str_eq(expected=\"%s\", actual=\"%s\")\n", \
               __FILE__, __LINE__, __se, __sa); \
    } else { \
        __test_stats.passed++; \
    } \
} while(0)

#define assert_null(ptr) do { \
    __test_stats.total++; \
    if ((ptr) != NULL) { \
        __test_stats.failed++; \
        printf("  [FAIL] %s:%d: assert_null(%s) is not NULL\n", \
               __FILE__, __LINE__, #ptr); \
    } else { \
        __test_stats.passed++; \
    } \
} while(0)

#define assert_not_null(ptr) do { \
    __test_stats.total++; \
    if ((ptr) == NULL) { \
        __test_stats.failed++; \
        printf("  [FAIL] %s:%d: assert_not_null(%s) is NULL\n", \
               __FILE__, __LINE__, #ptr); \
    } else { \
        __test_stats.passed++; \
    } \
} while(0)

#define assert_mem_eq(expected, actual, size) do { \
    size_t __msz = (size_t)(size); \
    __test_stats.total++; \
    if (memcmp((expected), (actual), __msz) != 0) { \
        __test_stats.failed++; \
        printf("  [FAIL] %s:%d: assert_mem_eq(%zu bytes)\n", \
               __FILE__, __LINE__, __msz); \
    } else { \
        __test_stats.passed++; \
    } \
} while(0)

/* ── Test result reporting ─────────────────────────── */
#define TEST_RESULTS() \
    do { \
        int __total = __test_stats.total; \
        int __passed = __test_stats.passed; \
        int __failed = __test_stats.failed; \
        printf("\n  ---\n"); \
        printf("  Total: %d | Passed: %d | Failed: %d\n", \
               __total, __passed, __failed); \
        if (__failed > 0) { \
            printf("  >>> SOME TESTS FAILED <<<\n"); \
        } else { \
            printf("  >>> ALL TESTS PASSED <<<\n"); \
        } \
    } while(0)

#define TEST_RESET() \
    do { \
        __test_stats.total = 0; \
        __test_stats.passed = 0; \
        __test_stats.failed = 0; \
        __test_stats.skipped = 0; \
    } while(0)

/* ── Test registration ────────────────────────────── */
#define TEST_FUNC(name) void name(void)

typedef struct {
    const char *name;
    void (*fn)(void);
    void (*setup)(void);
    void (*teardown)(void);
} test_entry_t;

#define TEST_LIST_BEGIN \
    static test_entry_t __test_table[] = {

#define TEST_ENTRY(fn) { #fn, fn, NULL, NULL }
#define TEST_ENTRY_EX(fn, setup_fn, teardown_fn) { #fn, fn, setup_fn, teardown_fn }

#define TEST_LIST_END \
    }; \
    static int __test_table_size = sizeof(__test_table) / sizeof(__test_table[0]);

/* ── Protocol v1 emission (test-framework plan, Task 7) ─────────────
 * RUN_ALL_TESTS() publishes a machine-readable protocol-v1 trace so the
 * host runner (qemutests/run_hosttests.py) can validate *case* identity
 * and counts instead of trusting the process exit status alone.
 *
 * Assertion counts stay separate from case counts: TEST_RESULTS() keeps
 * printing the assertion summary ("Total/Passed/Failed" counts every
 * assert_* macro), while the [TEST] END line reports CASE counts (one per
 * registered test function).  A case is FAIL when the assertion-failure
 * counter advanced across its body.
 *
 * The suite id is a single fixed label for the host framework; each
 * binary is an independent unit for the runner (which archives one report
 * per binary).  Case ids are the registered test-function names, which are
 * C identifiers and therefore already match the protocol's
 * [A-Za-z0-9_.-]+ grammar.
 *
 * The host registry has no per-case "optional" flag, so every default
 * case is declared required=1 (spec 6.1: default-selected ordinary cases
 * are mandatory).  No SKIP record is ever emitted from this path. */
#define HOSTTEST_SUITE_ID "hosttests"

#if defined(TEST_ISOLATION_FORK) && TEST_ISOLATION_FORK
#define __RUN_ONE_TEST_CASE(__entry, __case_passed, __case_failed) \
    do { \
        fflush(stdout); \
        fflush(stderr); \
        pid_t __pid = fork(); \
        if (__pid == 0) { \
            int __before_failed = __test_stats.failed; \
            if ((__entry).setup) (__entry).setup(); \
            (__entry).fn(); \
            if ((__entry).teardown) (__entry).teardown(); \
            fflush(stdout); \
            fflush(stderr); \
            _exit((__test_stats.failed - __before_failed) > 0 ? 1 : 0); \
        } \
        int __status = 0; \
        pid_t __w = (__pid > 0) ? waitpid(__pid, &__status, 0) : -1; \
        printf("[TEST] BEGIN %s\n", (__entry).name); \
        __test_stats.total++; \
        if (__pid < 0 || __w != __pid) { \
            (__case_failed)++; \
            __test_stats.failed++; \
            printf("[TEST] FAIL %s reason=fork_wait_error\n", (__entry).name); \
        } else if (WIFEXITED(__status)) { \
            int __rc = WEXITSTATUS(__status); \
            if (__rc == 0) { \
                (__case_passed)++; \
                __test_stats.passed++; \
                printf("[TEST] PASS %s\n", (__entry).name); \
            } else { \
                (__case_failed)++; \
                __test_stats.failed++; \
                printf("[TEST] FAIL %s reason=exit_%d\n", (__entry).name, __rc); \
            } \
        } else if (WIFSIGNALED(__status)) { \
            int __sig = WTERMSIG(__status); \
            (__case_failed)++; \
            __test_stats.failed++; \
            printf("[TEST] FAIL %s reason=signal_%d\n", (__entry).name, __sig); \
        } else { \
            (__case_failed)++; \
            __test_stats.failed++; \
            printf("[TEST] FAIL %s reason=wait_status_%d\n", (__entry).name, __status); \
        } \
    } while(0)
#else
#define __RUN_ONE_TEST_CASE(__entry, __case_passed, __case_failed) \
    do { \
        int __before_failed = __test_stats.failed; \
        if ((__entry).setup) (__entry).setup(); \
        (__entry).fn(); \
        if ((__entry).teardown) (__entry).teardown(); \
        int __case_delta = __test_stats.failed - __before_failed; \
        printf("[TEST] BEGIN %s\n", (__entry).name); \
        if (__case_delta == 0) { \
            (__case_passed)++; \
            printf("[TEST] PASS %s\n", (__entry).name); \
        } else { \
            (__case_failed)++; \
            printf("[TEST] FAIL %s reason=assertion_failures_%d\n", \
                   (__entry).name, __case_delta); \
        } \
    } while(0)
#endif

#define RUN_ALL_TESTS() \
    do { \
        printf("=== Test Runner ===\n"); \
        (void)__test_table_size; \
        int __table_size = (int)(sizeof(__test_table) / sizeof(__test_table[0])); \
        int __case_passed = 0; \
        int __case_failed = 0; \
        printf("[TEST] START v=1 suite=%s expected=%d\n", \
               HOSTTEST_SUITE_ID, __table_size); \
        for (int __s = 0; __s < __table_size; __s++) { \
            printf("[TEST] SELECT %s required=1\n", __test_table[__s].name); \
        } \
        for (int __i = 0; __i < __table_size; __i++) { \
            printf("\n--- %s ---\n", __test_table[__i].name); \
            __RUN_ONE_TEST_CASE(__test_table[__i], __case_passed, __case_failed); \
        } \
        TEST_RESULTS(); \
        printf("[TEST] END suite=%s total=%d passed=%d failed=%d skipped=%d\n", \
               HOSTTEST_SUITE_ID, __table_size, __case_passed, __case_failed, 0); \
    } while(0)

#define TEST_MAIN() \
    int main(void) \
    { \
        RUN_ALL_TESTS(); \
        return __test_stats.failed ? 1 : 0; \
    }

/* ── Aggregate suite-binary registration (HOST_CASE) ───────── */
struct host_case_node {
    const char *suite;
    const char *id;
    void (*setup)(void);
    void (*fn)(void);
    void (*teardown)(void);
    struct host_case_node *next;
};

static inline struct host_case_node **__host_case_head(void)
{
    static struct host_case_node *head = NULL;
    return &head;
}

static inline void __host_case_register(struct host_case_node *node)
{
    struct host_case_node **p = __host_case_head();
    while (*p)
        p = &(*p)->next;
    node->next = NULL;
    *p = node;
}

#define HOST_CASE(_suite, _id, _setup, _fn, _teardown) \
    static struct host_case_node __host_case_##_suite##_##_id = { \
        .suite = #_suite, \
        .id = #_id, \
        .setup = (_setup), \
        .fn = (_fn), \
        .teardown = (_teardown), \
        .next = NULL, \
    }; \
    __attribute__((constructor)) \
    static void __host_case_reg_##_suite##_##_id(void) { \
        __host_case_register(&__host_case_##_suite##_##_id); \
    }

#define HOST_CASE_MAIN(_suite_id) \
    int main(int argc, char **argv) \
    { \
        const char *only_case = NULL; \
        int list_only = 0; \
        int do_shuffle = 0; \
        unsigned int seed = 0u; \
        for (int __a = 1; __a < argc; __a++) { \
            if (strcmp(argv[__a], "--list") == 0) { \
                list_only = 1; \
            } else if (strncmp(argv[__a], "--case=", 7) == 0) { \
                only_case = argv[__a] + 7; \
            } else if (strcmp(argv[__a], "--shuffle") == 0) { \
                do_shuffle = 1; \
                seed = 0x51a9c3u; \
            } else if (strncmp(argv[__a], "--shuffle=", 10) == 0) { \
                do_shuffle = 1; \
                seed = (unsigned int)strtoul(argv[__a] + 10, NULL, 10); \
            } \
        } \
        int __cap = 0; \
        for (struct host_case_node *__n = *__host_case_head(); __n; __n = __n->next) { \
            if (only_case && strcmp(__n->id, only_case) != 0) continue; \
            __cap++; \
        } \
        if (list_only) { \
            for (struct host_case_node *__n = *__host_case_head(); __n; __n = __n->next) \
                printf("%s\n", __n->id); \
            return 0; \
        } \
        if (__cap == 0) { \
            printf("[TEST] END suite=%s total=0 passed=0 failed=0 skipped=0\n", _suite_id); \
            return only_case ? 1 : 0; \
        } \
        struct host_case_node **__arr = (struct host_case_node **)malloc((size_t)__cap * sizeof(*__arr)); \
        if (!__arr) return 1; \
        int __idx = 0; \
        for (struct host_case_node *__n = *__host_case_head(); __n; __n = __n->next) { \
            if (only_case && strcmp(__n->id, only_case) != 0) continue; \
            __arr[__idx++] = __n; \
        } \
        if (do_shuffle) { \
            for (int __i = __cap - 1; __i > 0; __i--) { \
                seed = seed * 1103515245u + 12345u; \
                int __j = (int)((seed >> 16) % (unsigned int)(__i + 1)); \
                struct host_case_node *__tmp = __arr[__i]; \
                __arr[__i] = __arr[__j]; \
                __arr[__j] = __tmp; \
            } \
        } \
        int __case_passed = 0, __case_failed = 0; \
        printf("[TEST] START v=1 suite=%s expected=%d\n", _suite_id, __cap); \
        for (int __s = 0; __s < __cap; __s++) \
            printf("[TEST] SELECT %s required=1\n", __arr[__s]->id); \
        for (int __i = 0; __i < __cap; __i++) { \
            test_entry_t __e = { __arr[__i]->id, __arr[__i]->fn, __arr[__i]->setup, __arr[__i]->teardown }; \
            __RUN_ONE_TEST_CASE(__e, __case_passed, __case_failed); \
        } \
        free(__arr); \
        TEST_RESULTS(); \
        printf("[TEST] END suite=%s total=%d passed=%d failed=%d skipped=%d\n", \
               _suite_id, __cap, __case_passed, __case_failed, 0); \
        return __test_stats.failed ? 1 : 0; \
    }

#endif /* TEST_FRAMEWORK_H */
