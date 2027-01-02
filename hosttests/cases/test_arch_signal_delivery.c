/* @os01-test
 * id: test_arch_signal_delivery
 * layer: host
 * subsystem: intr
 * timing: strict
 * tier: nightly
 * link: arch-signal-delivery
 * framework: none
 * isolation: none
 * scenarios: [intr.signal.delivery_cpl]
 */
/*
 * test/cases/test_arch_signal_delivery.c — x86_64 signal delivery CPL gate,
 * 720-byte sigframe FPU save/restore, and two-stage sigreturn validation.
 *
 * The PRODUCTION translation units (kernel/arch/x86_64/intr/trap.c and
 * kernel/arch/x86_64/intr/syscall_frame.c) are linked directly into this
 * binary, so every contract is observed by RUNNING arch_do_signal_delivery()
 * and arch_syscall_sigreturn() on the host x86_64 CPU:
 *
 *   - CPL0/CPL3/NULL frame gates for fatal and default-ignored signals;
 *   - truncated user-copy and OOM rollback without touching regs/pending;
 *   - 720-byte sigframe layout (GPR@0, blocked@0xc0, fp[512]@0xd0 16B-aligned);
 *   - full x87/SSE round-trip: delivery saves live XMM12..XMM15, MXCSR, and
 *     FCW into sigframe.fp, handler poisons them, sigreturn restores every bit;
 *   - two-stage sigreturn: forged kernel CS in a short 200-byte frame returns
 *     -EINVAL before touching the FP tail; FP-tail copy failure returns -EFAULT
 *     with zero partial restore of GPRs, blocked, or FP state;
 *   - forged reserved MXCSR bits (0xFFFFFFFF) are sanitized before fxrstor64
 *     so ring-0 sigreturn can never #GP.
 */
#include "test_framework.h"
#include "arch_signal_delivery_stubs.h"

#include <sched/task.h>
#include <arch/x86_64/fpu.h>
#include <arch/x86_64/regs.h>
#include <uapi/time.h>
#include <uapi/syscall.h>
#include <sched/signal.h>
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* Production entry points under test. */
int arch_do_signal_delivery(pt_regs_t *regs);
int64_t arch_syscall_sigreturn(void *arch_frame);

/* A ring0 code selector: RPL 0 with the kernel code segment. */
#define CS_RING0 0x08ULL
/* A ring3 code selector: RPL 3 with the user code segment. */
#define CS_RING3 0x2bULL

static task_t g_task;
static pt_regs_t g_regs;

static void reset_fixture(void)
{
    memset(&g_task, 0, sizeof(g_task));
    memset(&g_regs, 0, sizeof(g_regs));
    g_task.pid = 42;                 /* not PID 1: PID 1 only clears */
    g_task.signal = (int64_t)(1ULL << (SIGTERM - 1));
    g_task.sighand[SIGTERM].sa_handler = (void (*)(int))SIG_DFL;
    g_task.blocked = 0;
    /* No IF bit: the CPL3 delivery path restores it with a privileged
     * sti, which a user-space host process may not execute. */
    g_regs.rflags = 0;
    host_test_current = &g_task;
    arch_signal_exit_calls = 0;
    arch_signal_exit_status = 0;
    arch_signal_stubs_reset();
}

static void populate_sample_user_regs(pt_regs_t *r)
{
    r->cs = CS_RING3;
    r->ss = 0x33ULL;
    r->ds = 0x33ULL;
    r->es = 0x33ULL;
    r->rflags = 0x202ULL;
    r->rip = 0x401000ULL;
    r->rsp = 0x7FFFFFFFE000ULL;
    r->rax = 0x1111111111111111ULL;
    r->rbx = 0x2222222222222222ULL;
    r->rcx = 0x3333333333333333ULL;
    r->rdx = 0x4444444444444444ULL;
    r->rsi = 0x5555555555555555ULL;
    r->rdi = 0x6666666666666666ULL;
    r->rbp = 0x7777777777777777ULL;
    r->r8  = 0x8888888888888888ULL;
    r->r9  = 0x9999999999999999ULL;
    r->r10 = 0xAAAAAAAAAAAAAAAAULL;
    r->r11 = 0xBBBBBBBBBBBBBBBBULL;
    r->r12 = 0xCCCCCCCCCCCCCCCCULL;
    r->r13 = 0xDDDDDDDDDDDDDDDDULL;
    r->r14 = 0xEEEEEEEEEEEEEEEEULL;
    r->r15 = 0xFFFFFFFFFFFFFFFFULL;
}

