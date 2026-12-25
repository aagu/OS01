/* @os01-test
 * id: test_boot_irq_suite
 * layer: host
 * subsystem: intr
 * timing: strict
 * tier: nightly
 * link: boot-irq-suite
 * scenarios: [smp.boot2.context_host, smp.boot2.handoff_host]
 */
/* Aggregated BOOT-2 irq-context & tick-handoff host suite (11 cases). */
#include "test_framework.h"

#include <arch/irq.h>
#include <intr/interrupt.h>
#include <subsys/subsys.h>
/* intr/softirq.h pulls time/timer.h whose timer_t clashes with the
 * host glibc timer_t — declare the consumed surface directly. */
#define TIMER_SIRQ (1<<0)
void softirq_init(void);
void register_softirq(int32_t nr, void (*action)(void *), void *data);
void set_softirq_status(uint64_t status);
void do_softirq(void);
#include <core/bootinfo.h>
#include <arch/x86_64/apic.h>
#include <arch/x86_64/irq_route.h>
#include <arch/x86_64/platform/boot_irq.h>

#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

/* production surfaces */
void x86_64_boot_controllers(const struct boot_context *bootctx);
void x86_64_boot_devices(const struct boot_context *bootctx);
void x86_64_boot_percpu(void);
void arch_boot_percpu(void);
void timer_init(void);
/* timer.h / percpu.h clash with the host libc in this TU: declare the
 * consumed surface directly and read percpu fields via runtime
 * accessors. */
extern volatile uint64_t jiffies;
uint64_t boot2_watchdog(unsigned cpu);
uint64_t boot2_need_resched(unsigned cpu);
unsigned boot2_num_cpus(void);
void boot2_percpu_reset(void);
void *boot2_read_this_cpu(void);
uint32_t arch_irq_isa_to_gsi(uint8_t source);

/* mock surface */
void arch_this_cpu_set(unsigned id);
/* arch_register_subsys (below) is the test's machine-boundary mirror;
 * arch_boot_rsdp lives in arch/x86_64/platform/boot.c which is linked. */
/* select_controller wrap passthrough (link contract from Task 1). */
hw_int_controller_t *__real_arch_irq_select_controller(uint32_t gsi);
hw_int_controller_t *__wrap_arch_irq_select_controller(uint32_t gsi)
{ return __real_arch_irq_select_controller(gsi); }
void boot2_imr_set(uint16_t port, uint8_t v);
uint8_t boot2_imr_get(uint16_t port);
unsigned long boot2_pending_get(void);
extern int boot2_if_flag;
extern unsigned long boot2_irq_enable_calls;
extern unsigned long boot2_account_tick_calls;
void boot2_test_install_gs(void *base);
void boot2_tsc_set(uint64_t v);
extern unsigned long boot2_gs_installs;
extern void (*boot2_gs_install_hook)(void);
extern void (*boot2_sti_hook)(void);
extern struct apic_info_stub { int _; };

/* set_tss_descriptor spy (machine boundary: GDT slot write) */
unsigned long boot2_tss_desc_calls;
void set_tss_descriptor(int sel, void *tss) { (void)sel; (void)tss; boot2_tss_desc_calls++; }
/* x86_task_boot_state (legacy TSS base) — machine boundary. */
void *boot2_fake_boot_tss;
void *x86_task_boot_state(void) { return &boot2_fake_boot_tss; }
/* BSP TSS shadow (task_arch.c is not linked); only its address is used. */
char init_tss[128];
void kpanic(const char *msg, ...);

/* ── orchestrator trace ────────────────────────────────────────── */
enum {
    T_APIC_P3, T_PERCPU, T_CTX, T_TIMER_P4, T_CS_P4, T_LAPIC_P4,
    T_PIT_P4, T_RUNTIME, T_KBD_P5, T_AHCI_P6,
};
static int trace[32], trace_n;
static void tr(int e) { if (trace_n < 32) trace[trace_n++] = e; }

