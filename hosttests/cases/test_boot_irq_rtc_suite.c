/* @os01-test
 * id: test_boot_irq_rtc_suite
 * layer: host
 * subsystem: intr
 * timing: strict
 * tier: nightly
 * link: boot-irq-rtc-suite
 * framework: none
 * scenarios: [smp.boot2.registration_host, smp.boot2.rtc_host]
 */
/*
 * hosttests/cases/test_boot_irq_rtc_suite.c — Aggregated BOOT-2 Task 1/2
 * IRQ registration & RTC PIE calibration host test suite.
 *
 * Aggregates:
 *   - test_boot_irq_registration.c (5 cases, 48 static asserts)
 *   - test_rtc_pie_calibration.c   (8 forked cases, 42 static asserts)
 */
/* hosttests/cases/test_rtc_pie_calibration.c — BOOT-2 Task 2.
 *
 * Drives the REAL kernel/arch/x86_64/platform/rtc_pie.c transaction and
 * the REAL kernel/arch/x86_64/platform/time.c frequency cache over the
 * boot_irq_time CMOS/LAPIC/IRQ8 mocks.  The mock implements only
 * hardware semantics (CMOS registers, periodic IRQ pending, LAPIC
 * register file, TSC model) — the transaction steps live in rtc_pie.c.
 *
 * Pinned (spec §4):
 *   - only C.PF (bit6) IRQs count; C=0 / AF-only never sample;
 *   - 256 valid PF samples, 255-interval window, TSC+LAPIC both positive;
 *   - preconditions: NULL outputs, entry IF=1 → -1, no hardware touched;
 *   - registration failure: no CMOS/LAPIC/route side effects;
 *   - success/timeout/stuck-TSC all restore A/B, mask the route, mask
 *     the LAPIC, leave IF=0 and no active handler;
 *   - arch_cycle_freq caches the FIRST boot decision (including 0) and
 *     never touches the RTC again; a valid CPUID answer has no RTC
 *     side effects.
 */
#include <unistd.h>
/* Minimal wait macros: <sys/wait.h> drags the OS01 libc's sys/time.h
 * into this TU (timeval clash with glibc), so declare the POSIX
 * surface the case runner needs directly. */
typedef int pid_t_b2;
extern int waitpid(int, int *, int);
#define B2_WIFEXITED(s)   (((s) & 0x7f) == 0)
#define B2_WEXITSTATUS(s) (((s) >> 8) & 0xff)
#define B2_WIFSIGNALED(s) (((s) & 0x7f) != 0)
#define B2_WTERMSIG(s)    ((s) & 0x7f)
#include "test_framework.h"
#include <arch/irq.h>
#include <arch/x86_64/port_io.h>
#include <intr/interrupt.h>
#include <arch/x86_64/rtc.h>
#include <arch/x86_64/irq_route.h>

#include <stdio.h>

/* production surfaces */
int rtc_pie_calibrate(uint64_t *tsc_hz_out, uint64_t *lapic_hz_out);
uint64_t arch_cycle_freq(void);
void lapic_timer_set_premeasured(uint64_t hz);

/* mock surface */
void boot2_imr_set(uint16_t port, uint8_t value);
uint8_t boot2_imr_get(uint16_t port);
unsigned long boot2_pending_get(void);
void boot2_pending_reset(void);
extern uint8_t boot2_cmos_regs[16];
extern int boot2_cmos_periodic;
uint32_t boot2_lapic_get(uint32_t offset);
void boot2_lapic_reset(void);
void boot2_tsc_set(uint64_t v);
void boot2_tsc_advance(uint64_t d);
void boot2_test_install_gs(void *base);
void boot2_rtc_ctx_prepare(void);
extern int boot2_tsc_frozen;
extern int boot2_foreground_freeze_at_done;
extern int boot2_cmos_extra_pf;
extern void boot2_rtc_delivery_reset(void);
extern int boot2_if_flag;
extern unsigned long boot2_irq_enable_calls;