static uint32_t read_mxcsr(void)
{
    uint32_t v = 0;
    __asm__ __volatile__("stmxcsr %0" : "=m"(v));
    return v;
}

static void write_mxcsr(uint32_t v)
{
    __asm__ __volatile__("ldmxcsr %0" :: "m"(v) : "memory");
}

static uint16_t read_fcw(void)
{
    uint16_t v = 0;
    __asm__ __volatile__("fnstcw %0" : "=m"(v));
    return v;
}

static void write_fcw(uint16_t v)
{
    __asm__ __volatile__("fldcw %0" :: "m"(v) : "memory");
}

static void load_xmm12_15(const uint64_t vals[8])
{
    __asm__ __volatile__(
        "movdqu   0(%0), %%xmm12\n\t"
        "movdqu  16(%0), %%xmm13\n\t"
        "movdqu  32(%0), %%xmm14\n\t"
        "movdqu  48(%0), %%xmm15\n\t"
        :: "r"(vals) : "xmm12", "xmm13", "xmm14", "xmm15", "memory");
}

static void store_xmm12_15(uint64_t vals[8])
{
    __asm__ __volatile__(
        "movdqu %%xmm12,  0(%0)\n\t"
        "movdqu %%xmm13, 16(%0)\n\t"
        "movdqu %%xmm14, 32(%0)\n\t"
        "movdqu %%xmm15, 48(%0)\n\t"
        :: "r"(vals) : "memory");
}

static void test_cpl0_frame_keeps_the_signal_pending(void)
{
    TEST_SUITE("arch_do_signal_delivery — a CPL0 frame keeps the signal pending");
    reset_fixture();
    g_regs.cs = CS_RING0;
    int rc = arch_do_signal_delivery(&g_regs);
    assert_eq(0, arch_signal_exit_calls);
    assert_eq((int64_t)(1ULL << (SIGTERM - 1)), (int64_t)g_task.signal);
    assert_eq(0, rc);
}

static void test_cpl3_frame_delivers_the_fatal_signal(void)
{
    TEST_SUITE("arch_do_signal_delivery — a CPL3 frame delivers the fatal signal");
    reset_fixture();
    g_regs.cs = CS_RING3;
    if (setjmp(arch_signal_exit_jmp) == 0) {
        arch_do_signal_delivery(&g_regs);
        assert_true(0);
    }
    assert_eq(1, arch_signal_exit_calls);
    assert_eq(SIGTERM, (int)arch_signal_exit_status);
}

static void test_cpl0_frame_with_no_pending_signal_is_a_noop(void)
{
    TEST_SUITE("arch_do_signal_delivery — a CPL0 frame without a pending signal does nothing");
    reset_fixture();
    g_task.signal = 0;
    g_regs.cs = CS_RING0;
    int rc = arch_do_signal_delivery(&g_regs);
    assert_eq(0, arch_signal_exit_calls);
    assert_eq(0, rc);
}

static void test_null_frame_keeps_a_fatal_signal_pending(void)
{
    TEST_SUITE("arch_do_signal_delivery — a NULL frame keeps a fatal signal pending");
    reset_fixture();
    int rc = arch_do_signal_delivery(NULL);
    assert_eq(0, arch_signal_exit_calls);
    assert_eq((int64_t)(1ULL << (SIGTERM - 1)), (int64_t)g_task.signal);
    assert_eq(0, rc);
}

static void test_null_frame_clears_a_default_ignored_signal(void)
{
    TEST_SUITE("arch_do_signal_delivery — a NULL frame clears a default-ignored signal");
    reset_fixture();
    g_task.signal = (int64_t)(1ULL << (SIGCHLD - 1));
    g_task.sighand[SIGCHLD].sa_handler = (void (*)(int))SIG_DFL;
    int rc = arch_do_signal_delivery(NULL);
    assert_eq(0, arch_signal_exit_calls);
    assert_eq(0, (int64_t)g_task.signal);
    assert_eq(0, rc);
}

