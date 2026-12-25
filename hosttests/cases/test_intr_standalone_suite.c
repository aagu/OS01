/* @os01-test
 * id: test_intr_standalone_suite
 * layer: host
 * subsystem: intr
 * timing: strict
 * tier: nightly
 * link: intr-standalone-suite
 * scenarios: [intr.standalone.suite]
 */
/*
 * Aggregated standalone interrupt suite combining:
 *   - test_x86_ipi_ready_publish (4 cases)
 *   - test_x86_intr_probe (8 cases)
 *   - test_softirq_claim (3 cases)
 */
#define HOSTTEST_SUITE_ID intr_standalone_suite
#include "test_framework.h"

/* ══ Section 1: x86_ipi_ready_publish ══ */
/* hosttests/cases/test_x86_ipi_ready_publish.c — M2/M3 Task 12 Step 4.
 *
 * Source-level contract check (mirrors test_gic_marker_lines.c): QEMU
 * x86_64 regression is currently blocked (known infra stall), so the
 * publish-point invariants are asserted against the production source
 * text of:
 *
 *   kernel/arch/x86_64/smp/boot.c  — ipi_ready_publish_bsp/ap with the
 *                                    DEBUG (ASSERT) guards;
 *   kernel/arch/x86_64/smp/smp.c   — the two call sites;
 *   kernel/arch/x86_64/intr/apic/ipi.c — gen-ack handler rewrite.
 *
 * Assertions:
 *   1. BSP/AP publish helpers exist in boot.c and release-store
 *      percpu ipi_ready = 1;
 *   2. both helpers carry the ASSERT guards (handler registered /
 *      IF enabled / online);
 *   3. smp.c calls ipi_ready_publish_bsp() after ipi_init(), and
 *      ipi_ready_publish_ap() after arch_local_irq_enable() (line order);
 *   4. apic/ipi.c has NO legacy tlb_wanted/tlb_ack remnants, keeps
 *      lapic_eoi() at the end of the TLB handler and bumps tlb_ack_gen.
 */
#include <test_framework.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef OS01_KERNEL_SRC
#define OS01_KERNEL_SRC "."
#endif

#define BOOT_SRC  OS01_KERNEL_SRC "/kernel/arch/x86_64/smp/boot.c"
#define SMP_SRC   OS01_KERNEL_SRC "/kernel/arch/x86_64/smp/smp.c"
#define CORE_SMP_SRC OS01_KERNEL_SRC "/kernel/core/smp.c"
#define IPI_SRC   OS01_KERNEL_SRC "/kernel/arch/x86_64/intr/apic/ipi.c"

static char *slurp(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) {
        printf("  [FAIL] cannot open %s\n", path);
        return NULL;
    }
    /* No fseek/ftell: the OS01 libc stdio (shadowed in via -I order)
     * does not declare them; read to EOF in chunks instead. */
    size_t cap = 1 << 16, len = 0;
    char *buf = malloc(cap);
    for (;;) {
        if (len + 4096 + 1 > cap) {
            cap *= 2;
            buf = realloc(buf, cap);
        }
        size_t got = fread(buf + len, 1, 4096, f);
        len += got;
        if (got < 4096)
            break;
    }
    buf[len] = '\0';
    fclose(f);
    return buf;
}

static int contains(const char *hay, const char *needle)
{
    return strstr(hay, needle) != NULL;
}

void test_boot_publish_helpers(void)
{
    TEST_SUITE("x86 ipi_ready publish: boot.c helpers");
    char *src = slurp(BOOT_SRC);
    assert_not_null(src);
    if (!src) return;

    assert_true(contains(src, "void ipi_ready_publish_bsp(void)"));
    assert_true(contains(src, "void ipi_ready_publish_ap(uint32_t cpu)"));
    /* release-store publication of ipi_ready = 1 */
    assert_true(contains(src, "__atomic_store_n(&percpu_data[0].ipi_ready, 1, __ATOMIC_RELEASE)"));
    assert_true(contains(src, "__atomic_store_n(&percpu_data[cpu].ipi_ready, 1, __ATOMIC_RELEASE)"));
    free(src);
}

