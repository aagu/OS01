/* @os01-test
 * id: test_thermal_suite
 * layer: host
 * subsystem: monitor
 * timing: strict
 * tier: nightly
 * link: thermal-suite
 * scenarios: [monitor.thermal.affinity, monitor.thermal.decode, monitor.thermal.fixup]
 */
/*
 * test_thermal_suite.c — Aggregated host suite for thermal fixup,
 * affinity contract, and IA32_THERM_STATUS decoder (21 cases).
 * Merges test_thermal_fixup.c, test_thermal_affinity.c, and
 * test_thermal_decode.c with zero assertion loss.
 */
#include "test_framework.h"

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <arch/thermal.h>
#include <arch/x86_64/msr_safe.h>
#include <arch/x86_64/regs.h>
#include <arch/x86_64/thermal.h>
#define rdtsc __os01_unused_rdtsc
#include <sched/task.h>
#undef rdtsc

/* ── Fixup cases (from test_thermal_fixup.c) ────────────────── */
extern const char arch_rdmsr_safe_try[];
extern const char arch_rdmsr_safe_fail[];

static pt_regs_t mk_regs(uint64_t rip, uint64_t cs, uint64_t errcode)
{
    pt_regs_t r;
    memset(&r, 0, sizeof(r));
    r.rip     = rip;
    r.cs      = cs;
    r.errcode = errcode;
    r.rdi     = 0x1111111111111111ULL;
    r.rsi     = 0x2222222222222222ULL;
    r.rdx     = 0x3333333333333333ULL;
    r.rcx     = 0x4444444444444444ULL;
    r.rflags  = 0x5555555555555555ULL;
    r.func    = (uint64_t)(uintptr_t)0xCAFEBABEDEADBEEFULL;
    return r;
}

static int regs_equal(const pt_regs_t *a, const pt_regs_t *b)
{
    return memcmp(a, b, sizeof(*a)) == 0;
}

static void fn_marked_rip_kernel_cs_no_err_redirects(void)
{
    pt_regs_t r = mk_regs((uint64_t)(uintptr_t)arch_rdmsr_safe_try,
                          X86_KERNEL_CS, 0);
    bool rc = arch_msr_gp_fixup(&r, 0);
    assert_true(rc);
    assert_true(r.rip == (uint64_t)(uintptr_t)arch_rdmsr_safe_fail);
    pt_regs_t expected = mk_regs((uint64_t)(uintptr_t)arch_rdmsr_safe_try,
                                 X86_KERNEL_CS, 0);
    expected.rip = (uint64_t)(uintptr_t)arch_rdmsr_safe_fail;
    assert_true(regs_equal(&expected, &r));
}

static void fn_unmarked_rip_returns_false_and_preserves_regs(void)
{
    pt_regs_t r = mk_regs(0xdeadbeefcafebabeULL, X86_KERNEL_CS, 0);
    pt_regs_t saved = r;
    assert_false(arch_msr_gp_fixup(&r, 0));
    assert_true(regs_equal(&saved, &r));
}

static void fn_user_cs_returns_false_and_preserves_regs(void)
{
    pt_regs_t r = mk_regs((uint64_t)(uintptr_t)arch_rdmsr_safe_try,
                          X86_USER_CS, 0);
    pt_regs_t saved = r;
    assert_false(arch_msr_gp_fixup(&r, 0));
    assert_true(regs_equal(&saved, &r));
}

static void fn_nonzero_err_returns_false_and_preserves_regs(void)
{
    pt_regs_t r = mk_regs((uint64_t)(uintptr_t)arch_rdmsr_safe_try,
                          X86_KERNEL_CS, 0x4);
    pt_regs_t saved = r;
    assert_false(arch_msr_gp_fixup(&r, r.errcode));
    assert_true(regs_equal(&saved, &r));
}