static void test_null_frame_clears_a_fatal_signal_for_pid1(void)
{
    TEST_SUITE("arch_do_signal_delivery — a NULL frame clears a fatal signal for PID 1");
    reset_fixture();
    g_task.pid = 1;
    int rc = arch_do_signal_delivery(NULL);
    assert_eq(0, arch_signal_exit_calls);
    assert_eq(0, (int64_t)g_task.signal);
    assert_eq(0, rc);
}

static void test_frame_segment_failure_keeps_signal_pending_and_regs_intact(void)
{
    TEST_SUITE("arch_do_signal_delivery — a failing frame segment keeps the signal pending and regs intact");
    reset_fixture();

    static const uint64_t restorer = 0x7FFFF7A0BEEF1234ULL;
    g_task.signal = (int64_t)(1ULL << (SIGUSR1 - 1));
    g_task.sighand[SIGUSR1].sa_handler = (void (*)(int))(uintptr_t)0x400100ULL;
    g_task.sighand[SIGUSR1].sa_restorer = (void (*)(void))(uintptr_t)restorer;
    g_task.sighand[SIGUSR1].sa_mask = 0;
    g_task.sighand[SIGUSR1].sa_flags = 0;
    g_task.blocked = 0;

    populate_sample_user_regs(&g_regs);

    /* 第一段 restorer 成功，第二段 frame 的替身返回 -ENOMEM。 */
    arch_signal_range_ok = true;
    arch_signal_copy_fail_at = 2;
    arch_signal_copy_fail_rc = -ENOMEM;

    pt_regs_t before = g_regs;
    int rc = arch_do_signal_delivery(&g_regs);

    assert_eq(0, rc);
    assert_eq(0, arch_signal_exit_calls);
    assert_eq((int64_t)(1ULL << (SIGUSR1 - 1)), (int64_t)g_task.signal);
    assert_eq(0ULL, (uint64_t)g_task.blocked);
    assert_eq(0, memcmp(&before, &g_regs, sizeof(before)));
    assert_eq(1, arch_signal_range_calls);
    assert_eq(2, arch_signal_copy_calls);
    assert_eq(8, (int)arch_signal_copy_len[0]);
    assert_eq(0, memcmp(arch_signal_copy_bytes[0], &restorer, 8));
    assert_eq(0, (int)arch_signal_copy_len[1]);
    assert_eq(arch_signal_copy_dst[0] + 8, arch_signal_copy_dst[1]);
    assert_eq(arch_signal_kmalloc_calls, arch_signal_kfree_calls);
}

static void test_delivery_kmalloc_failure_keeps_signal_pending(void)
{
    TEST_SUITE("arch_do_signal_delivery — kmalloc failure keeps signal pending and regs intact");
    reset_fixture();

    g_task.signal = (int64_t)(1ULL << (SIGUSR1 - 1));
    g_task.sighand[SIGUSR1].sa_handler = (void (*)(int))(uintptr_t)0x400100ULL;
    g_task.sighand[SIGUSR1].sa_restorer = (void (*)(void))(uintptr_t)0x400200ULL;
    populate_sample_user_regs(&g_regs);

    arch_signal_range_ok = true;
    arch_signal_kmalloc_fail = true;

    pt_regs_t before = g_regs;
    int rc = arch_do_signal_delivery(&g_regs);

    assert_eq(0, rc);
    assert_eq((int64_t)(1ULL << (SIGUSR1 - 1)), (int64_t)g_task.signal);
    assert_eq(0, memcmp(&before, &g_regs, sizeof(before)));
    assert_eq(0, arch_signal_copy_calls);
    assert_eq(1, arch_signal_kmalloc_calls);
    assert_eq(0, arch_signal_kfree_calls);
}

