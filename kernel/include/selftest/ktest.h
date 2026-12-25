#ifndef _SELFTEST_KTEST_H
#define _SELFTEST_KTEST_H

#include <stdint.h>

/* Runtime test & fault-injection registry — zero-cost in production builds.
 * No .ko kernel modules or eBPF required. */

enum ktest_phase {
    KTEST_PHASE_PRE_SUBSYS   = 0,
    KTEST_PHASE_POST_DEVICES = 1,
    KTEST_PHASE_POST_SMP     = 2,
};

#define KTEST_FLAG_NONE         0u
#define KTEST_FLAG_DESTRUCTIVE  (1u << 0)
#define KTEST_FLAG_AARCH64_ONLY (1u << 1)
#define KTEST_FLAG_X86_ONLY     (1u << 2)
#define KTEST_FLAG_MIN_2CPU     (1u << 3)
#define KTEST_FLAG_GT_8CPU      (1u << 4)
#define KTEST_FLAG_LATE_HOOK    (1u << 5)

struct ktest_case {
    const char *id;
    const char *suite;
    int (*fn)(void);
    enum ktest_phase phase;
    uint32_t flags;
};

#define KTEST_CASE_NAMED(_suite, _sym, _id_str, _phase, _flags, _fn) \
    static const struct ktest_case __ktest_case_##_sym \
        __attribute__((used, aligned(8), section(".ktest_cases"))) = { \
            .id = (_id_str), \
            .suite = #_suite, \
            .fn = (_fn), \
            .phase = (_phase), \
            .flags = (_flags), \
        }

#define KTEST_CASE_EX(_suite, _id, _phase, _flags, _fn) \
    KTEST_CASE_NAMED(_suite, _id, #_id, _phase, _flags, _fn)

#define KTEST_CASE(_suite, _id, _fn) \
    KTEST_CASE_EX(_suite, _id, KTEST_PHASE_POST_DEVICES, KTEST_FLAG_NONE, _fn)

/* Filter check: returns 1 if tc should execute in the given phase. */
int ktest_case_matches(const struct ktest_case *tc, enum ktest_phase phase);

/* Collect all matching .ktest_cases entries for the given phase into out[]
 * in deterministic lexicographical order by id. Returns count collected. */
int ktest_collect_phase(enum ktest_phase phase,
                        const struct ktest_case **out, int max_out);

/* Execute all matching .ktest_cases entries for the given phase.
 * Returns number of failed cases (0 on full pass). */
int ktest_run_phase(enum ktest_phase phase);

/* Runtime configuration loaded from QEMU fw_cfg (opt/os01/test) or boot_ext. */
int ktest_config_parse(const char *str);
int ktest_config_init_early(const void *bootctx);
int ktest_config_init(void);
void ktest_config_reset(void);

/* Returns 1 if the named fault point is active (matches ktest.fault=<name> or "*"). */
int ktest_fault_active(const char *name);

/* Returns the active fault name (or NULL if none). */
const char *ktest_fault_name(void);

/* Returns 1 if expect_panic was configured for this run. */
int ktest_expect_panic(void);

/* Returns the configured suite selector (or NULL if none). */
const char *ktest_suite_filter(void);

/* Returns the configured case selector (or NULL if none). */
const char *ktest_case_filter(void);

/* Returns the configured parameter string (or NULL if none). */
const char *ktest_param_value(void);

/* Returns 1 if configuration was loaded from early/late fw_cfg or boot_ext. */
int ktest_config_is_loaded(void);

/* KTEST_FAILPOINT(name):
 *   In production builds (!OS01_SELFTEST && !OS01_TEST_FAULT && !OS01_HOST_TEST),
 *   folds to compile-time constant (0) so dead branches are completely eliminated. */
#if defined(OS01_SELFTEST) || defined(OS01_TEST_FAULT) || defined(OS01_HOST_TEST) || \
    defined(X86_SMP_BOOT_TEST) || defined(X86_BOOT_IRQ_TIME_TEST) || \
    defined(BOOT_FAILURE_TEST) || defined(BOOT_CONTRACT_TEST) || \
    defined(BOOT_SERVICES_TEST)
#define KTEST_FAILPOINT(name) ktest_fault_active(name)
#else
#define KTEST_FAILPOINT(name) (0)
#endif

/* Optional fw_cfg backend reader (returns bytes read, or < 0 if absent). */
int arch_fw_cfg_read_file(const char *name, char *buf, uint32_t max_len);

#endif /* _SELFTEST_KTEST_H */