static int boot2_apic_init(void) { tr(T_APIC_P3); return 0; }
static int boot2_timer_init(void) { tr(T_TIMER_P4); timer_init(); return 0; }
static int boot2_cs_init(void) { tr(T_CS_P4); return 0; }
static int boot2_lapic_stub_init(void)
{
    tr(T_LAPIC_P4);
    extern void lapic_timer_init(void);
    lapic_timer_init();      /* BOOT-2: stub install ONLY (no calibrate) */
    return 0;
}
static int boot2_pit_init(void)
{
    tr(T_PIT_P4);
    /* REAL driver entry — registers with IRQF_NO_AUTOEN. */
    extern int pit_init(void);
    return pit_init();
}
static int boot2_kbd_init(void) { tr(T_KBD_P5); return 0; }
static int boot2_ahci_init(void) { tr(T_AHCI_P6); return 0; }

/* Machine boundary: the ELF .subsys_init linker section.  The test
 * mirrors the platform collection (the section is the boundary); the
 * orchestrator, framework and every driver entry point are REAL. */
void arch_register_subsys(void)
{
    register_subsys("apic", boot2_apic_init, SUBSYS_PHASE_3,
                    SUBSYS_FLAG_OPTIONAL);
    register_subsys("timer", boot2_timer_init, SUBSYS_PHASE_4,
                    SUBSYS_FLAG_OPTIONAL);
    register_subsys("clocksource", boot2_cs_init, SUBSYS_PHASE_4,
                    SUBSYS_FLAG_OPTIONAL);
    register_subsys("lapic-timer", boot2_lapic_stub_init, SUBSYS_PHASE_4,
                    SUBSYS_FLAG_OPTIONAL);
    register_subsys("pit", boot2_pit_init, SUBSYS_PHASE_4,
                    SUBSYS_FLAG_OPTIONAL);
    register_subsys("keyboard", boot2_kbd_init, SUBSYS_PHASE_5,
                    SUBSYS_FLAG_OPTIONAL);
    register_subsys("ahci", boot2_ahci_init, SUBSYS_PHASE_6,
                    SUBSYS_FLAG_OPTIONAL);
}

static void ctx_reset_mock(void)
{
    trace_n = 0;
    boot2_if_flag = 0;
    boot2_irq_enable_calls = 0;
    boot2_account_tick_calls = 0;
    boot2_tss_desc_calls = 0;
    boot2_imr_set(0x21, 0xff);
    boot2_imr_set(0xA1, 0xff);
    jiffies = 0;
    boot2_percpu_reset();
    arch_this_cpu_set(0);
    struct irq_gsi_range r = { .base = 0, .count = 24 };
    irq_registry_init_ranges(&r, 1);
    x86_irq_routes_init(&r, 1);
    softirq_init();
    timer_init();
    boot2_tsc_set(0);
}

static void record_runtime_open(void) { tr(T_RUNTIME); }

static void run_orchestrator(void)
{
    struct boot_context bootctx;
    memset(&bootctx, 0, sizeof(bootctx));
    bootctx.firmware.acpi_rsdp = 0x1234;
    x86_64_boot_controllers(&bootctx);
    arch_boot_percpu();
    x86_64_boot_devices(&bootctx);
}

