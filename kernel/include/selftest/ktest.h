#ifndef _SELFTEST_KTEST_H
#define _SELFTEST_KTEST_H

#include <stdint.h>

/* Runtime test & fault-injection registry — zero-cost in production builds.
 * No .ko kernel modules or eBPF required. */

struct ktest_case {
    const char *id;
    const char *suite;
    int (*fn)(void);
};

#define KTEST_CASE(_suite, _id, _fn) \
    static const struct ktest_case __ktest_case_##_id \
        __attribute__((used, section(".ktest_cases"))) = { \
            .id = #_id, \
            .suite = #_suite, \
            .fn = (_fn), \
        }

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
#if defined(OS01_SELFTEST) || defined(OS01_TEST_FAULT) || defined(OS01_HOST_TEST)
#define KTEST_FAILPOINT(name) ktest_fault_active(name)
#else
#define KTEST_FAILPOINT(name) (0)
#endif

/* Optional fw_cfg backend reader (returns bytes read, or < 0 if absent). */
int arch_fw_cfg_read_file(const char *name, char *buf, uint32_t max_len);

#endif /* _SELFTEST_KTEST_H */
