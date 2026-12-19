/* @os01-test
 * id: test_unwind_x86_suite
 * layer: host
 * subsystem: intr
 * timing: strict
 * tier: pr
 * link: unwind-x86-suite
 * scenarios: [intr.unwind_fixup_x86.unit, intr.unwind_x86_stack.unit]
 */
/* Aggregated x86_64 unwind fixup & stack ownership host suite (4 cases). */
#include <test_framework.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define timeval os01_uapi_timeval
#define timespec os01_uapi_timespec
#include <percpu/percpu.h>
#include <sched/task.h>
#undef timeval
#undef timespec

#include <arch/regs.h>
#include <arch/unwind.h>
#include <arch/x86_64/unwind.h>
#include <arch/x86_64/tss.h>
#include "../mock/test_cpu_capacity.h"

static percpu_t mock_percpu_data[TEST_MAX_CPUS];
percpu_t *percpu_data = mock_percpu_data;
uint32_t percpu_table_capacity(void) { return TEST_MAX_CPUS; }
unsigned int TSS64_Table[26] __attribute__((aligned(16)));
struct tss_struct init_tss;
static struct x86_ap_boot_state ap_state;
static uint64_t mock_bsp_gdt[X86_AP_TSS_INDEX];
union task_union init_task_union __attribute__((aligned(32768)));

extern const char x86_unwind_load_next_fp[];
extern const char x86_unwind_load_ret_pc[];
extern const char x86_unwind_load_fail[];

bool x86_unwind_load_pair(uintptr_t addr, struct unwind_frame *out)
{
    (void)addr;
    (void)out;
    return false;
}

__asm__(
    ".section .rodata\n"
    ".globl x86_unwind_load_next_fp\n"
    "x86_unwind_load_next_fp:\n"
    "    .space 8\n"
    ".globl x86_unwind_load_ret_pc\n"
    "x86_unwind_load_ret_pc:\n"
    "    .space 8\n"
    ".globl x86_unwind_load_fail\n"
    "x86_unwind_load_fail:\n"
    "    .space 8\n"
);

/* ── Fixup cases (from test_unwind_fixup_x86.c) ── */
static struct pt_regs make_regs(uint64_t cs, uint64_t rip, uint64_t rdi)
{
    struct pt_regs r;
    memset(&r, 0x5a, sizeof(r));
    r.cs = cs;
    r.rip = rip;
    r.rdi = rdi;
    return r;
}

static bool only_rip_changed(const struct pt_regs *before,
                             const struct pt_regs *after,
                             uint64_t expected_rip)
{
    struct pt_regs expected = *before;
    expected.rip = expected_rip;
    return memcmp(&expected, after, sizeof(expected)) == 0;
}

static void fn_fixup_accepts_cpl0_read_pf_both_loads(void)
{
    const uintptr_t fp = UINT64_C(0xffff800012345670);
    const uint64_t fail_pc = (uint64_t)(uintptr_t)x86_unwind_load_fail;

    struct pt_regs r1 = make_regs(0x08, (uint64_t)(uintptr_t)x86_unwind_load_next_fp, fp);
    struct pt_regs b1 = r1;
    assert_true(x86_unwind_fixup(&r1, 0, fp));
    assert_true(only_rip_changed(&b1, &r1, fail_pc));

    struct pt_regs r2 = make_regs(0x08, (uint64_t)(uintptr_t)x86_unwind_load_next_fp, fp);
    struct pt_regs b2 = r2;
    assert_true(x86_unwind_fixup(&r2, 1, fp));
    assert_true(only_rip_changed(&b2, &r2, fail_pc));

    struct pt_regs r3 = make_regs(0x08, (uint64_t)(uintptr_t)x86_unwind_load_ret_pc, fp);
    struct pt_regs b3 = r3;
    assert_true(x86_unwind_fixup(&r3, 0, fp + 8));
    assert_true(only_rip_changed(&b3, &r3, fail_pc));

    struct pt_regs r4 = make_regs(0x08, (uint64_t)(uintptr_t)x86_unwind_load_ret_pc, fp);
    struct pt_regs b4 = r4;
    assert_true(x86_unwind_fixup(&r4, 1, fp + 8));
    assert_true(only_rip_changed(&b4, &r4, fail_pc));
}