void test_boot_debug_guards(void)
{
    TEST_SUITE("x86 ipi_ready publish: DEBUG asserts");
    char *src = slurp(BOOT_SRC);
    assert_not_null(src);
    if (!src) return;

    /* BSP: handler registered, percpu ready, IF enabled.  BOOT-1: the
     * online guard is an acquire load (the AP/BSP release publication),
     * not a plain field read. */
    assert_true(contains(src, "ASSERT(intr_handler_table[IPI_VECTOR_TLB] != 0)"));
    assert_true(contains(src,
        "ASSERT(__atomic_load_n(&percpu_data[0].online, __ATOMIC_ACQUIRE) == 1)"));
    assert_true(contains(src, "ASSERT(x86_irqs_enabled())"));
    free(src);
}

void test_smp_call_sites(void)
{
    TEST_SUITE("x86 ipi_ready publish: smp.c call sites");
    char *src = slurp(SMP_SRC);
    assert_not_null(src);
    if (!src) return;

    assert_true(contains(src, "ipi_ready_publish_bsp()"));
    assert_true(contains(src, "ipi_ready_publish_ap(cpu_id)"));

    /* Ordering: BSP publish strictly after ipi_init(); the AP-side
     * publish call lives in the arch_smp_ap_publish_ipi_ready hook. */
    const char *ipi_init  = strstr(src, "ipi_init();");
    const char *bsp_pub   = strstr(src, "ipi_ready_publish_bsp()");
    const char *ap_pub    = strstr(src, "ipi_ready_publish_ap(cpu_id)");
    assert_not_null(ipi_init);
    assert_not_null(bsp_pub);
    assert_not_null(ap_pub);
    assert_true(bsp_pub > ipi_init);
    free(src);

    /* Unified SMP boot: the common entry enables IRQs strictly before
     * the ipi_ready publish hook (BOOT-1 invariant: ipi_ready=1 ⇒
     * online=1 ∧ IRQs unmasked). */
    char *core_src = slurp(CORE_SMP_SRC);
    assert_not_null(core_src);
    if (!core_src) return;
    const char *common_entry = strstr(core_src, "void smp_ap_common_entry(");
    const char *core_enab    = strstr(core_src, "arch_local_irq_enable();");
    const char *core_pub     = strstr(core_src,
                                      "arch_smp_ap_publish_ipi_ready(cpu_id, cpu)");
    assert_not_null(common_entry);
    assert_not_null(core_enab);
    assert_not_null(core_pub);
    assert_true(core_enab > common_entry);
    assert_true(core_pub > core_enab);
    free(core_src);
}

void test_ipi_handler_migrated(void)
{
    TEST_SUITE("x86 TLB handler: gen-ack migration");
    char *src = slurp(IPI_SRC);
    assert_not_null(src);
    if (!src) return;

    /* Legacy flag protocol fully gone (tlb_ack must only survive as the
     * tlb_ack_gen suffix, never as a bare symbol). */
    assert_false(contains(src, "tlb_wanted"));
    {
        int bare_tlb_ack = 0;
        const char *p = src;
        while ((p = strstr(p, "tlb_ack")) != NULL) {
            if (p[7] != '_') {      /* "tlb_ack_gen" continues with '_' */
                bare_tlb_ack = 1;
                break;
            }
            p += 7;
        }
        assert_false(bare_tlb_ack);
    }

    /* New protocol: unconditional flush + generation bump + handler EOI */
    assert_true(contains(src, "flush_tlb();"));
    assert_true(contains(src, "__atomic_fetch_add(&cpu->tlb_ack_gen, 1, __ATOMIC_RELEASE)"));
    assert_true(contains(src, "lapic_eoi();"));
    free(src);
}


/* ══ Section 2: x86_intr_probe ══ */
/* Controlled host coverage for the scheduled x86 IRQ probe decisions.
 *
 * The guest probe (kernel/selftest/test_x86_intr.c) routes every one of
 * its success/failure choices through the pure helpers in
 * kernel/include/selftest/x86_intr.h.  This fixture exercises those
 * exact decisions: runtime IDT gate decoding (target/selector/type/
 * DPL/IST/reserved), sentinel snapshot comparison, bounded-wait timeout
 * vs completion, cross-CPU target/ack accounting, the live tick/resched
 * verdicts and the post-cleanup worker verdict.  The guest-only
 * machinery (inline-asm sentinel, remote scratch-CR3 worker, real IPIs)
 * is verified by the SMP2/SMP4 kernel-selftest runs. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <selftest/x86_intr.h>

/* Encode a 16-byte x86_64 IDT descriptor the way the kernel's
 * _set_gate does: offset low[0..1], selector[2], zero[3], IST[4],
 * type/attr[5], offset mid[6..7], offset high[8..11], reserved
 * [12..15].  A wrongly encoded gate below is a stand-in for a runtime
 * IDT the probe must reject. */