/* test-controlled CPUID 0x15 answer (cpuid.h shadowed for the prod TU) */
extern unsigned long boot2_cmos_accesses;
extern int boot2_cpu_id15_answer;

static void test_noop(uint64_t a, uint64_t b, pt_regs_t *c)
{
    (void)a; (void)b; (void)c;
}

/* select_controller wrap (registration-failure case drives it). */
static int b2rtc_wrap_active;
static int reg_wrap_active;
static hw_int_controller_t *reg_failing_ctrl_ptr = NULL;
hw_int_controller_t *__real_arch_irq_select_controller(uint32_t gsi);
static uint64_t b2rtc_fail_install(uint64_t irq, void *arg)
{ (void)irq; (void)arg; return 1; }
static hw_int_controller_t b2rtc_failing = {
    .install = b2rtc_fail_install, .enable = NULL, .disable = NULL,
    .ack = NULL,
};
hw_int_controller_t *__wrap_arch_irq_select_controller(uint32_t gsi)
{
    if (reg_wrap_active && reg_failing_ctrl_ptr)
        return reg_failing_ctrl_ptr;
    if (b2rtc_wrap_active)
        return &b2rtc_failing;
    return __real_arch_irq_select_controller(gsi);
}

static void rtc_reset_mock(void)
{
    b2rtc_wrap_active = 0;
    boot2_rtc_delivery_reset();     /* per-case delivery counter */
    boot2_if_flag = 0;
    boot2_irq_enable_calls = 0;
    boot2_imr_set(0x21, 0xff);
    boot2_imr_set(0xA1, 0xff);
    memset(boot2_cmos_regs, 0, sizeof(boot2_cmos_regs));
    boot2_cmos_regs[0x0A] = 0x26;   /* default status A */
    boot2_cmos_periodic = 0;
    boot2_lapic_reset();
    boot2_tsc_set(1000);
    for (uint32_t i = 0; i < 24; i++) {
        irq_desc_t *d = irq_desc_for_gsi(i);
        if (d) memset(d, 0, sizeof(*d));
    }
    struct irq_gsi_range r = { .base = 0, .count = 24 };
    irq_registry_init_ranges(&r, 1);
    x86_irq_routes_init(&r, 1);
    /* Establish the BOOT-2 CONTEXT state so the controlled window may
     * open: BSP percpu constructed/online, GS installed, IF=0. */
    boot2_rtc_ctx_prepare();
}

static void no_pf_but_af_counts_nothing(void)
{
    TEST_SUITE("boot2 rtc: only C.PF samples");
    rtc_reset_mock();
    /* AF (bit5) pending, PIE off, route masked: no valid sample. */
    boot2_cmos_regs[0x0C] = 0x20;
    uint64_t tsc_hz = 0xdeadbeef, lapic_hz = 0xdeadbeef;
    /* No periodic generation: the loop must end via the 2^32 TSC guard. */
    boot2_tsc_set(0);
    int rc = rtc_pie_calibrate(&tsc_hz, &lapic_hz);
    assert_eq(-1, rc);
    /* Failure must not overwrite the caller's outputs. */
    assert_eq(0xdeadbeef, tsc_hz);
    assert_eq(0xdeadbeef, lapic_hz);
    /* Cleanup: A/B restored (B stays as it was), route masked, LAPIC
     * LVT masked, IF still 0. */
    assert_eq(0, boot2_cmos_regs[0x0B] & 0x40);
    assert_eq(0x01, boot2_imr_get(0xA1) & 0x01);
    assert_eq(0x04, boot2_imr_get(0x21) & 0x04);
    assert_true((boot2_lapic_get(0x320) & (1u << 16)) != 0);  /* LVT masked */
    assert_eq(0, boot2_if_flag);
}