static void orchestrator_order(void)
{
    (void)("boot2 context: orchestrator phase order");
    ctx_reset_mock();
    boot2_sti_hook = record_runtime_open;
    /* apic_info: two enabled LAPIC entries (BSP + one AP). */
    static lapic_entry_t boot2_lapics[2];
    memset(boot2_lapics, 0, sizeof(boot2_lapics));
    memset(&apic_info, 0, sizeof(apic_info));
    apic_info.lapics = boot2_lapics;
    apic_info.lapic_count = 2;
    apic_info.lapics[0].flags = 1;
    apic_info.lapics[1].flags = 1;
    apic_info.lapics[0].apic_id = 0;
    apic_info.lapics[1].apic_id = 2;

    run_orchestrator();

    int pos_apic = -1, pos_runtime = -1, pos_pit = -1, pos_kbd = -1,
        pos_ahci = -1, pos_timer = -1;
    for (int k = 0; k < trace_n; k++) {
        if (trace[k] == T_APIC_P3) pos_apic = k;
        if (trace[k] == T_PIT_P4) pos_pit = k;
        if (trace[k] == T_TIMER_P4) pos_timer = k;
        if (trace[k] == T_RUNTIME) pos_runtime = k;
        if (trace[k] == T_KBD_P5) pos_kbd = k;
        if (trace[k] == T_AHCI_P6) pos_ahci = k;
    }
    assert_true(pos_apic >= 0);
    assert_true(pos_timer > pos_apic);
    assert_true(pos_pit > pos_timer);
    assert_true(pos_runtime > pos_pit);   /* PIT start INSIDE runtime-open */
    assert_true(pos_runtime >= 0);
    assert_true(pos_kbd > pos_runtime);   /* phase5 after runtime open */
    assert_true(pos_ahci > pos_kbd);
    /* The first sti happens INSIDE runtime-open, after PIT start. */
    assert_eq(1, (int)boot2_irq_enable_calls);
    /* BOOT-1 percpu done exactly once, before phase 4 drivers ran. */
    assert_eq(1, (int)boot2_gs_installs);
    assert_eq(2, (int)boot2_num_cpus());
    assert_true(boot2_if_flag == 1);      /* runtime open → IRQs on */
    assert_true(x86_boot_irq_runtime_opened());
    assert_true(x86_boot_irq_calibration_allowed() == false);
}

static void pit_masked_before_runtime(void)
{
    (void)("boot2 context: PIT masked through prepare/RTC stages");
    ctx_reset_mock();
    static lapic_entry_t pit_lapics[1];
    memset(pit_lapics, 0, sizeof(pit_lapics));
    memset(&apic_info, 0, sizeof(apic_info));
    apic_info.lapics = pit_lapics;
    apic_info.lapic_count = 1;
    apic_info.lapics[0].flags = 1;
    /* Only phase 3 + percpu + context: stop before runtime open by
     * driving the pieces directly (real functions). */
    register_subsys("apic", boot2_apic_init, SUBSYS_PHASE_3, 0);
    subsys_init_phase(3);
    x86_64_boot_percpu();
    x86_boot_irq_context_prepare();

    /* PIT route masked even after phase4's prepare. */
    struct irq_gsi_range r = { .base = 0, .count = 24 };
    (void)r;
    subsys_init_phase(4);
    assert_eq(0x01, boot2_imr_get(0x21) & 0x01);   /* PIT still masked */
    /* A delivered edge cannot tick through a masked route. */
    uint64_t j0 = jiffies;
    arch_irq_dispatch(&(pt_regs_t){0}, 0x20);
    assert_eq(j0, jiffies);
    assert_eq(0, (int)boot2_account_tick_calls);
    assert_eq(0, boot2_if_flag);                   /* still IF=0 */
}

static int softirq_ran;
static void boot2_softirq_action(void *d) { (void)d; softirq_ran++; }

static void runtime_first_tick_effects(void)
{
    (void)("boot2 context: first runtime tick chain");
    ctx_reset_mock();
    static lapic_entry_t pit_lapics[1];
    memset(pit_lapics, 0, sizeof(pit_lapics));
    memset(&apic_info, 0, sizeof(apic_info));
    apic_info.lapics = pit_lapics;
    apic_info.lapic_count = 1;
    apic_info.lapics[0].flags = 1;
    run_orchestrator();
    assert_eq(1, boot2_if_flag);

    /* Softirq action registered through the REAL framework. */
    static int softirq_ran;
    register_softirq(TIMER_SIRQ, boot2_softirq_action, NULL);

    uint64_t j0 = jiffies;
    arch_irq_dispatch(&(pt_regs_t){0}, 0x20);   /* one real PIT delivery */

    assert_eq(j0 + 1, jiffies);
    assert_eq(1, (int)boot2_watchdog(0));
    assert_eq(1, (int)boot2_need_resched(0));
    assert_eq(1, (int)boot2_account_tick_calls);
    /* First tick: no timer expires yet (timer head has no expiry). */
    assert_eq(0, softirq_ran);
}