static void encode_gate(unsigned char g[16], uint64_t addr,
                        unsigned char attr, unsigned char ist)
{
    memset(g, 0, 16);
    g[0]  = (unsigned char)(addr >> 0);
    g[1]  = (unsigned char)(addr >> 8);
    g[2]  = 8;                       /* kernel text selector */
    g[4]  = ist;
    g[5]  = attr;
    g[6]  = (unsigned char)(addr >> 16);
    g[7]  = (unsigned char)(addr >> 24);
    g[8]  = (unsigned char)(addr >> 32);
    g[9]  = (unsigned char)(addr >> 40);
    g[10] = (unsigned char)(addr >> 48);
    g[11] = (unsigned char)(addr >> 56);
}

static void test_gate_mismatch(void)
{
    /* A -mcmodel=large kernel stub address: high bytes in [8..11]. */
    const uint64_t stub = 0xffff800000201234ULL;
    unsigned char g[16];

    encode_gate(g, stub, 0x8e, 0);
    assert(x86_intr_gate_mismatch(g, stub, 0x8e, 0) == NULL);

    /* Stub moved (e.g. wrong entry installed): named "target".  The
     * last two cases keep the low 24 bits identical, so a decoder
     * that ignores the high offset bytes cannot pass. */
    encode_gate(g, stub + 0x10, 0x8e, 0);
    assert(!strcmp(x86_intr_gate_mismatch(g, stub, 0x8e, 0), "target"));
    encode_gate(g, stub ^ (1ULL << 40), 0x8e, 0);
    assert(!strcmp(x86_intr_gate_mismatch(g, stub, 0x8e, 0), "target"));

    /* Wrong CS selector. */
    encode_gate(g, stub, 0x8e, 0);
    g[2] = 0x10;
    assert(!strcmp(x86_intr_gate_mismatch(g, stub, 0x8e, 0), "selector"));

    /* Type/attr drift: interrupt vs trap gate, and DPL drift (a DPL3
     * system gate where the kernel must have installed DPL0). */
    encode_gate(g, stub, 0x8f, 0);
    assert(!strcmp(x86_intr_gate_mismatch(g, stub, 0x8e, 0), "attr"));
    encode_gate(g, stub, 0xef, 1);
    assert(!strcmp(x86_intr_gate_mismatch(g, stub, 0x8f, 1), "attr"));

    /* IST drift (#DF must stay IST3, #PF IST0, others IST1). */
    encode_gate(g, stub, 0x8e, 0);
    assert(!strcmp(x86_intr_gate_mismatch(g, stub, 0x8e, 3), "ist"));
    encode_gate(g, stub, 0x8f, 3);
    assert(!strcmp(x86_intr_gate_mismatch(g, stub, 0x8f, 0), "ist"));

    /* Reserved bytes must be zero: byte 3 and the upper dword. */
    encode_gate(g, stub, 0x8e, 0);
    g[3] = 1;
    assert(!strcmp(x86_intr_gate_mismatch(g, stub, 0x8e, 0), "rsvd3"));
    encode_gate(g, stub, 0x8e, 0);
    g[12] = 1;
    assert(!strcmp(x86_intr_gate_mismatch(g, stub, 0x8e, 0), "rsvd"));
}

static void test_snapshot_equal(void)
{
    struct x86_intr_snapshot a, b;
    for (unsigned i = 0; i < 18; ++i)
        a.word[i] = b.word[i] = 0x12340000 + i;
    assert(x86_intr_snapshot_equal(&a, &b));
    /* Every word carries a distinct sentinel: GPRs, RSP, RFLAGS and
     * the packed DS/ES pair must each be restored exactly. */
    for (unsigned i = 0; i < 18; ++i) {
        b.word[i] ^= 1;
        assert(!x86_intr_snapshot_equal(&a, &b));
        b.word[i] ^= 1;
    }
}

static void test_wait_state(void)
{
    /* Waiting / timed out / completed against a deadline budget. */
    assert(x86_intr_wait_state(0, 109, 100, 10) == 0);
    assert(x86_intr_wait_state(0, 110, 100, 10) == -1);
    assert(x86_intr_wait_state(1, 109, 100, 10) == 1);
    assert(x86_intr_wait_state(1, 110, 100, 10) == -1);
    /* An expired budget must not become success on a late sample. */
    assert(x86_intr_wait_state(1, 500, 100, 10) == -1);
    /* Cycle-counter wraparound must still expire. */
    assert(x86_intr_wait_state(0, 3, UINT64_MAX - 5, 9) == -1);
}