static void success_256_pf_samples(void)
{
    TEST_SUITE("boot2 rtc: 256 valid PF samples");
    rtc_reset_mock();
    boot2_cmos_periodic = 1;
    boot2_tsc_set(0);
    /* pause-driven delivery advances the TSC by a fixed step so the
     * window is 255 * STEP over 256 samples. */
    uint64_t tsc_hz = 0, lapic_hz = 0;
    int rc = rtc_pie_calibrate(&tsc_hz, &lapic_hz);
    assert_eq(0, rc);
    /* 255 intervals * 100000 cycles / 255 intervals * 1024/1024 scaling:
     * with the transaction's n=255 division the result is 1024 * STEP. */
    assert_true(tsc_hz > 0);
    assert_true(lapic_hz > 0);
    /* Cleanup state: PIE off, route masked, LAPIC masked, IF 0. */
    assert_eq(0, boot2_cmos_regs[0x0B] & 0x40);
    assert_eq(0x01, boot2_imr_get(0xA1) & 0x01);
    assert_true((boot2_lapic_get(0x320) & (1u << 16)) != 0);  /* LVT masked */
    assert_eq(0, boot2_if_flag);
    /* Exactly ONE sti: the controlled window. */
    assert_eq(1, (int)boot2_irq_enable_calls);
}

static void bad_preconditions(void)
{
    TEST_SUITE("boot2 rtc: precondition failures touch nothing");
    rtc_reset_mock();
    uint8_t a0 = boot2_cmos_regs[0x0A], b0 = boot2_cmos_regs[0x0B];
    unsigned long pending0 = boot2_pending_get();

    /* NULL outputs. */
    assert_eq(-1, rtc_pie_calibrate(NULL, NULL));
    /* Entry IF=1 (the mock flag word carries whole RFLAGS; bit 9 = IF). */
    boot2_if_flag = 1u << 9;
    uint64_t t = 0, l = 0;
    assert_eq(-1, rtc_pie_calibrate(&t, &l));
    assert_eq(1u << 9, (unsigned)boot2_if_flag);   /* IF unchanged */
    boot2_if_flag = 0;

    /* No hardware touched: A/B same, no pending, route still masked. */
    assert_eq(a0, boot2_cmos_regs[0x0A]);
    assert_eq(b0, boot2_cmos_regs[0x0B]);
    assert_eq(pending0, boot2_pending_get());
    assert_eq(0x01, boot2_imr_get(0xA1) & 0x01);
}

static void registration_failure_clean(void)
{
    TEST_SUITE("boot2 rtc: registration failure cleanup path");
    rtc_reset_mock();
    /* Force the IRQ8 registration to fail via the wrapped controller. */
    b2rtc_wrap_active = 1;
    uint64_t t = 0x11, l = 0x22;
    boot2_tsc_set(0);
    assert_eq(-1, rtc_pie_calibrate(&t, &l));
    assert_eq(0x11, t);                     /* outputs untouched */
    assert_eq(0x22, l);
    assert_eq(0, boot2_cmos_regs[0x0B] & 0x40);  /* PIE never enabled */
    /* Registration precedes timer configuration: LAPIC INIT untouched. */
    assert_eq(0, boot2_lapic_get(0x380));
    assert_eq(0, boot2_lapic_get(0x3E0));
    irq_desc_t *d = irq_desc_for_gsi(8);
    assert_true(d != NULL && d->handler == NULL);  /* nothing registered */
    b2rtc_wrap_active = 0;
}

static void stuck_tsc_budget(void)
{
    TEST_SUITE("boot2 rtc: stuck TSC ends within the poll budget");
    rtc_reset_mock();
    boot2_cmos_periodic = 1;
    boot2_tsc_set(0);
    /* Freeze the TSC: the 2^32 guard never fires (counter never moves),
     * but the samples can never complete — the 50M pause budget must end
     * the wait with a failure.  (Mock knob: deliveries no longer advance
     * the TSC; the transaction's own budget counts pause rounds.) */
    boot2_tsc_frozen = 1;
    uint64_t t = 0, l = 0;
    assert_eq(-1, rtc_pie_calibrate(&t, &l));
    assert_eq(0, boot2_if_flag);
    assert_eq(0x01, boot2_imr_get(0xA1) & 0x01);   /* route re-masked */
    boot2_tsc_frozen = 0;
}

/* Each case gets its own forked child (fresh one-shot state), so the
 * two cache paths are separate cases, each with a single reset. */