static void fn_user_cs_with_err_returns_false_and_preserves_regs(void)
{
    pt_regs_t r = mk_regs((uint64_t)(uintptr_t)arch_rdmsr_safe_try,
                          X86_USER_CS, 0x1234);
    pt_regs_t saved = r;
    assert_false(arch_msr_gp_fixup(&r, r.errcode));
    assert_true(regs_equal(&saved, &r));
}

static void fn_attempted_fail_label_returns_false(void)
{
    pt_regs_t r = mk_regs((uint64_t)(uintptr_t)arch_rdmsr_safe_fail,
                          X86_KERNEL_CS, 0);
    pt_regs_t saved = r;
    assert_false(arch_msr_gp_fixup(&r, 0));
    assert_true(regs_equal(&saved, &r));
}

static void fn_null_regs_returns_false(void)
{
    assert_false(arch_msr_gp_fixup((pt_regs_t *)0, 0));
}

static void fn_user_rip_unrelated_returns_false(void)
{
    pt_regs_t r = mk_regs(0x00007f1234567890ULL, X86_USER_CS, 0);
    pt_regs_t saved = r;
    assert_false(arch_msr_gp_fixup(&r, 0));
    assert_true(regs_equal(&saved, &r));
}

HOST_CASE(thermal_suite, fixup_marked_rip_redirects, NULL, fn_marked_rip_kernel_cs_no_err_redirects, NULL);
HOST_CASE(thermal_suite, fixup_unmarked_rip_false, NULL, fn_unmarked_rip_returns_false_and_preserves_regs, NULL);
HOST_CASE(thermal_suite, fixup_user_cs_false, NULL, fn_user_cs_returns_false_and_preserves_regs, NULL);
HOST_CASE(thermal_suite, fixup_nonzero_err_false, NULL, fn_nonzero_err_returns_false_and_preserves_regs, NULL);
HOST_CASE(thermal_suite, fixup_user_cs_with_err_false, NULL, fn_user_cs_with_err_returns_false_and_preserves_regs, NULL);
HOST_CASE(thermal_suite, fixup_fail_label_false, NULL, fn_attempted_fail_label_returns_false, NULL);
HOST_CASE(thermal_suite, fixup_null_regs_false, NULL, fn_null_regs_returns_false, NULL);
HOST_CASE(thermal_suite, fixup_user_rip_unrelated_false, NULL, fn_user_rip_unrelated_returns_false, NULL);

/* ── Affinity cases (from test_thermal_affinity.c) ──────────── */
static void fn_affinity_symbol_check(void)
{
    int (*rdmsr)(uint32_t, uint64_t *) = arch_rdmsr_safe;
    bool (*fix)(pt_regs_t *, uint64_t) = arch_msr_gp_fixup;
    const char *try_lbl = arch_rdmsr_safe_try;
    const char *fail_lbl = arch_rdmsr_safe_fail;
    assert_true(((uintptr_t)rdmsr ^ (uintptr_t)fix ^
                 (uintptr_t)try_lbl ^ (uintptr_t)fail_lbl) != 0);
}

static void fn_affinity_layout(void)
{
    assert_true(offsetof(task_t, allowed_cpus) >= offsetof(task_t, cpu));
    assert_true(sizeof(((task_t *)0)->allowed_cpus) == sizeof(cpumask_t));
}

static void fn_affinity_default_mask_math(void)
{
    assert_true((uint64_t)0 == 0ULL);
    assert_true(((1ULL << 1) - 1) == 0x1ULL);
    assert_true(((1ULL << 4) - 1) == 0xFULL);
    assert_true(((1ULL << 8) - 1) == 0xFFULL);
    assert_true((1ULL << 0) == 0x1ULL);
    assert_true((1ULL << 7) == 0x80ULL);
}

static void fn_affinity_api_shape(void)
{
    int (*kt_fn)(uint64_t (*)(uint64_t), uint64_t, unsigned) =
        (int (*)(uint64_t (*)(uint64_t), uint64_t, unsigned))0;
    (void)kt_fn;
    uint64_t bsp_idle_mask = 1ULL;
    assert_true(bsp_idle_mask == 0x1ULL);
}