static void pre_gs_poison(void)
{
    (void)("boot2 context: pre-GS access traps");
    pid_t pid = fork();
    if (pid == 0) {
        /* Fresh process: GS never installed; a GS read must trap. */
        void *c = boot2_read_this_cpu();
        (void)c;            /* must never get here */
        _exit(0);
    }
    int st = 0;
    waitpid(pid, &st, 0);
    assert_true(WIFSIGNALED(st));           /* poison fired */
    assert_true(WTERMSIG(st) == SIGILL || WTERMSIG(st) == SIGTRAP);
}

static void late_facade_verify_only(void)
{
    (void)("boot2 context: late arch_boot_percpu verifies only");
    ctx_reset_mock();
    static lapic_entry_t pit_lapics[1];
    memset(pit_lapics, 0, sizeof(pit_lapics));
    memset(&apic_info, 0, sizeof(apic_info));
    apic_info.lapics = pit_lapics;
    apic_info.lapic_count = 1;
    apic_info.lapics[0].flags = 1;
    run_orchestrator();
    unsigned long installs_mid = boot2_gs_installs;
    uint32_t cpus_mid = boot2_num_cpus();

    /* Late public facade: must NOT reconstruct or reinstall. */
    arch_boot_percpu();
    assert_eq(cpus_mid, boot2_num_cpus());
    assert_eq(installs_mid, boot2_gs_installs);   /* no second GS install */
}


/* ── tick_handoff cases (from test_boot_tick_handoff.c) ── */
#include <setjmp.h>
extern uint64_t boot2_clocksource_freq;
extern uint64_t boot2_rdtscp_value;
extern void (*boot2_kpanic_hook)(void);
/* production surfaces */
bool arch_tick_start(void);
void lapic_timer_calibrate(void);
bool lapic_timer_start(uint32_t freq_hz);
void lapic_timer_set_premeasured(uint64_t hz);
void lapic_timer_init(void);
int pit_init(void);
int pit_start(void);
bool pit_prepared(void);

/* mock surface */
extern int boot2_if_flag;
extern unsigned long boot2_irq_enable_calls;
extern unsigned long boot2_account_tick_calls;
extern int boot2_tsc_frozen;
extern int boot2_cpu_id15_answer;
uint32_t boot2_lapic_get(uint32_t offset);
void boot2_lapic_reset(void);




void boot2_rtc_ctx_prepare(void);

extern uint8_t boot2_cmos_regs[16];
extern int boot2_cmos_periodic;

/* test knobs (defined in the runtime, read by shadowed headers) */



/* wrap passthrough (link contract from Task 1; this suite drives the
 * real selection). */
hw_int_controller_t *__real_arch_irq_select_controller(uint32_t gsi);


static void th_reset_mock(void)
{
    boot2_if_flag = 0;
    boot2_irq_enable_calls = 0;
    boot2_account_tick_calls = 0;
    boot2_tsc_frozen = 0;
    boot2_cpu_id15_answer = 0;
    boot2_clocksource_freq = 0;
    boot2_rdtscp_value = 0;
    boot2_imr_set(0x21, 0xff);
    boot2_imr_set(0xA1, 0xff);
    memset(boot2_cmos_regs, 0, sizeof(boot2_cmos_regs));
    boot2_cmos_periodic = 0;
    boot2_lapic_reset();
    boot2_percpu_reset();
    /* fresh percpu + context state for this child */
    struct irq_gsi_range r = { .base = 0, .count = 24 };
    irq_registry_init_ranges(&r, 1);
    x86_irq_routes_init(&r, 1);
    boot2_rtc_ctx_prepare();
}