static void fn_fixup_rejects_non_matching_faults(void)
{
    const uintptr_t fp = UINT64_C(0xffff800012345670);
    const uint64_t pc0 = (uint64_t)(uintptr_t)x86_unwind_load_next_fp;
    const uint64_t pc1 = (uint64_t)(uintptr_t)x86_unwind_load_ret_pc;

    struct pt_regs r_cpl = make_regs(0x1b, pc0, fp);
    struct pt_regs b_cpl = r_cpl;
    assert_false(x86_unwind_fixup(&r_cpl, 0, fp));
    assert_eq(0, memcmp(&b_cpl, &r_cpl, sizeof(r_cpl)));

    static const uint64_t bad_errs[] = { 0x2, 0x4, 0x8, 0x10, 0x20, 0x3 };
    for (size_t i = 0; i < sizeof(bad_errs) / sizeof(bad_errs[0]); i++) {
        struct pt_regs r = make_regs(0x08, pc0, fp);
        struct pt_regs b = r;
        assert_false(x86_unwind_fixup(&r, bad_errs[i], fp));
        assert_eq(0, memcmp(&b, &r, sizeof(r)));
    }

    struct pt_regs r_addr0 = make_regs(0x08, pc0, fp);
    struct pt_regs b_addr0 = r_addr0;
    assert_false(x86_unwind_fixup(&r_addr0, 0, fp + 8));
    assert_eq(0, memcmp(&b_addr0, &r_addr0, sizeof(r_addr0)));

    struct pt_regs r_addr1 = make_regs(0x08, pc1, fp);
    struct pt_regs b_addr1 = r_addr1;
    assert_false(x86_unwind_fixup(&r_addr1, 0, fp));
    assert_eq(0, memcmp(&b_addr1, &r_addr1, sizeof(r_addr1)));

    struct pt_regs r_rip = make_regs(0x08, pc0 + 4, fp);
    struct pt_regs b_rip = r_rip;
    assert_false(x86_unwind_fixup(&r_rip, 0, fp));
    assert_eq(0, memcmp(&b_rip, &r_rip, sizeof(r_rip)));

    const uint64_t near_max = UINT64_MAX - 3;
    struct pt_regs r_ovf = make_regs(0x08, pc1, near_max);
    struct pt_regs b_ovf = r_ovf;
    assert_false(x86_unwind_fixup(&r_ovf, 0, (uintptr_t)(near_max + 8)));
    assert_eq(0, memcmp(&b_ovf, &r_ovf, sizeof(r_ovf)));
}

/* ── Stack ownership cases (from test_unwind_x86_stack.c) ── */
static void reset_fixtures(void)
{
    memset(mock_percpu_data, 0, sizeof(mock_percpu_data));
    percpu_data = mock_percpu_data;
    memset(TSS64_Table, 0, sizeof(TSS64_Table));
    memset(&init_tss, 0, sizeof(init_tss));
    memset(&ap_state, 0, sizeof(ap_state));
    memset(mock_bsp_gdt, 0, sizeof(mock_bsp_gdt));
    x86_ap_boot_state_build(&ap_state, 1, mock_bsp_gdt, &init_tss);
    memset(&init_task_union, 0, sizeof(init_task_union));
}