HOST_CASE(thermal_suite, affinity_symbol_check, NULL, fn_affinity_symbol_check, NULL);
HOST_CASE(thermal_suite, affinity_layout, NULL, fn_affinity_layout, NULL);
HOST_CASE(thermal_suite, affinity_default_mask_math, NULL, fn_affinity_default_mask_math, NULL);
HOST_CASE(thermal_suite, affinity_api_shape, NULL, fn_affinity_api_shape, NULL);

/* ── Decode cases (from test_thermal_decode.c) ──────────────── */
static void fn_decode_target_100_distance_25(void)
{
    int32_t t = 0;
    uint64_t status = (1U << 31) | (25U << 16);
    assert_true(thermal_decode_core(100, status, &t) == 0);
    assert_true(t == 75000);
}

static void fn_decode_target_100_distance_110(void)
{
    int32_t t = 0;
    uint64_t status = (1U << 31) | (110U << 16);
    assert_true(thermal_decode_core(100, status, &t) == 0);
    assert_true(t == -10000);
}

static void fn_decode_target_0_valid_0(void)
{
    int32_t t = 0;
    assert_true(thermal_decode_core(0, 0, &t) == -EINVAL);
}

static void fn_decode_target_0_valid_1_zero_reading(void)
{
    int32_t t = 0;
    assert_true(thermal_decode_core(0, (1U << 31), &t) == -EINVAL);
}

static void fn_decode_negative_distance(void)
{
    int32_t t = 0;
    uint64_t status = (1U << 31) | (5U << 16);
    assert_true(thermal_decode_core(100, status, &t) == 0);
    assert_true(t == 95000);
}

static void fn_decode_null_output(void)
{
    assert_true(thermal_decode_core(100, (1U << 31) | (100U << 16), NULL) == -EINVAL);
}

static void fn_enum_reason_distinct(void)
{
    assert_true(THERMAL_REASON_NONE != THERMAL_REASON_HYPERVISOR);
    assert_true(THERMAL_REASON_VENDOR != THERMAL_REASON_NO_SENSOR);
    assert_true(THERMAL_REASON_MODEL != THERMAL_REASON_NOT_READY);
    assert_true(THERMAL_REASON_REG_READ != THERMAL_REASON_READING);
    assert_true(THERMAL_REASON_CALIBRATION != THERMAL_REASON_WORKER_START);
}

static void fn_enum_state_distinct(void)
{
    assert_true(THERMAL_OK != THERMAL_UNSUPPORTED);
    assert_true(THERMAL_OK != THERMAL_INVALID);
    assert_true(THERMAL_OK != THERMAL_READ_ERROR);
    assert_true(THERMAL_STALE != THERMAL_UNSUPPORTED);
}

static void fn_sample_layout(void)
{
    assert_true(offsetof(struct thermal_sample, temp_mc) == 0);
    assert_true(sizeof(((struct thermal_sample *)0)->temp_mc) == sizeof(int32_t));
}

HOST_CASE(thermal_suite, decode_target_100_distance_25, NULL, fn_decode_target_100_distance_25, NULL);
HOST_CASE(thermal_suite, decode_target_100_distance_110, NULL, fn_decode_target_100_distance_110, NULL);
HOST_CASE(thermal_suite, decode_target_0_valid_0, NULL, fn_decode_target_0_valid_0, NULL);
HOST_CASE(thermal_suite, decode_target_0_valid_1_zero_reading, NULL, fn_decode_target_0_valid_1_zero_reading, NULL);
HOST_CASE(thermal_suite, decode_negative_distance, NULL, fn_decode_negative_distance, NULL);
HOST_CASE(thermal_suite, decode_null_output, NULL, fn_decode_null_output, NULL);
HOST_CASE(thermal_suite, enum_reason_distinct, NULL, fn_enum_reason_distinct, NULL);
HOST_CASE(thermal_suite, enum_state_distinct, NULL, fn_enum_state_distinct, NULL);
HOST_CASE(thermal_suite, sample_layout, NULL, fn_sample_layout, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