static void handoff_success_lapic(void)
{
    (void)("boot2 handoff: LAPIC success keeps PIT masked");
    th_reset_mock();
    assert_eq(0, pit_init());
    assert_eq(0, pit_start());          /* PIT is the running source */
    lapic_timer_set_premeasured(1000000);
    lapic_timer_calibrate();            /* premeasure path: hz ready */
    boot2_if_flag = 1;                  /* entry IF=1 must be restored */

    assert_eq(true, arch_tick_start());

    /* LAPIC running: LVT unmasked with periodic bit. */
    uint32_t lvt = boot2_lapic_get(0x320);
    assert_eq(0, lvt & (1u << 16));     /* unmasked */
    assert_true(lvt & (1u << 17));      /* periodic */
    /* PIT stayed masked through the handoff. */
    assert_eq(0x01, boot2_imr_get(0x21) & 0x01);
    /* Accounting published exactly once (the handoff, not a per-tick). */
    assert_eq(1, (int)boot2_account_tick_calls);
    assert_eq(1, boot2_if_flag);        /* entry IF restored */
}

static void handoff_fallback_pit(void)
{
    (void)("boot2 handoff: LAPIC failure re-unmasks the PIT");
    th_reset_mock();
    assert_eq(0, pit_init());
    assert_eq(0, pit_start());
    /* No premeasure, clocksource=0 → TSC window skipped → uncalibrated
     * LAPIC → start refuses. */
    boot2_if_flag = 0;

    assert_eq(false, arch_tick_start());

    /* LAPIC stopped/masked after the failed attempt. */
    assert_true((boot2_lapic_get(0x320) & (1u << 16)) != 0);
    /* PIT is the valid fallback: unmasked, accounting published once. */
    assert_eq(0x00, boot2_imr_get(0x21) & 0x01);
    assert_eq(1, (int)boot2_account_tick_calls);
    assert_eq(0, boot2_if_flag);
}

static int fatal_hit;
static jmp_buf fatal_jb;

static void fatal_jmp_back(void) { longjmp(fatal_jb, 1); }


static void handoff_no_pit_fatal(void)
{
    (void)("boot2 handoff: no prepared PIT is fatal, no publish");
    th_reset_mock();
    /* pit_init deliberately NOT called. */
    lapic_timer_set_premeasured(0);
    boot2_clocksource_freq = 0;
    boot2_kpanic_hook = fatal_jmp_back;
    if (setjmp(fatal_jb) == 0) {
        fatal_hit = 1;
        arch_tick_start();
        fatal_hit = 0;                  /* no fatal: protocol violation */
    } else {
        fatal_hit = 2;                  /* fatal captured */
    }
    assert_eq(2, fatal_hit);
    assert_eq(0, (int)boot2_account_tick_calls);   /* never published */
}

static void calibrate_bounded_stuck_tsc(void)
{
    (void)("boot2 handoff: stuck TSC ends within the pause budget");
    th_reset_mock();
    assert_eq(0, pit_init());
    /* TSC window path: clocksource gives a frequency, premeasure empty. */
    boot2_clocksource_freq = 1000000000;
    lapic_timer_set_premeasured(0);
    boot2_tsc_frozen = 1;               /* TSC never advances */

    /* The OLD unbounded loop hangs here; the bounded budget must return
     * with the LAPIC still uncalibrated (hz=0 → start refuses). */
    lapic_timer_calibrate();
    assert_eq(false, lapic_timer_start(100));
    assert_true((boot2_lapic_get(0x320) & (1u << 16)) != 0);
    boot2_tsc_frozen = 0;
}

static void start_rejects_zero_freq(void)
{
    (void)("boot2 handoff: lapic_timer_start rejects freq=0");
    th_reset_mock();
    assert_eq(0, pit_init());
    lapic_timer_set_premeasured(1000000);
    lapic_timer_calibrate();
    /* A zero/overflowing argument must fail WITHOUT unmasking. */
    assert_eq(false, lapic_timer_start(0));
    assert_true((boot2_lapic_get(0x320) & (1u << 16)) != 0);
    /* The good path still works and leaves the timer unmasked. */
    assert_eq(true, lapic_timer_start(100));
    assert_eq(0, boot2_lapic_get(0x320) & (1u << 16));
}