static void test_sigframe_fpu_roundtrip(void)
{
    TEST_SUITE("x86_64 sigframe FPU — delivery saves and sigreturn restores XMM12..15, MXCSR, FCW");
    reset_fixture();

    static const uint64_t restorer = 0x400900ULL;
    static const uint64_t handler  = 0x400800ULL;
    g_task.signal = (int64_t)(1ULL << (SIGUSR1 - 1));
    g_task.sighand[SIGUSR1].sa_handler = (void (*)(int))(uintptr_t)handler;
    g_task.sighand[SIGUSR1].sa_restorer = (void (*)(void))(uintptr_t)restorer;
    g_task.sighand[SIGUSR1].sa_mask = (1ULL << (SIGUSR2 - 1));
    g_task.blocked = (1ULL << (SIGHUP - 1));

    populate_sample_user_regs(&g_regs);
    pt_regs_t orig_regs = g_regs;
    arch_signal_range_ok = true;

    const uint32_t orig_host_mxcsr = read_mxcsr();
    const uint16_t orig_host_fcw   = read_fcw();

    const uint64_t want_xmm[8] = {
        0x1122334455667788ULL, 0x99AABBCCDDEEFF00ULL,
        0x0123456789ABCDEFULL, 0xFEDCBA9876543210ULL,
        0xCAFEBABEDEADBEEFULL, 0x0F1E2D3C4B5A6978ULL,
        0xA5A5A5A55A5A5A5AULL, 0x3C3C3C3CC3C3C3C3ULL,
    };
    const uint64_t poison_xmm[8] = {
        0xDEAD0001DEAD0002ULL, 0xDEAD0003DEAD0004ULL,
        0xDEAD0005DEAD0006ULL, 0xDEAD0007DEAD0008ULL,
        0xDEAD0009DEAD000AULL, 0xDEAD000BDEAD000CULL,
        0xDEAD000DDEAD000EULL, 0xDEAD000FDEAD0010ULL,
    };
    /* Non-default rounding mode (round-down = 0x2000) + masked exceptions (0x1F80) */
    const uint32_t want_mxcsr   = 0x3F80u;
    const uint32_t poison_mxcsr = 0x5F80u; /* round-up */
    /* Non-default x87 precision (53-bit = 0x027F) vs default 0x037F */
    const uint16_t want_fcw     = 0x027Fu;
    const uint16_t poison_fcw   = 0x037Fu;

    load_xmm12_15(want_xmm);
    write_mxcsr(want_mxcsr);
    write_fcw(want_fcw);

    int rc = arch_do_signal_delivery(&g_regs);
    assert_eq(1, rc);
    assert_eq(2, arch_signal_copy_calls);
    assert_eq(8, (int)arch_signal_copy_len[0]);
    assert_eq(sizeof(struct sigframe), arch_signal_copy_len[1]);
    /* SysV ABI: handler RSP % 16 == 8, so sigframe at RSP+8 is 16-byte aligned. */
    assert_eq(8ULL, g_regs.rsp & 15ULL);
    assert_eq(0ULL, (g_regs.rsp + 8ULL) & 15ULL);
    assert_eq(handler, g_regs.rip);
    assert_eq((uint64_t)SIGUSR1, g_regs.rdi);
    assert_eq(0ULL, (uint64_t)g_task.signal);
    assert_eq((1ULL << (SIGHUP - 1)) | (1ULL << (SIGUSR1 - 1)) | (1ULL << (SIGUSR2 - 1)),
              (uint64_t)g_task.blocked);

    /* Simulate handler clobbering XMM12..15, MXCSR, and FCW. */
    load_xmm12_15(poison_xmm);
    write_mxcsr(poison_mxcsr);
    write_fcw(poison_fcw);

    /* Stage the captured 720-byte sigframe as the user-stack frame for sigreturn. */
    struct sigframe user_frame;
    memcpy(&user_frame, arch_signal_copy_bytes[1], sizeof(user_frame));
    g_regs.rsp = (uint64_t)(uintptr_t)&user_frame;

    int64_t sret = arch_syscall_sigreturn(&g_regs);
    uint64_t got_xmm[8] = {0};
    store_xmm12_15(got_xmm);
    uint32_t got_mxcsr = read_mxcsr();
    uint16_t got_fcw   = read_fcw();

    /* Restore host default FP control words before assertions. */
    write_mxcsr(orig_host_mxcsr);
    write_fcw(orig_host_fcw);

    assert_eq(0LL, (long long)sret);
    assert_eq(0, memcmp(want_xmm, got_xmm, sizeof(want_xmm)));
    assert_eq(want_mxcsr, got_mxcsr);
    assert_eq(want_fcw, got_fcw);
    assert_eq((1ULL << (SIGHUP - 1)), (uint64_t)g_task.blocked);
    assert_eq(orig_regs.rip, g_regs.rip);
    assert_eq(orig_regs.rsp, g_regs.rsp);
    assert_eq(orig_regs.rax, g_regs.rax);
    assert_eq(orig_regs.r15, g_regs.r15);
    assert_eq(arch_signal_kmalloc_calls, arch_signal_kfree_calls);
}