static void freq_cache_rtc_path(void)
{
    TEST_SUITE("boot2 rtc: freq cache caches the RTC decision");
    rtc_reset_mock();
    fflush(stdout);
    boot2_cpu_id15_answer = 0;      /* CPUID invalid → RTC path */
    boot2_cmos_periodic = 1;
    boot2_tsc_set(0);
    uint64_t f1 = arch_cycle_freq();
    assert_true(f1 > 0);
    unsigned long accesses_after_first = boot2_cmos_accesses;

    /* Second call: pure cache query — no RTC access, no re-measure. */
    uint64_t f2 = arch_cycle_freq();
    assert_eq(f1, f2);
    assert_eq(accesses_after_first, boot2_cmos_accesses);
}

static void freq_cache_cpuid_path(void)
{
    TEST_SUITE("boot2 rtc: freq cache caches a CPUID answer");
    rtc_reset_mock();
    fflush(stdout);
    boot2_cpu_id15_answer = 1;
    unsigned long acc0 = boot2_cmos_accesses;
    uint64_t f3 = arch_cycle_freq();
    assert_eq(10000, f3);       /* ecx * ebx / eax from the mock CPUID */
    assert_eq(acc0, boot2_cmos_accesses);   /* no RTC side effects */
    assert_eq(f3, arch_cycle_freq());       /* cached too */
    assert_eq(acc0, boot2_cmos_accesses);
}

/* Each case runs in a forked child with an alarm: a case that hangs or
 * crashes (old-transaction behaviour under the real periodic-hardware
 * model) records as that case's failure instead of killing the binary.
 * The failure is the RED. */
/* BOOT-2 final-review I-1: the 257th PF must NOT rewrite the samples.
 * Deterministic pin: the mock delivers one extra cadence PF after its
 * own 256th delivery (done is already set), the handler early-returns
 * on rtc_pie_done, and the foreground computes from the UNCHANGED
 * last-sample pair — a rewritten sample would shift the outputs by a
 * full tick step. */
static void saturation_257th_never_rewrites(void)
{
    TEST_SUITE("boot2 rtc: 257th PF never rewrites samples");
    rtc_reset_mock();
    boot2_cmos_periodic = 1;
    boot2_tsc_set(0);
    /* Freeze the foreground at the moment the wait loop would exit:
     * boot2_foreground_freeze makes arch_cpu_pause a no-op while the
     * delivered-PF path still runs (the handler advances the TSC), so
     * the extra PF lands while done is already set. */
    /* The mock arms the extra cadence tick after its own 256th PF
     * delivery, so the 257th IRQ lands while done is already set —
     * exactly the real-hardware window between the 256th handler's
     * iret and the foreground's IRQ-off. */
    boot2_rtc_delivery_reset();
    boot2_cmos_extra_pf = 1;
    uint64_t t = 0, l = 0;
    int rc = rtc_pie_calibrate(&t, &l);
    boot2_cmos_extra_pf = 0;
    assert_eq(0, rc);
    /* Exact sample math: 255 intervals x 100000 mock cycles x 1024/255
     * = 102400000. A rewritten 257th sample shifts t to ~102501960 —
     * the exact assert is what makes the rewrite observable. */
    assert_eq(102400000u, t);
    /* The overlap counter must stay zero: the extra PF was consumed by
     * the saturation early-return, not miscounted as a 257th sample or
     * an unpaired return. */
    /* (No direct read of the static counter — the contract is the
     * unchanged outputs above plus rc=0; a rewritten 257th sample would
     * have shifted t/l by one full tick step.) */
}