static void div2_semantics_compat(void)
{
    (void)("boot2 handoff: ÷2 decrement-rate semantics unchanged");
    th_reset_mock();
    assert_eq(0, pit_init());
    /* premeasure path: lapic_timer_hz == premeasured (÷2-folded). */
    lapic_timer_set_premeasured(1000000);
    lapic_timer_calibrate();
    assert_eq(true, lapic_timer_start(100));
    /* init_count = hz / freq = 10000. */
    assert_eq(10000u, boot2_lapic_get(0x380));
    assert_eq(0u, boot2_lapic_get(0x3E0));   /* divisor 0 = ÷2 preserved */
}


static void run_isolated_case(void (*fn)(void))
{
    fflush(stdout);
    pid_t pid = fork();
    assert_true(pid >= 0);
    if (pid == 0) {
        alarm(10);
        setbuf(stdout, NULL);
        fn();
        fflush(stdout);
        _exit(__test_stats.failed ? 1 : 0);
    }
    int st = 0;
    waitpid(pid, &st, 0);
    assert_true(WIFEXITED(st) && WEXITSTATUS(st) == 0);
}

static void fn_orchestrator_order(void) { run_isolated_case(orchestrator_order); }
static void fn_pit_masked_before_runtime(void) { run_isolated_case(pit_masked_before_runtime); }
static void fn_runtime_first_tick_effects(void) { run_isolated_case(runtime_first_tick_effects); }
static void fn_pre_gs_poison(void) { run_isolated_case(pre_gs_poison); }
static void fn_late_facade_verify_only(void) { run_isolated_case(late_facade_verify_only); }
static void fn_handoff_success_lapic(void) { run_isolated_case(handoff_success_lapic); }
static void fn_handoff_fallback_pit(void) { run_isolated_case(handoff_fallback_pit); }
static void fn_handoff_no_pit_fatal(void) { run_isolated_case(handoff_no_pit_fatal); }
static void fn_calibrate_bounded_stuck_tsc(void) { run_isolated_case(calibrate_bounded_stuck_tsc); }
static void fn_start_rejects_zero_freq(void) { run_isolated_case(start_rejects_zero_freq); }
static void fn_div2_semantics_compat(void) { run_isolated_case(div2_semantics_compat); }

HOST_CASE(boot_irq_suite, orchestrator_order, NULL, fn_orchestrator_order, NULL);
HOST_CASE(boot_irq_suite, pit_masked_before_runtime, NULL, fn_pit_masked_before_runtime, NULL);
HOST_CASE(boot_irq_suite, runtime_first_tick_effects, NULL, fn_runtime_first_tick_effects, NULL);
HOST_CASE(boot_irq_suite, pre_gs_poison, NULL, fn_pre_gs_poison, NULL);
HOST_CASE(boot_irq_suite, late_facade_verify_only, NULL, fn_late_facade_verify_only, NULL);
HOST_CASE(boot_irq_suite, handoff_success_lapic, NULL, fn_handoff_success_lapic, NULL);
HOST_CASE(boot_irq_suite, handoff_fallback_pit, NULL, fn_handoff_fallback_pit, NULL);
HOST_CASE(boot_irq_suite, handoff_no_pit_fatal, NULL, fn_handoff_no_pit_fatal, NULL);
HOST_CASE(boot_irq_suite, calibrate_bounded_stuck_tsc, NULL, fn_calibrate_bounded_stuck_tsc, NULL);
HOST_CASE(boot_irq_suite, start_rejects_zero_freq, NULL, fn_start_rejects_zero_freq, NULL);
HOST_CASE(boot_irq_suite, div2_semantics_compat, NULL, fn_div2_semantics_compat, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