static void test_sigreturn_forged_cs_returns_einval_before_fp_copy(void)
{
    TEST_SUITE("arch_syscall_sigreturn — forged kernel CS in 200B frame returns -EINVAL before FP copy");
    reset_fixture();

    /* Only 200 bytes (GPR + iretq + blocked), matching existing user test bad_frame[25]. */
    uint8_t short_frame[offsetof(struct sigframe, reserved)];
    memset(short_frame, 0, sizeof(short_frame));
    populate_sample_user_regs(&g_regs);
    g_regs.rsp = (uint64_t)(uintptr_t)short_frame;
    g_task.blocked = 0x55ULL;

    /* Allow stage 1 range check, fail stage 2 range check if it is ever reached. */
    arch_signal_range_ok = true;
    arch_signal_range_fail_at = 2;

    pt_regs_t before = g_regs;
    int64_t rc = arch_syscall_sigreturn(&g_regs);

    assert_eq((long long)-EINVAL, (long long)rc);
    assert_eq(1, arch_signal_range_calls);
    assert_eq(1, arch_signal_from_calls);
    assert_eq(0, memcmp(&before, &g_regs, sizeof(before)));
    assert_eq(0x55ULL, (uint64_t)g_task.blocked);
    assert_eq(arch_signal_kmalloc_calls, arch_signal_kfree_calls);
}

static void test_sigreturn_fp_copy_fault_leaves_state_untouched(void)
{
    TEST_SUITE("arch_syscall_sigreturn — FP tail copy failure returns -EFAULT with no partial restore");
    reset_fixture();

    struct sigframe valid_frame;
    memset(&valid_frame, 0, sizeof(valid_frame));
    valid_frame.cs = CS_RING3;
    valid_frame.ss = 0x33ULL;
    valid_frame.rip = 0x500000ULL;
    valid_frame.rax = 0xABCDEFULL;
    valid_frame.blocked = 0xAAULL;

    populate_sample_user_regs(&g_regs);
    g_regs.rsp = (uint64_t)(uintptr_t)&valid_frame;
    g_task.blocked = 0x11ULL;

    arch_signal_range_ok = true;
    arch_signal_from_fail_at = 2; /* Stage 1 succeeds, stage 2 (FP) faults */
    arch_signal_from_fail_rc = -EFAULT;

    pt_regs_t before = g_regs;
    int64_t rc = arch_syscall_sigreturn(&g_regs);

    assert_eq((long long)-EFAULT, (long long)rc);
    assert_eq(2, arch_signal_from_calls);
    assert_eq(0, memcmp(&before, &g_regs, sizeof(before)));
    assert_eq(0x11ULL, (uint64_t)g_task.blocked);
    assert_eq(arch_signal_kmalloc_calls, arch_signal_kfree_calls);
}

static void test_sigreturn_sanitizes_forged_mxcsr_reserved_bits(void)
{
    TEST_SUITE("arch_syscall_sigreturn — forged reserved MXCSR bits are masked off (no #GP)");
    reset_fixture();

    const uint32_t orig_host_mxcsr = read_mxcsr();
    const uint16_t orig_host_fcw   = read_fcw();

    struct sigframe forged;
    memset(&forged, 0, sizeof(forged));
    x86_fpu_save(forged.fp);
    forged.cs = CS_RING3;
    forged.ss = 0x33ULL;
    forged.rip = 0x401234ULL;
    forged.rsp = 0x7FFFFFFFD000ULL;
    forged.rflags = 0x202ULL;
    forged.blocked = (1ULL << (SIGKILL - 1)) | (1ULL << (SIGSTOP - 1)) | (1ULL << (SIGUSR1 - 1));

    /* Forge MXCSR with ALL bits set (including reserved bits 16..31). */
    uint32_t bad_mxcsr = 0xFFFFFFFFu;
    memcpy(forged.fp + X86_FXSAVE_MXCSR_OFFSET, &bad_mxcsr, sizeof(bad_mxcsr));

    populate_sample_user_regs(&g_regs);
    g_regs.rsp = (uint64_t)(uintptr_t)&forged;
    arch_signal_range_ok = true;

    int64_t rc = arch_syscall_sigreturn(&g_regs);
    uint32_t restored_mxcsr = read_mxcsr();

    write_mxcsr(orig_host_mxcsr);
    write_fcw(orig_host_fcw);

    assert_eq(0LL, (long long)rc);
    /* The #GP contract is "restored ⊆ hardware MXCSR_MASK", not "high 16
     * bits are zero": the mask itself is vendor-dependent (AMD reports
     * 0x0002FFFF with writable bit 17; QEMU/TCG reports 0x0000FFBF), so
     * assert against the probed mask — any bit the CPU would reject on
     * this host must be stripped, and exactly the writable subset of the
     * forged 0xFFFFFFFF survives. */
    static uint8_t __attribute__((aligned(16))) probe_scratch[X86_FXSAVE_SIZE];
    const uint32_t mxcsr_mask = x86_fpu_probe_mxcsr_mask(probe_scratch);
    assert_eq(0u, restored_mxcsr & ~mxcsr_mask);
    assert_eq(0xFFFFFFFFu & mxcsr_mask, restored_mxcsr);
    /* SIGKILL and SIGSTOP must be stripped from restored blocked mask. */
    assert_eq((1ULL << (SIGUSR1 - 1)), (uint64_t)g_task.blocked);
    assert_eq(arch_signal_kmalloc_calls, arch_signal_kfree_calls);
}