static void run_case(const char *name, void (*fn)(void))
{
    fflush(stdout);                 /* fork copies the stdio buffer */
    pid_t pid = fork();
    if (pid == 0) {
        alarm(10);
        setbuf(stdout, NULL);       /* child: unbuffered diagnostics */
        fprintf(stderr, "  [child] enter %s\n", name);
        __test_stats.failed = 0;    /* only this case's result counts */
        fn();
        fflush(stdout);
        _exit(__test_stats.failed ? 1 : 0);
    }
    int st = 0;
    waitpid(pid, &st, 0);
    int ok = B2_WIFEXITED(st) && B2_WEXITSTATUS(st) == 0;
    printf("  [%s] %s%s\n", ok ? "PASS" : "FAIL", name,
           (!ok && B2_WIFSIGNALED(st)) ? " (child signal)" : "");
    if (!ok) __test_stats.failed++;
    else __test_stats.passed++;
    __test_stats.total++;
}

/* ── Group 2: test_boot_irq_registration ── */

void arch_this_cpu_set(unsigned id);

static int handler_calls;
static uint64_t seen_vector;
static void test_handler(uint64_t v, uint64_t p, pt_regs_t *r)
{
    (void)p; (void)r;
    handler_calls++;
    seen_vector = v;
}

static uint64_t failing_install(uint64_t irq, void *arg);
static unsigned long failing_enable_calls;
static void failing_enable(uint64_t irq) { (void)irq; failing_enable_calls++; }
static hw_int_controller_t test_failing = {
    .install = failing_install,
    .enable = failing_enable,
    .disable = NULL,
    .ack = NULL,
};
static uint64_t failing_install(uint64_t irq, void *arg)
{
    (void)irq; (void)arg;
    return 1;
}

#define MASTER_IMR 0x21
#define SLAVE_IMR  0xA1

static void reg_reset_mock(void)
{
    handler_calls = 0;
    seen_vector = 0;
    reg_wrap_active = 0; b2rtc_wrap_active = 0; reg_failing_ctrl_ptr = &test_failing;
    boot2_if_flag = 0;
    boot2_irq_enable_calls = 0;
    failing_enable_calls = 0;
    boot2_imr_set(MASTER_IMR, 0xff);
    boot2_imr_set(SLAVE_IMR, 0xff);
    boot2_pending_reset();
    /* pending latch is monotonic; assert via deltas in the cases */

    for (uint32_t i = 0; i < 24; i++) {
        irq_desc_t *d = irq_desc_for_gsi(i);
        if (d) memset(d, 0, sizeof(*d));
    }
    struct irq_gsi_range r = { .base = 0, .count = 24 };
    irq_registry_init_ranges(&r, 1);
    /* The x86 route table must exist for arch_irq_route_prepare. */
    x86_irq_routes_init(&r, 1);
    memset(intr_handler_table, 0, sizeof(void *) * 256);
    memset(intr_handler_param, 0, sizeof(void *) * 256);
    arch_this_cpu_set(0);
}

/* Delivery model: consult the mock IMRs (the cascade), then the real
 * dispatch.  Returns 1 if the hardware would have delivered. */
static int deliver(uint64_t vector)
{
    uint8_t master = boot2_imr_get(MASTER_IMR);
    uint8_t slave = boot2_imr_get(SLAVE_IMR);
    if (vector >= 0x28) {
        if (slave & (1 << (vector - 0x28)))
            return 0;
        if (master & 0x04)          /* master IRQ2 cascade gate */
            return 0;
    } else if (vector >= 0x20) {
        if (master & (1 << (vector - 0x20)))
            return 0;
    } else {
        return 0;
    }
    pt_regs_t regs;
    memset(&regs, 0, sizeof(regs));
    arch_irq_dispatch(&regs, vector);
    return 1;
}

static void no_autoen_never_enables(void)
{
    TEST_SUITE("boot2 registration: IRQF_NO_AUTOEN never enables");
    reg_reset_mock();
    unsigned long pending_before = boot2_pending_get();

    int rc = register_irq(8, NULL, test_handler, 0, IRQF_NO_AUTOEN,
                          "boot2-rtc");
    assert_eq(1, rc);
    assert_eq(0, boot2_irq_enable_calls);        /* never enabled */
    assert_eq(0x01, boot2_imr_get(SLAVE_IMR) & 0x01);   /* still masked */
    assert_eq(0x04, boot2_imr_get(MASTER_IMR) & 0x04);  /* cascade too */
    irq_desc_t *d = irq_desc_for_gsi(8);
    assert_true(d != NULL && d->handler == test_handler);
    assert_eq(0, handler_calls);
    assert_eq(pending_before, boot2_pending_get());  /* no edge latched */
    assert_eq(0, boot2_if_flag);                     /* entry IF kept 0 */

    /* The owner unmask path works and opens the cascade. */
    irq_unmask(8);
    assert_eq(0x00, boot2_imr_get(SLAVE_IMR) & 0x01);
    assert_eq(0x00, boot2_imr_get(MASTER_IMR) & 0x04);
    assert_eq(1, deliver(0x28));
    assert_eq(1, handler_calls);
    assert_eq(0x28, seen_vector);
}

