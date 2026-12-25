/* kernel/selftest/ktest_runner.c — .ktest_cases linker-section dispatcher */
#include <selftest/ktest.h>
#include <stddef.h>
#include <string.h>

_Static_assert(sizeof(struct ktest_case) == 32,
               "struct ktest_case must stay 32 bytes (8-byte aligned) for .ktest_cases");

#ifndef OS01_HOST_TEST
#include <driver/testchan.h>
#include <lib/cpumask.h>
#include <stdio.h>
extern const struct ktest_case __ktest_cases_start[];
extern const struct ktest_case __ktest_cases_end[];
#endif

int ktest_case_matches(const struct ktest_case *tc, enum ktest_phase phase)
{
    if (!tc || !tc->id || !tc->suite)
        return 0;
    if (!tc->fn && !(tc->flags & KTEST_FLAG_LATE_HOOK))
        return 0;
    if (tc->phase != phase)
        return 0;

#if defined(__aarch64__) && !defined(OS01_HOST_TEST)
    if (tc->flags & KTEST_FLAG_X86_ONLY)
        return 0;
#elif defined(__x86_64__) && !defined(OS01_HOST_TEST)
    if (tc->flags & KTEST_FLAG_AARCH64_ONLY)
        return 0;
#endif

#ifndef OS01_HOST_TEST
    if ((tc->flags & KTEST_FLAG_MIN_2CPU) && num_cpus < 2U)
        return 0;
    if ((tc->flags & KTEST_FLAG_GT_8CPU) && num_cpus <= 8U)
        return 0;
#endif

    const char *case_filter = ktest_case_filter();
    const char *suite_filter = ktest_suite_filter();

    if (case_filter) {
        return (strcmp(tc->id, case_filter) == 0) ? 1 : 0;
    }

    if (suite_filter) {
        if (strcmp(suite_filter, "all") == 0)
            return (tc->flags & KTEST_FLAG_DESTRUCTIVE) ? 0 : 1;
        return (strcmp(tc->suite, suite_filter) == 0) ? 1 : 0;
    }

    /* Default (no filter): skip destructive cases */
    if (tc->flags & KTEST_FLAG_DESTRUCTIVE)
        return 0;
    return 1;
}

int ktest_collect_phase(enum ktest_phase phase,
                        const struct ktest_case **out, int max_out)
{
#ifndef OS01_HOST_TEST
    int n = 0;
    for (const struct ktest_case *tc = __ktest_cases_start;
         tc < __ktest_cases_end; tc++) {
        if (!ktest_case_matches(tc, phase))
            continue;
        if (n < max_out)
            out[n++] = tc;
    }
    for (int i = 1; i < n; i++) {
        const struct ktest_case *key = out[i];
        int j = i - 1;
        while (j >= 0 && strcmp(out[j]->id, key->id) > 0) {
            out[j + 1] = out[j];
            j--;
        }
        out[j + 1] = key;
    }
    return n;
#else
    (void)phase;
    (void)out;
    (void)max_out;
    return 0;
#endif
}

int ktest_run_phase(enum ktest_phase phase)
{
#ifndef OS01_HOST_TEST
    static const struct ktest_case *cases[64];
    int n = ktest_collect_phase(phase, cases, 64);
    int failures = 0;
    for (int i = 0; i < n; i++) {
        const struct ktest_case *tc = cases[i];
        if (!tc->fn || (tc->flags & KTEST_FLAG_LATE_HOOK))
            continue;

        char kv[192];
        snprintf(kv, sizeof(kv),
                 "\"suite\":\"%s\",\"id\":\"%s\",\"phase\":%d",
                 tc->suite, tc->id, (int)tc->phase);
        (void)testchan_emit_event("CASE_START", kv);

        int rc = tc->fn();
        if (rc != 0)
            failures++;

        snprintf(kv, sizeof(kv),
                 "\"suite\":\"%s\",\"id\":\"%s\",\"rc\":%d,\"status\":\"%s\"",
                 tc->suite, tc->id, rc, (rc == 0) ? "PASS" : "FAIL");
        (void)testchan_emit_event("CASE_END", kv);
    }
    return failures;
#else
    (void)phase;
    return 0;
#endif
}