/* ── Test list ─────────────────────────────────────────────── */

HOST_CASE(arch_signal_delivery, test_cpl0_frame_keeps_the_signal_pending, reset_fixture, test_cpl0_frame_keeps_the_signal_pending, NULL);
HOST_CASE(arch_signal_delivery, test_cpl3_frame_delivers_the_fatal_signal, reset_fixture, test_cpl3_frame_delivers_the_fatal_signal, NULL);
HOST_CASE(arch_signal_delivery, test_cpl0_frame_with_no_pending_signal_is_a_noop, reset_fixture, test_cpl0_frame_with_no_pending_signal_is_a_noop, NULL);
HOST_CASE(arch_signal_delivery, test_null_frame_keeps_a_fatal_signal_pending, reset_fixture, test_null_frame_keeps_a_fatal_signal_pending, NULL);
HOST_CASE(arch_signal_delivery, test_null_frame_clears_a_default_ignored_signal, reset_fixture, test_null_frame_clears_a_default_ignored_signal, NULL);
HOST_CASE(arch_signal_delivery, test_null_frame_clears_a_fatal_signal_for_pid1, reset_fixture, test_null_frame_clears_a_fatal_signal_for_pid1, NULL);
HOST_CASE(arch_signal_delivery, test_frame_segment_failure_keeps_signal_pending_and_regs_intact, reset_fixture, test_frame_segment_failure_keeps_signal_pending_and_regs_intact, NULL);
HOST_CASE(arch_signal_delivery, test_delivery_kmalloc_failure_keeps_signal_pending, reset_fixture, test_delivery_kmalloc_failure_keeps_signal_pending, NULL);
HOST_CASE(arch_signal_delivery, test_sigframe_fpu_roundtrip, reset_fixture, test_sigframe_fpu_roundtrip, NULL);
HOST_CASE(arch_signal_delivery, test_sigreturn_forged_cs_returns_einval_before_fp_copy, reset_fixture, test_sigreturn_forged_cs_returns_einval_before_fp_copy, NULL);
HOST_CASE(arch_signal_delivery, test_sigreturn_fp_copy_fault_leaves_state_untouched, reset_fixture, test_sigreturn_fp_copy_fault_leaves_state_untouched, NULL);
HOST_CASE(arch_signal_delivery, test_sigreturn_sanitizes_forged_mxcsr_reserved_bits, reset_fixture, test_sigreturn_sanitizes_forged_mxcsr_reserved_bits, NULL);