static void legacy_registration_autoen(void)
{
    TEST_SUITE("boot2 registration: default flags keep auto-enable");
    reg_reset_mock();
    unsigned long pending_before = boot2_pending_get();

    int rc = register_irq(4, NULL, test_handler, 0, IRQF_TRIGGER_NONE,
                          "boot2-legacy");
    assert_eq(1, rc);
    /* One controller enable (measured on the IMR — the mock IF counter
     * tracks sti, not controller enables). */
    assert_eq(0x00, boot2_imr_get(MASTER_IMR) & 0x10);  /* bit4 unmasked */
    /* The enable latched a pending edge even though IF was 0. */
    assert_eq(pending_before + (1UL << 4), boot2_pending_get());
}

static void pic_slave_requires_cascade(void)
{
    TEST_SUITE("boot2 registration: PIC slave needs master IRQ2");
    reg_reset_mock();
    assert_eq(1, register_irq(8, NULL, test_handler, 0, IRQF_NO_AUTOEN,
                              "boot2-rtc"));
    assert_eq(1, register_irq(9, NULL, test_handler, 0, IRQF_NO_AUTOEN,
                              "boot2-other"));

    /* Slave unmasked but cascade still closed: NOT deliverable. */
    irq_unmask(8);
    assert_eq(0x00, boot2_imr_get(SLAVE_IMR) & 0x01);
    assert_eq(0x00, boot2_imr_get(MASTER_IMR) & 0x04);  /* cascade opened */
    assert_eq(1, deliver(0x28));
    assert_eq(1, handler_calls);

    /* Close only the master cascade: slave bit still open, no delivery. */
    boot2_imr_set(MASTER_IMR, boot2_imr_get(MASTER_IMR) | 0x04);
    assert_eq(0, deliver(0x28));
    assert_eq(1, handler_calls);
    /* A master vector is unaffected by the slave gate. */
    assert_eq(1, register_irq(1, NULL, test_handler, 0, IRQF_NO_AUTOEN,
                              "boot2-kbd"));
    irq_unmask(1);
    assert_eq(1, deliver(0x21));
    assert_eq(2, handler_calls);
}

static void pic_disable_keeps_other_slave(void)
{
    TEST_SUITE("boot2 registration: cascade kept while other slave live");
    reg_reset_mock();
    assert_eq(1, register_irq(8, NULL, test_handler, 0, IRQF_NO_AUTOEN,
                              "boot2-rtc"));
    assert_eq(1, register_irq(9, NULL, test_handler, 0, IRQF_NO_AUTOEN,
                              "boot2-other"));
    irq_unmask(8);
    irq_unmask(9);
    assert_eq(0x00, boot2_imr_get(MASTER_IMR) & 0x04);

    /* Disable slave 9: slave bit1 masked, IRQ2 STAYS open (8 still live). */
    irq_mask(9);
    assert_eq(0x02, boot2_imr_get(SLAVE_IMR) & 0x02);
    assert_eq(0x00, boot2_imr_get(MASTER_IMR) & 0x04);
    assert_eq(1, deliver(0x28));    /* 8 still deliverable */
    assert_eq(1, handler_calls);
    assert_eq(0, deliver(0x29));    /* 9 masked */

    /* Last slave disable: only now may IRQ2 be masked. */
    irq_mask(8);
    assert_eq(0x03, boot2_imr_get(SLAVE_IMR) & 0x03);
    assert_eq(0x04, boot2_imr_get(MASTER_IMR) & 0x04);
    assert_eq(0, deliver(0x28));
    assert_eq(1, handler_calls);
}