static void test_ack_matches(void)
{
    /* The remote CPU observed is the one targeted, its ack generation
     * advanced by exactly one, the observer fired inside this
     * shootdown (not a stale one) and the post-flush translation read
     * the flipped page. */
    assert(x86_intr_ack_matches(2, 2, 7, 8, 7, X86_INTR_FLUSHED_VALUE));
    /* Generation wraparound is an equality protocol, not ordering. */
    assert(x86_intr_ack_matches(2, 2, UINT32_MAX, 0, UINT32_MAX,
                                X86_INTR_FLUSHED_VALUE));
    /* Ack from the wrong CPU. */
    assert(!x86_intr_ack_matches(2, 1, 7, 8, 7, X86_INTR_FLUSHED_VALUE));
    /* No advance: the target never flushed. */
    assert(!x86_intr_ack_matches(2, 2, 7, 7, 7, X86_INTR_FLUSHED_VALUE));
    /* Double advance: a second interleaved shootdown over-counted. */
    assert(!x86_intr_ack_matches(2, 2, 7, 9, 7, X86_INTR_FLUSHED_VALUE));
    /* Observer fired in a different (stale) shootdown window. */
    assert(!x86_intr_ack_matches(2, 2, 7, 8, 6, X86_INTR_FLUSHED_VALUE));
    /* Stale TLB: the remote read the pre-flush page. */
    assert(!x86_intr_ack_matches(2, 2, 7, 8, 7, X86_INTR_PRE_FLUSH_VALUE));
}

static void test_spurious_verdict(void)
{
    /* All preserved: snapshot, no ret_from_intr return work, no
     * schedule, need_resched not consumed. */
    assert(x86_intr_spurious_verdict(true, 5, 5, 9, 9, 1));
    /* Any drift fails the probe. */
    assert(!x86_intr_spurious_verdict(false, 5, 5, 9, 9, 1));
    /* The int $0xff wrongly routed through ret_from_intr. */
    assert(!x86_intr_spurious_verdict(true, 5, 6, 9, 9, 1));
    /* Return work consumed need_resched via do_resched. */
    assert(!x86_intr_spurious_verdict(true, 5, 5, 9, 9, 0));
    /* A schedule ran inside the return path. */
    assert(!x86_intr_spurious_verdict(true, 5, 5, 9, 10, 1));
}

static void test_live_verdicts(void)
{
    /* progress_done gates the BSP's bounded wait loop. */
    assert(x86_intr_progress_done(11, 10, 4, 3, 101, 100, 2, 1, 1));
    assert(!x86_intr_progress_done(10, 10, 4, 3, 101, 100, 2, 1, 1));   /* BSP tick stalled */
    assert(!x86_intr_progress_done(11, 10, 3, 3, 101, 100, 2, 1, 1));   /* AP tick stalled  */

    /* live_verdict additionally requires the global clock (BSP tick
     * handler) to have advanced and post-IPI task progress. */
    assert(x86_intr_live_verdict(11, 10, 4, 3, 101, 100, 1));
    assert(!x86_intr_live_verdict(10, 10, 4, 3, 101, 100, 1));
    assert(!x86_intr_live_verdict(11, 10, 3, 3, 101, 100, 1));
    /* AP ticks counted but jiffies never moved: synthetic advance. */
    assert(!x86_intr_live_verdict(11, 10, 4, 3, 100, 100, 1));
    /* No task-context progress after the resched IPI return. */
    assert(!x86_intr_live_verdict(11, 10, 4, 3, 101, 100, 0));
}

/* Reproduce the ordering in I3: ticks already advanced while the
 * resched IPI is still in flight. The production wait must stay open. */