static void fn_x86_bsp_unpublished_and_ap_unpublished(void)
{
    reset_fixtures();
    struct pt_regs regs;
    memset(&regs, 0, sizeof(regs));
    regs.cs = 0x08;
    regs.rip = UINT64_C(0xffff800000101234);
    regs.rsp = (uint64_t)(uintptr_t)&init_task_union + STACK_SIZE - 0x100;
    regs.rbp = regs.rsp + 0x20;

    struct unwind_cursor c;
    x86_unwind_init_with_gs(&c, &regs, true, (uintptr_t)&percpu_data[0]);
    assert_true(c.kernel_origin);
    assert_true(c.stack_low < c.stack_high);
    assert_eq((uintptr_t)&init_task_union + STACK_SIZE, c.stack_high);

    x86_unwind_init_with_gs(&c, &regs, true, (uintptr_t)&percpu_data[1]);
    assert_true(c.kernel_origin);
    assert_eq(c.stack_low, c.stack_high);

    x86_unwind_init_with_gs(&c, &regs, true, (uintptr_t)&percpu_data[0] + 8);
    assert_eq(c.stack_low, c.stack_high);
    x86_unwind_init_with_gs(&c, &regs, true, 0);
    assert_eq(c.stack_low, c.stack_high);
}

static void fn_x86_published_ap_and_ist_and_invalid_tss(void)
{
    reset_fixtures();
    const uint64_t ap_rsp0 = UINT64_C(0xffff800020008000);
    percpu_data[1].cpu_id = 1;
    percpu_data[1].tss = &ap_state.tss;
    percpu_data[1].tss_hw = &ap_state.tss;
    ap_state.tss.rsp0 = ap_rsp0;
    __atomic_store_n(&percpu_data[1].online, 1, __ATOMIC_RELEASE);

    struct pt_regs regs;
    memset(&regs, 0, sizeof(regs));
    regs.cs = 0x08;
    regs.rip = UINT64_C(0xffff800000105555);
    regs.rsp = ap_rsp0 - 0x400;
    regs.rbp = ap_rsp0 - 0x300;

    struct unwind_cursor c;
    x86_unwind_init_with_gs(&c, &regs, true, (uintptr_t)&percpu_data[1]);
    assert_true(c.kernel_origin);
    assert_true(c.stack_low < c.stack_high);
    assert_eq((uintptr_t)ap_rsp0, c.stack_high);

    regs.rsp = (uint64_t)(uintptr_t)&init_task_union + STACK_SIZE - 0x100;
    x86_unwind_init_with_gs(&c, &regs, true, (uintptr_t)&percpu_data[1]);
    assert_eq(c.stack_low, c.stack_high);

    regs.rsp = ap_rsp0 - 0x400;
    percpu_data[1].tss_hw = TSS64_Table;
    x86_unwind_init_with_gs(&c, &regs, true, (uintptr_t)&percpu_data[1]);
    assert_eq(c.stack_low, c.stack_high);

    percpu_data[1].tss_hw = NULL;
    x86_unwind_init_with_gs(&c, &regs, true, (uintptr_t)&percpu_data[1]);
    assert_eq(c.stack_low, c.stack_high);

    percpu_data[1].tss_hw = &ap_state.tss;
    ap_state.tss.rsp0 = ap_rsp0 + 16;
    x86_unwind_init_with_gs(&c, &regs, true, (uintptr_t)&percpu_data[1]);
    assert_eq(c.stack_low, c.stack_high);
}

HOST_CASE(unwind_x86_suite, fixup_accepts_cpl0_read_pf_both_loads, NULL, fn_fixup_accepts_cpl0_read_pf_both_loads, NULL);
HOST_CASE(unwind_x86_suite, fixup_rejects_non_matching_faults, NULL, fn_fixup_rejects_non_matching_faults, NULL);
HOST_CASE(unwind_x86_suite, x86_bsp_unpublished_and_ap_unpublished, NULL, fn_x86_bsp_unpublished_and_ap_unpublished, NULL);
HOST_CASE(unwind_x86_suite, x86_published_ap_and_ist_and_invalid_tss, NULL, fn_x86_published_ap_and_ist_and_invalid_tss, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