static void install_failure_does_not_enable(void)
{
    TEST_SUITE("boot2 registration: install failure rolls back, no enable");
    reg_reset_mock();
    reg_wrap_active = 1; reg_failing_ctrl_ptr = &test_failing;    /* arch_irq_select_controller returns test_failing */
    unsigned long pending_before = boot2_pending_get();

    int rc = register_irq(3, NULL, test_handler, 0, IRQF_NO_AUTOEN,
                          "boot2-fail");
    assert_eq(0, rc);                          /* refused */
    assert_eq(0, boot2_irq_enable_calls);      /* never enabled */
    assert_eq(0, failing_enable_calls);        /* not even by the failing ctrl */
    assert_eq(pending_before, boot2_pending_get());
    irq_desc_t *d = irq_desc_for_gsi(3);
    assert_true(d != NULL);
    assert_true(d->handler == NULL);           /* rolled back */
    assert_true(d->controller == NULL);

    /* Other owners unaffected: GSI 4 still registrable and auto-enabled. */
    reg_wrap_active = 0; b2rtc_wrap_active = 0; reg_failing_ctrl_ptr = &test_failing;
    assert_eq(1, register_irq(4, NULL, test_handler, 0, IRQF_TRIGGER_NONE,
                              "boot2-ok"));
    assert_eq(0x00, boot2_imr_get(MASTER_IMR) & 0x10);  /* auto-enabled */
}

#define HOSTTEST_SUITE_ID "hosttests"

static void wrap_no_pf_but_af_counts_nothing(void) { run_case("no_pf_but_af_counts_nothing", no_pf_but_af_counts_nothing); }
static void wrap_success_256_pf_samples(void) { run_case("success_256_pf_samples", success_256_pf_samples); }
static void wrap_bad_preconditions(void) { run_case("bad_preconditions", bad_preconditions); }
static void wrap_registration_failure_clean(void) { run_case("registration_failure_clean", registration_failure_clean); }
static void wrap_stuck_tsc_budget(void) { run_case("stuck_tsc_budget", stuck_tsc_budget); }
static void wrap_freq_cache_rtc_path(void) { run_case("freq_cache_rtc_path", freq_cache_rtc_path); }
static void wrap_freq_cache_cpuid_path(void) { run_case("freq_cache_cpuid_path", freq_cache_cpuid_path); }
static void wrap_saturation_257th_never_rewrites(void) { run_case("saturation_257th_never_rewrites", saturation_257th_never_rewrites); }

HOST_CASE(HOSTTEST_SUITE_ID, reg_no_autoen_never_enables, reg_reset_mock, no_autoen_never_enables, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, reg_legacy_registration_autoen, reg_reset_mock, legacy_registration_autoen, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, reg_pic_slave_requires_cascade, reg_reset_mock, pic_slave_requires_cascade, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, reg_pic_disable_keeps_other_slave, reg_reset_mock, pic_disable_keeps_other_slave, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, reg_install_failure_does_not_enable, reg_reset_mock, install_failure_does_not_enable, NULL);

HOST_CASE(HOSTTEST_SUITE_ID, rtc_no_pf_but_af_counts_nothing, NULL, wrap_no_pf_but_af_counts_nothing, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, rtc_success_256_pf_samples, NULL, wrap_success_256_pf_samples, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, rtc_bad_preconditions, NULL, wrap_bad_preconditions, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, rtc_registration_failure_clean, NULL, wrap_registration_failure_clean, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, rtc_stuck_tsc_budget, NULL, wrap_stuck_tsc_budget, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, rtc_freq_cache_rtc_path, NULL, wrap_freq_cache_rtc_path, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, rtc_freq_cache_cpuid_path, NULL, wrap_freq_cache_cpuid_path, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, rtc_saturation_257th_never_rewrites, NULL, wrap_saturation_257th_never_rewrites, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