static void test_early_ticks_delayed_resched(void)
{
    /* Identical predicate and timeout decision to the actual BSP loop. */
    assert(x86_intr_wait_state(
        x86_intr_progress_done(11, 10, 4, 3, 101, 100, 1, 1, 0),
        101, 100, 10) == 0); /* ticks first, IPI still pending */
    assert(x86_intr_wait_state(
        x86_intr_progress_done(11, 10, 4, 3, 101, 100, 2, 1, 0),
        105, 100, 10) == 0); /* receipt, but no task progress yet */
    assert(x86_intr_wait_state(
        x86_intr_progress_done(11, 10, 4, 3, 101, 100, 2, 1, 1),
        109, 100, 10) == 1); /* task progresses before expiry */
    assert(x86_intr_wait_state(
        x86_intr_progress_done(11, 10, 4, 3, 101, 100, 2, 1, 0),
        110, 100, 10) == -1); /* real timeout: no progress */
    assert(x86_intr_wait_state(
        x86_intr_progress_done(11, 10, 4, 3, 101, 100, 2, 1, 1),
        110, 100, 10) == -1); /* late completion cannot undo timeout */
    assert(!x86_intr_progress_done(11, 10, 4, 3, 100, 100, 2, 1, 1));
    assert(!x86_intr_progress_done(11, 10, 4, 3, 101, 100, 1, 1, 1));
}

static void test_worker_verdict(void)
{
    /* The remote worker released cleanly and observed both timer
     * ticks and resched receipts after arming. */
    assert(x86_intr_worker_verdict(0, 4, 9, 1, 2));
    /* Worker self-reported failure (wrong initial mapping / timeout). */
    assert(!x86_intr_worker_verdict(-1, 4, 9, 1, 2));
    /* No timer tick reached the worker while armed. */
    assert(!x86_intr_worker_verdict(0, 4, 4, 1, 2));
    /* The resched IPI never arrived. */
    assert(!x86_intr_worker_verdict(0, 4, 9, 2, 2));
}


/* ══ Section 3: softirq_claim ══ */
#include "test_framework.h"

#include "../../kernel/intr/softirq.c"

static int g_rearm_calls;
static int g_rearm_budget;
static int g_coalesce_calls;
static int g_single_calls;
static uint64_t g_seen_status_inside_single;

static void rearm_action(void *data)
{
    (void)data;
    g_rearm_calls++;
    if (g_rearm_budget > 0) {
        g_rearm_budget--;
        set_softirq_status(TIMER_SIRQ);
    }
}

static void coalesce_action(void *data)
{
    (void)data;
    g_coalesce_calls++;
}

static void single_action(void *data)
{
    (void)data;
    g_single_calls++;
    g_seen_status_inside_single = get_softirq_status();
}

/* (a) Re-raising the same bit inside its action must survive and be
 * delivered on the next do_softirq(), not wiped by a post-action clear. */
static void test_softirq_rearm_inside_action_preserved(void)
{
    softirq_init();
    g_rearm_calls = 0;
    g_rearm_budget = 1;
    register_softirq(0, rearm_action, NULL);

    set_softirq_status(TIMER_SIRQ);
    do_softirq();
    assert_eq(1, g_rearm_calls);
    assert_eq((uint64_t)TIMER_SIRQ, get_softirq_status());

    do_softirq();
    assert_eq(2, g_rearm_calls);
    assert_eq(0ULL, get_softirq_status());
}

/* (b) Multiple raises of the same bit before claim coalesce into one execution. */
static void test_softirq_coalesces_before_claim(void)
{
    softirq_init();
    g_coalesce_calls = 0;
    register_softirq(1, coalesce_action, NULL);

    set_softirq_status(1ULL << 1);
    set_softirq_status(1ULL << 1);
    do_softirq();

    assert_eq(1, g_coalesce_calls);
    assert_eq(0ULL, get_softirq_status());
}

/* (c) Claimed bit is cleared from shared softirq_status before action runs,
 * and remains clear after action returns when not re-raised. */
static void test_softirq_shared_bit_cleared_on_claim_and_after_action(void)
{
    softirq_init();
    g_single_calls = 0;
    g_seen_status_inside_single = ~0ULL;
    register_softirq(2, single_action, NULL);

    set_softirq_status(1ULL << 2);
    do_softirq();

    assert_eq(1, g_single_calls);
    assert_eq(0ULL, g_seen_status_inside_single);
    assert_eq(0ULL, get_softirq_status());
}