static void test_sa_siginfo_delivery_and_sigreturn(void)
{
    TEST_SUITE("arch_do_signal_delivery — SA_SIGINFO pushes 128B siginfo_t and sets rsi/rdx");
    reset_fixture();
    populate_sample_user_regs(&g_regs);
    arch_signal_range_ok = true;

    int rtsig = SIGRTMIN_KERNEL + 2;
    g_task.sighand[rtsig].sa_handler = (void (*)(int))0x405000ULL;
    g_task.sighand[rtsig].sa_restorer = (void (*)(void))0x406000ULL;
    g_task.sighand[rtsig].sa_flags = SA_SIGINFO;
    g_task.sigq[0].used = 1;
    g_task.sigq[0].sig = (uint8_t)rtsig;
    g_task.sigq[0].si_code = SI_QUEUE;
    g_task.sigq[0].sender_pid = 321;
    g_task.sigq[0].sender_uid = 0;
    g_task.sigq[0].seq = 1;
    g_task.sigq[0].sigval_raw = 0xCAFEBABEULL;
    __atomic_store_n(&g_task.signal, SIG_BIT(rtsig), __ATOMIC_RELAXED);

    int delivered = arch_do_signal_delivery(&g_regs);
    assert_eq(1, delivered);
    assert_eq(3, arch_signal_copy_calls);
    assert_eq((uint64_t)rtsig, g_regs.rdi);
    assert_eq(g_regs.rsp + 8 + sizeof(struct sigframe), g_regs.rsi);
    assert_eq(0ULL, g_regs.rsi & 15ULL);
    assert_eq(0ULL, g_regs.rdx);
    assert_eq(g_regs.rsi, arch_signal_copy_dst[2]);
    assert_eq(sizeof(siginfo_t), arch_signal_copy_len[2]);

    siginfo_t got_si;
    memcpy(&got_si, arch_signal_copy_bytes[2], sizeof(got_si));
    assert_eq(rtsig, got_si.si_signo);
    assert_eq(SI_QUEUE, got_si.si_code);
    assert_eq(321, got_si.si_pid);
    assert_eq(0xCAFEBABEULL, (uint64_t)(uintptr_t)got_si.si_ptr);
    assert_eq(arch_signal_kmalloc_calls, arch_signal_kfree_calls);
}

static void test_sa_restart_rewinds_rip_and_rax(void)
{
    TEST_SUITE("arch_do_signal_delivery — SA_RESTART rewinds saved rip by 2 and restores orig rax");
    reset_fixture();
    populate_sample_user_regs(&g_regs);
    arch_signal_range_ok = true;
    g_regs.rip = 0x401002ULL;
    g_regs.rax = (uint64_t)(int64_t)-EINTR;

    g_task.syscall_restart_pending = true;
    g_task.syscall_restart_nr = SYS_read;
    g_task.sighand[SIGUSR1].sa_handler = (void (*)(int))0x405000ULL;
    g_task.sighand[SIGUSR1].sa_restorer = (void (*)(void))0x406000ULL;
    g_task.sighand[SIGUSR1].sa_flags = SA_RESTART;
    __atomic_store_n(&g_task.signal, SIG_BIT(SIGUSR1), __ATOMIC_RELAXED);

    assert_eq(1, arch_do_signal_delivery(&g_regs));
    assert_true(!g_task.syscall_restart_pending);
    assert_eq(2, arch_signal_copy_calls);

    struct sigframe saved;
    memcpy(&saved, arch_signal_copy_bytes[1], sizeof(saved));
    assert_eq(0x401000ULL, saved.rip);
    assert_eq((uint64_t)SYS_read, saved.rax);

    /* Without SA_RESTART, saved frame keeps -EINTR and original rip */
    reset_fixture();
    populate_sample_user_regs(&g_regs);
    arch_signal_range_ok = true;
    g_regs.rip = 0x401002ULL;
    g_regs.rax = (uint64_t)(int64_t)-EINTR;
    g_task.syscall_restart_pending = true;
    g_task.syscall_restart_nr = SYS_read;
    g_task.sighand[SIGUSR1].sa_handler = (void (*)(int))0x405000ULL;
    g_task.sighand[SIGUSR1].sa_restorer = (void (*)(void))0x406000ULL;
    g_task.sighand[SIGUSR1].sa_flags = 0;
    __atomic_store_n(&g_task.signal, SIG_BIT(SIGUSR1), __ATOMIC_RELAXED);

    assert_eq(1, arch_do_signal_delivery(&g_regs));
    memcpy(&saved, arch_signal_copy_bytes[1], sizeof(saved));
    assert_eq(0x401002ULL, saved.rip);
    assert_eq((uint64_t)(int64_t)-EINTR, saved.rax);
}

HOST_CASE(arch_signal_delivery, test_sa_siginfo_delivery_and_sigreturn, NULL, test_sa_siginfo_delivery_and_sigreturn, NULL);
HOST_CASE(arch_signal_delivery, test_sa_restart_rewinds_rip_and_rax, NULL, test_sa_restart_rewinds_rip_and_rax, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