HOST_CASE(HOSTTEST_SUITE_ID, ipi_pub_test_boot_publish_helpers, NULL, test_boot_publish_helpers, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, ipi_pub_test_boot_debug_guards, NULL, test_boot_debug_guards, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, ipi_pub_test_smp_call_sites, NULL, test_smp_call_sites, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, ipi_pub_test_ipi_handler_migrated, NULL, test_ipi_handler_migrated, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, intr_probe_test_gate_mismatch, NULL, test_gate_mismatch, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, intr_probe_test_snapshot_equal, NULL, test_snapshot_equal, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, intr_probe_test_wait_state, NULL, test_wait_state, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, intr_probe_test_ack_matches, NULL, test_ack_matches, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, intr_probe_test_spurious_verdict, NULL, test_spurious_verdict, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, intr_probe_test_live_verdicts, NULL, test_live_verdicts, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, intr_probe_test_early_ticks_delayed_resched, NULL, test_early_ticks_delayed_resched, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, intr_probe_test_worker_verdict, NULL, test_worker_verdict, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, softirq_test_softirq_rearm_inside_action_preserved, NULL, test_softirq_rearm_inside_action_preserved, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, softirq_test_softirq_coalesces_before_claim, NULL, test_softirq_coalesces_before_claim, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, softirq_test_softirq_shared_bit_cleared_on_claim_and_after_action, NULL, test_softirq_shared_bit_cleared_on_claim_and_after_action, NULL);


/* ==== Folded from test_aarch64_sync_fault.c ==== */
#include <arch/aarch64/sync_fault.h>

/* Helpers to construct a synthetic ESR with a given EC and FnV bit. */
static inline uint64_t mk_esr(unsigned ec, bool fnv)
{
    return ((uint64_t)ec << 26) | (fnv ? (1UL << 10) : 0);
}

static void suite_instruction_aborts_clear(void)
{
    TEST_SUITE("instruction aborts (FnV clear) → FAR valid");
    assert_true(aarch64_sync_far_valid(mk_esr(0x20, false)));
    assert_true(aarch64_sync_far_valid(mk_esr(0x21, false)));
}

static void suite_pc_alignment(void)
{
    TEST_SUITE("PC alignment (0x22) ignores bit 10");
    assert_true(aarch64_sync_far_valid(mk_esr(0x22, false)));
    /* PC alignment has no FnV bit; bit 10 must NOT suppress FAR validity. */
    assert_true(aarch64_sync_far_valid(mk_esr(0x22, true)));
}

static void suite_data_aborts_clear(void)
{
    TEST_SUITE("data aborts (FnV clear) → FAR valid");
    assert_true(aarch64_sync_far_valid(mk_esr(0x24, false)));
    assert_true(aarch64_sync_far_valid(mk_esr(0x25, false)));
}

static void suite_watchpoints_clear(void)
{
    TEST_SUITE("watchpoints (FnV clear) → FAR valid");
    assert_true(aarch64_sync_far_valid(mk_esr(0x34, false)));
    assert_true(aarch64_sync_far_valid(mk_esr(0x35, false)));
}

static void suite_fnv_set(void)
{
    TEST_SUITE("FnV (bit 10) set → FAR invalid for aborts/watchpoints");
    assert_false(aarch64_sync_far_valid(mk_esr(0x20, true)));
    assert_false(aarch64_sync_far_valid(mk_esr(0x21, true)));
    assert_false(aarch64_sync_far_valid(mk_esr(0x24, true)));
    assert_false(aarch64_sync_far_valid(mk_esr(0x25, true)));
    assert_false(aarch64_sync_far_valid(mk_esr(0x34, true)));
    assert_false(aarch64_sync_far_valid(mk_esr(0x35, true)));
}

static void suite_unrelated_ec(void)
{
    TEST_SUITE("unrelated ECs → FAR not valid");
    assert_false(aarch64_sync_far_valid(mk_esr(0x3c, false)));  /* BRK */
    assert_false(aarch64_sync_far_valid(mk_esr(0x3c, true)));
    assert_false(aarch64_sync_far_valid(mk_esr(0x11, false)));  /* SVC */
    assert_false(aarch64_sync_far_valid(mk_esr(0x00, false)));  /* unknown */
    assert_false(aarch64_sync_far_valid(mk_esr(0x07, false)));  /* FP/SIMD */
}


HOST_CASE(HOSTTEST_SUITE_ID, sync_fault_suite_instruction_aborts_clear, NULL, suite_instruction_aborts_clear, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, sync_fault_suite_pc_alignment, NULL, suite_pc_alignment, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, sync_fault_suite_data_aborts_clear, NULL, suite_data_aborts_clear, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, sync_fault_suite_watchpoints_clear, NULL, suite_watchpoints_clear, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, sync_fault_suite_fnv_set, NULL, suite_fnv_set, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, sync_fault_suite_unrelated_ec, NULL, suite_unrelated_ec, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
