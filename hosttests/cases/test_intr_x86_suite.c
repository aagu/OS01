/* @os01-test
 * id: test_intr_x86_suite
 * layer: host
 * subsystem: intr
 * timing: strict
 * tier: nightly
 * link: intr-x86-suite
 * framework: none
 * scenarios: [intr.intr.irq_x86, intr.intr.decode_x86]
 */
/* Real x86 IRQ backend/adapters/business; spies stop only hardware or fatal paths. */
#include <test_framework.h>
#include <setjmp.h>
#include <string.h>
#include <arch/intr.h>
#include <arch/x86_64/intr_decode.h>
#include <arch/x86_64/intr_dispatch.h>
static jmp_buf bad_jb;
static int bad_calls;
__attribute__((noreturn)) void arch_intr_bad_event(const struct intr_event *e,
                                                   pt_regs_t *r) {
    bad_calls++;
    longjmp(bad_jb, 1);
}
void x86_handle_debug(pt_regs_t *r, uint64_t e) { __builtin_trap(); }
void x86_handle_nmi(pt_regs_t *r, uint64_t e) { __builtin_trap(); }
void x86_handle_int3(pt_regs_t *r, uint64_t e) { __builtin_trap(); }
void x86_handle_overflow(pt_regs_t *r, uint64_t e) { __builtin_trap(); }
void x86_handle_bounds(pt_regs_t *r, uint64_t e) { __builtin_trap(); }
void x86_handle_dev_not_available(pt_regs_t *r, uint64_t e) { __builtin_trap(); }
void x86_handle_double_fault(pt_regs_t *r, uint64_t e) { __builtin_trap(); }
void x86_handle_coprocessor_segment_overrun(pt_regs_t *r, uint64_t e) {
    __builtin_trap();
}
void x86_handle_invalid_TSS(pt_regs_t *r, uint64_t e) { __builtin_trap(); }
void x86_handle_segment_not_present(pt_regs_t *r, uint64_t e) { __builtin_trap(); }
void x86_handle_stack_segment_fault(pt_regs_t *r, uint64_t e) { __builtin_trap(); }
void x86_handle_x87_FPU_error(pt_regs_t *r, uint64_t e) { __builtin_trap(); }
void x86_handle_alignment_check(pt_regs_t *r, uint64_t e) { __builtin_trap(); }
void x86_handle_machine_check(pt_regs_t *r, uint64_t e) { __builtin_trap(); }
void x86_handle_SIMD_exception(pt_regs_t *r, uint64_t e) { __builtin_trap(); }
void x86_handle_virtualization_exception(pt_regs_t *r, uint64_t e) { __builtin_trap(); }
void x86_handle_divide_error(pt_regs_t *r, uint64_t e) { __builtin_trap(); }
void x86_handle_undefined_opcode(pt_regs_t *r, uint64_t e) { __builtin_trap(); }
void x86_handle_general_protection(pt_regs_t *r, uint64_t e) { __builtin_trap(); }
void x86_handle_page_fault(pt_regs_t *r, uint64_t e, uint64_t a) { __builtin_trap(); }

#include <arch/irq.h>
#include <intr/interrupt.h>
#include <arch/x86_64/pic.h>
extern void generic_intr_dispatch(pt_regs_t *, uint64_t);
void ipi_init(void);
void irq_test_cpu(unsigned);
uint64_t irq_test_need(void), irq_test_watchdog(void), irq_test_gen(void);
int g_log_level = 0;
void _log_info_impl(const char *f, ...) { __builtin_trap(); }
void _log_err_impl(const char *f, ...) { __builtin_trap(); }
static unsigned disabled, eois, ticks, accounts, softirqs, flushes;
static uint64_t gen_at_eoi, need_at_eoi;
static unsigned trace[16], trace_n;
static uint64_t seen_vector, seen_param;
static pt_regs_t *seen_regs;
static void record(unsigned n) {
    if (trace_n < 16)
        trace[trace_n++] = n;
}
void arch_local_irq_disable(void) {
    disabled++;
    record(1);
}
void arch_outb(uint16_t p, uint8_t v) {
    assert_eq(0x20, v);
    record(p);
}
uint8_t arch_inb(uint16_t p) { return 0; }
void lapic_eoi(void) {
    eois++;
    gen_at_eoi = irq_test_gen();
    need_at_eoi = irq_test_need();
    record(9);
}
void tick_handler(bool in_user) {
    (void)in_user;
    ticks++;
    record(3);
}
void sched_account_tick(bool in_user) {
    (void)in_user;
    accounts++;
    record(4);
}
void set_softirq_status(uint64_t s) {
    softirqs++;
    record(5);
}
void irq_test_flush_tlb(void) {
    flushes++;
    record(6);
}
static void handler(uint64_t v, uint64_t p, pt_regs_t *r) {
    seen_vector = v;
    seen_param = p;
    seen_regs = r;
    record(2);
}
static void ack(uint64_t v) {
    assert_eq(seen_vector, v);
    record(7);
}
static hw_int_controller_t controller = {.ack = ack};
static void reset(void) {
    bad_calls = disabled = eois = ticks = accounts = softirqs = flushes = trace_n = 0;
    seen_vector = seen_param = 0;
    seen_regs = 0;
    for (uint32_t i = 0; i < 24; i++) {
        irq_desc_t *d = irq_desc_for_gsi(i);
        if (d) memset(d, 0, sizeof(*d));
    }
    struct irq_gsi_range r = { .base = 0, .count = 24 };
    irq_registry_init_ranges(&r, 1);
    memset(intr_handler_table, 0, sizeof(void *) * 256);
    memset(intr_handler_param, 0, sizeof(void *) * 256);
    irq_test_cpu(0);
}
static void expect_bad(struct intr_event *, pt_regs_t *);
static void enter(pt_regs_t *r, uint64_t v) {
    if ((v >= 0x20 && v <= 0x37) || v == 0x39)
        arch_irq_dispatch(r, v);
    else if (v == 0x40 || v == 0x41)
        generic_intr_dispatch(r, v);
    else
        x86_irq_entry(r, v);
}
TEST_FUNC(all_28_irq_vectors_both_origins) {
    static const uint64_t vectors[] = {0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26,
                                       0x27, 0x28, 0x29, 0x2a, 0x2b, 0x2c, 0x2d,
                                       0x2e, 0x2f, 0x30, 0x31, 0x32, 0x33, 0x34,
                                       0x35, 0x36, 0x37, 0x38, 0x40, 0x41, 0xff};
    for (unsigned cpl = 0; cpl <= 3; cpl += 3)
        for (unsigned i = 0; i < 28; i++) {
            uint64_t v = vectors[i];
            pt_regs_t r = {.cs = 8 + cpl};
            struct intr_event e;
            reset();
            x86_intr_decode_irq(&e, &r, v);
            assert_eq(INTR_IRQ, e.kind);
            assert_eq(cpl ? INTR_ORIGIN_USER : INTR_ORIGIN_KERNEL, e.origin);
            assert_eq(INTR_REASON_OTHER, e.reason);
            assert_eq(INTR_ACCESS_UNKNOWN, e.access);
            assert_false(e.fault_addr_valid);
            assert_eq(0, e.fault_addr);
            assert_eq(v, e.native_vector);
            assert_eq(0, e.native_status);
            assert_eq(0, e.native_address);
            if (v <= 0x37) {
                irq_desc_t *desc = irq_desc_for_gsi(v - 0x20);
                if (desc) {
                    desc->handler = handler;
                    desc->parameter = 0x123456789abcdef0ULL;
                    desc->controller = &controller;
                }
            }
            if (v == 0x40 || v == 0x41) {
                intr_handler_table[v] = handler;
                intr_handler_param[v] = (void *)0xfedcba9876543210ULL;
            }
            intr_handler_table[0xff] = handler;
            if (!setjmp(bad_jb))
                enter(&r, v);
            assert_eq(0, bad_calls);
            if (v <= 0x37) {
                assert_eq(3, trace_n);
                assert_eq(1, trace[0]);
                assert_eq(2, trace[1]);
                assert_eq(7, trace[2]);
                assert_eq(0x123456789abcdef0ULL, seen_param);
            }
            if (v == 0x40 || v == 0x41) {
                assert_eq(1, trace_n);
                assert_eq(2, trace[0]);
                assert_eq(0xfedcba9876543210ULL, seen_param);
            }
            if (v <= 0x37 || v == 0x40 || v == 0x41) {
                assert_eq(v, seen_vector);
                assert_true(seen_regs == &r);
            }
            assert_eq(v == 0x38 ? 1 : 0, eois);
            if (v == 0xff) {
                assert_eq(0, trace_n);
                assert_eq(0, disabled);
            }
            for (unsigned unknown = 1; unknown <= 2; unknown++) {
                reset();
                r.cs = unknown;
                x86_intr_decode_irq(&e, &r, v);
                assert_eq(INTR_ORIGIN_UNKNOWN, e.origin);
                expect_bad(&e, &r);
            }
        }
}
TEST_FUNC(device_controller_ack_ownership) {
    pt_regs_t r = {.cs = 8};
    reset();
    irq_desc_t *d8 = irq_desc_for_gsi(8);
    d8->controller = get_pic_controller();
    d8->handler = handler;
    arch_irq_dispatch(&r, 0x28);
    assert_eq(4, trace_n);
    assert_eq(1, trace[0]);
    assert_eq(2, trace[1]);
    assert_eq(0xa0, trace[2]);
    assert_eq(0x20, trace[3]);
    reset();
    irq_desc_t *d0 = irq_desc_for_gsi(0);
    d0->controller = get_pic_controller();
    arch_irq_dispatch(&r, 0x20);
    assert_eq(2, trace_n);
    assert_eq(0x20, trace[1]);
    reset();
    d0 = irq_desc_for_gsi(0);
    d0->handler = handler;
    arch_irq_dispatch(&r, 0x20);
    assert_eq(2, trace_n);
    assert_eq(2, trace[1]);
    reset();
    arch_irq_dispatch(&r, 0x20);
    assert_eq(1, trace_n);
    assert_eq(0, eois);
}
TEST_FUNC(local_handler_eoi_ownership) {
    pt_regs_t r = {.cs = 8};
    reset();
    x86_irq_entry(&r, 0x38);
    assert_eq(1, ticks);
    assert_eq(0, accounts);
    assert_eq(1, eois);
    assert_eq(3, trace[0]);
    assert_eq(9, trace[1]);
    reset();
    irq_test_cpu(1);
    x86_irq_entry(&r, 0x38);
    assert_eq(0, ticks);
    assert_eq(1, accounts);
    assert_eq(1, softirqs);
    assert_eq(1, irq_test_need());
    assert_eq(1, irq_test_watchdog());
    assert_eq(1, eois);
    assert_eq(9, trace[2]);
    reset();
    ipi_init();
    generic_intr_dispatch(&r, 0x40);
    assert_eq(1, flushes);
    assert_eq(101, irq_test_gen());
    assert_eq(101, gen_at_eoi);
    assert_eq(1, eois);
    assert_eq(6, trace[0]);
    assert_eq(9, trace[1]);
    reset();
    ipi_init();
    generic_intr_dispatch(&r, 0x41);
    assert_eq(1, irq_test_need());
    assert_eq(1, need_at_eoi);
    assert_eq(100, irq_test_gen());
    assert_eq(0, flushes);
    assert_eq(1, eois);
    reset();
    generic_intr_dispatch(&r, 0x40);
    generic_intr_dispatch(&r, 0x41);
    assert_eq(0, eois);
    assert_eq(0, trace_n);
}
static void expect_bad(struct intr_event *e, pt_regs_t *r) {
    bad_calls = 0;
    if (!setjmp(bad_jb)) {
        arch_intr_handle_irq(e, r);
        assert_true(false);
    }
    assert_eq(1, bad_calls);
    assert_eq(0, trace_n);
}
TEST_FUNC(backend_revalidates_every_field_and_vector) {
    pt_regs_t r = {.cs = 8};
    struct intr_event good, e;
    reset();
    x86_intr_decode_irq(&good, &r, 0xff);
#define BAD(field, value)                                                                \
    do {                                                                                 \
        e = good;                                                                        \
        e.field = value;                                                                 \
        expect_bad(&e, &r);                                                              \
    } while (0)
    BAD(kind, INTR_SYNC);
    BAD(origin, INTR_ORIGIN_USER);
    BAD(reason, INTR_REASON_MEMORY);
    BAD(access, INTR_ACCESS_READ);
    BAD(fault_addr_valid, true);
    BAD(fault_addr, 1);
    BAD(native_status, 1);
    BAD(native_address, 1);
#undef BAD
    static const uint64_t bad[] = {0,    14,   0x1f, 0x3a,      0x3f,
                                   0x80, 0xfe, 0x100, UINT64_MAX};
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        x86_intr_decode_irq(&e, &r, bad[i]);
        expect_bad(&e, &r);
    }
    for (unsigned c = 1; c <= 2; c++) {
        r.cs = c;
        x86_intr_decode_irq(&e, &r, 0xff);
        assert_eq(INTR_ORIGIN_UNKNOWN, e.origin);
        expect_bad(&e, &r);
    }
    expect_bad(0, &r);
    expect_bad(&good, 0);
}
TEST_FUNC(neutral_lookup_keeps_bounds_and_registration_semantics) {
    pt_regs_t r = {.cs = 8};
    reset();
    intr_handler_table[0x7e] = handler;
    intr_handler_param[0x7e] = (void *)0x1234;
    x86_handle_registered_irq(&r, 0x7e);
    assert_eq(0x7e, seen_vector);
    assert_eq(0x1234, seen_param);
    assert_true(seen_regs == &r);
    assert_eq(1, trace_n);
    assert_eq(0, eois);
    x86_handle_registered_irq(&r, 256);
    x86_handle_registered_irq(&r, UINT64_MAX);
    assert_eq(1, trace_n);
    assert_eq(0, bad_calls);
}
TEST_FUNC(adapter_wrong_family_and_null_rejected) {
    void (*adapters[])(pt_regs_t *, uint64_t) = {arch_irq_dispatch, generic_intr_dispatch,
                                                 x86_irq_entry};
    static const uint64_t v[] = {0x20, 0x38, 0x40, 0x41, 0xff, 0x80, 0x100, UINT64_MAX};
    pt_regs_t r = {.cs = 8};
    for (unsigned a = 0; a < 3; a++) {
        reset();
        if (!setjmp(bad_jb)) {
            adapters[a](0, a == 0 ? 0x20 : a == 1 ? 0x40 : 0x38);
            assert_true(false);
        }
        assert_eq(1, bad_calls);
        for (unsigned i = 0; i < sizeof v / sizeof v[0]; i++) {
            bool valid = a == 0   ? v[i] == 0x20
                         : a == 1 ? (v[i] == 0x40 || v[i] == 0x41)
                                  : (v[i] == 0x38 || v[i] == 0xff);
            if (valid)
                continue;
            reset();
            if (!setjmp(bad_jb)) {
                adapters[a](&r, v[i]);
                assert_true(false);
            }
            assert_eq(1, bad_calls);
            assert_eq(0, trace_n);
        }
    }
}

/* =========================================================================
 * Folded from test_intr_decode_x86.c: x86_64 normalized interrupt decoder
 * ========================================================================= */
#include "../mock/intr_dispatch/x86_vectors_lit.h"

/* ── Independent expectation tables ────────────────────────────── */

/* spec §6.1: vector → reason. */
struct x86_vector_expect {
    uint64_t          vector;
    enum intr_reason  reason;
    const char       *name;
};

static const struct x86_vector_expect k_x86_vector_table[] = {
    { 0, INTR_REASON_ARITHMETIC, "vector 0" },
    { 1, INTR_REASON_OTHER, "vector 1" },
    { 2, INTR_REASON_OTHER, "vector 2" },
    { 3, INTR_REASON_OTHER, "vector 3" },
    { 4, INTR_REASON_ARITHMETIC, "vector 4" },
    { 5, INTR_REASON_ARITHMETIC, "vector 5" },
    { 6, INTR_REASON_ILLEGAL, "vector 6" },
    { 7, INTR_REASON_ARITHMETIC, "vector 7" },
    { 8, INTR_REASON_OTHER, "vector 8" },
    { 9, INTR_REASON_ARITHMETIC, "vector 9" },
    { 10, INTR_REASON_PROTECTION, "vector 10" },
    { 11, INTR_REASON_PROTECTION, "vector 11" },
    { 12, INTR_REASON_PROTECTION, "vector 12" },
    { 13, INTR_REASON_PROTECTION, "vector 13" },
    { 14, INTR_REASON_MEMORY, "vector 14" },
    { 16, INTR_REASON_ARITHMETIC, "vector 16" },
    { 17, INTR_REASON_PROTECTION, "vector 17" },
    { 18, INTR_REASON_OTHER, "vector 18" },
    { 19, INTR_REASON_ARITHMETIC, "vector 19" },
    { 20, INTR_REASON_PROTECTION, "vector 20" },
};

/* spec §6.1: saved CS privilege level → origin.  The RPL bits are
 * the low two bits of the selector. */
struct x86_cpl_expect {
    uint64_t         cs;
    enum intr_origin origin;
    const char      *name;
};

static const struct x86_cpl_expect k_x86_cpl_table[] = {
    { 0x08, INTR_ORIGIN_KERNEL,  "CPL 0 (kernel CS)"  },
    { 0x2B, INTR_ORIGIN_USER,    "CPL 3 (user CS)"    },
    { 0x09, INTR_ORIGIN_UNKNOWN, "CPL 1"              },
    { 0x0A, INTR_ORIGIN_UNKNOWN, "CPL 2"              },
};

/* spec §6.1: #PF error code → access.  Bit 4 = I/D (instruction
 * fetch), bit 1 = W/R (write).  I/D wins over W/R. */
struct x86_pf_access_expect {
    uint64_t        error_code;
    enum intr_access access;
    const char     *name;
};

static const struct x86_pf_access_expect k_x86_pf_access_table[] = {
    { 0x00, INTR_ACCESS_READ,  "data, read"          },
    { 0x02, INTR_ACCESS_WRITE, "data, write"         },
    { 0x10, INTR_ACCESS_EXEC,  "instruction fetch"   },
    { 0x12, INTR_ACCESS_EXEC,  "I/D wins over W/R"   },
};

/* Constants of the contract, spelled out here so the test does not
 * depend on any production decoder symbol. */
#define X86_CS_KERNEL 0x08ULL
#define X86_CS_USER   0x2BULL

#define X86_CR2_ZERO      0ULL
#define X86_CR2_SOME      0x0000123456789000ULL
#define X86_ERRCODE_ZERO  0ULL

/* #PF error-code U/S bit (bit 2): set when the faulting access targets
 * a user address.  It NEVER decides the origin — only the saved CS
 * does. */
#define X86_PF_ERROR_USER 0x04ULL

/* ── Helpers ───────────────────────────────────────────────────── */

static void fill_regs(pt_regs_t *regs, uint64_t cs)
{
    for (unsigned i = 0; i < sizeof(*regs) / sizeof(uint64_t); i++) {
        ((uint64_t *)regs)[i] = 0;
    }
    regs->cs = cs;
}

/* Member-by-member comparison of the normalized event against the
 * expectation table row.  Every assertion carries the row label, so a
 * failure names the row (vector / CPL / error code) instead of only the
 * expression. */
static void check_event(const struct intr_event *ev,
                        enum intr_kind kind,
                        enum intr_origin origin,
                        enum intr_reason reason,
                        enum intr_access access,
                        bool fault_addr_valid,
                        uint64_t fault_addr,
                        uint64_t native_vector,
                        uint64_t native_status,
                        uint64_t native_address,
                        const char *label)
{
    assert_eq_lbl(kind,                ev->kind,                label);
    assert_eq_lbl(origin,              ev->origin,              label);
    assert_eq_lbl(reason,              ev->reason,              label);
    assert_eq_lbl(access,              ev->access,              label);
    assert_eq_lbl(fault_addr_valid,    ev->fault_addr_valid,    label);
    assert_eq_lbl(fault_addr,          ev->fault_addr,          label);
    assert_eq_lbl(native_vector,       ev->native_vector,       label);
    assert_eq_lbl(native_status,       ev->native_status,       label);
    assert_eq_lbl(native_address,      ev->native_address,      label);
}

/* ── Case: x86_vectors_and_cpl ────────────────────────────────── */

static void case_x86_vectors_and_cpl(void)
{
    pt_regs_t regs;

    TEST_SUITE("x86_vectors_and_cpl");

    /* Every installed vector, CPL and raw error payload is independent. */
    for (unsigned c = 0; c < sizeof(k_x86_cpl_table) / sizeof(k_x86_cpl_table[0]); c++) {
        for (unsigned i = 0; i < sizeof(k_x86_vector_table) / sizeof(k_x86_vector_table[0]); i++) {
            const struct x86_vector_expect *e = &k_x86_vector_table[i];
            struct intr_event ev;
            uint64_t error = 0x12340000ULL + e->vector;
            fill_regs(&regs, k_x86_cpl_table[c].cs);
            x86_intr_decode(&ev, &regs, e->vector, error, X86_CR2_SOME);
            enum intr_access access = INTR_ACCESS_UNKNOWN;
            if (e->vector == 14)
                access = INTR_ACCESS_WRITE; /* literal error low bits = 14 */
            check_event(&ev, INTR_SYNC, k_x86_cpl_table[c].origin, e->reason,
                        access, e->vector == 14,
                        e->vector == 14 ? X86_CR2_SOME : 0, e->vector, error,
                        e->vector == 14 ? X86_CR2_SOME : 0, e->name);
        }
    }

    /* An unmigrated vector is conservative: OTHER, no address. */
    {
        struct intr_event ev;
        fill_regs(&regs, X86_CS_KERNEL);
        x86_intr_decode(&ev, &regs, X86_VEC_LIT_UNMIGRATED, X86_ERRCODE_ZERO,
                        X86_CR2_SOME);
        check_event(&ev, INTR_SYNC, INTR_ORIGIN_KERNEL, INTR_REASON_OTHER,
                    INTR_ACCESS_UNKNOWN, false, 0, X86_VEC_LIT_UNMIGRATED,
                    X86_ERRCODE_ZERO, 0, "unmigrated vector 21");
    }

    /* The saved CS privilege level — not the error code — decides the
     * origin. */
    for (unsigned i = 0; i < sizeof(k_x86_cpl_table) /
                            sizeof(k_x86_cpl_table[0]); i++) {
        const struct x86_cpl_expect *e = &k_x86_cpl_table[i];
        struct intr_event ev;

        fill_regs(&regs, e->cs);
        x86_intr_decode(&ev, &regs, X86_VEC_LIT_DE, X86_ERRCODE_ZERO,
                        X86_CR2_ZERO);

        assert_eq_lbl(INTR_SYNC,             ev.kind,   e->name);
        assert_eq_lbl(e->origin,             ev.origin, e->name);
        assert_eq_lbl(INTR_REASON_ARITHMETIC, ev.reason, e->name);
    }

    /* The #PF error-code U/S bit NEVER replaces the saved CS: a CPL 0
     * frame that faults on a USER address (U/S=1) stays KERNEL-origin —
     * the kernel legitimately faults on user addresses (copy_*_ft). */
    {
        struct intr_event ev;
        const char *label = "CPL 0 + #PF U/S=1 stays KERNEL";
        fill_regs(&regs, X86_CS_KERNEL);
        x86_intr_decode(&ev, &regs, X86_VEC_LIT_PF,
                        X86_PF_ERROR_USER, X86_CR2_SOME);

        assert_eq_lbl(INTR_ORIGIN_KERNEL, ev.origin,         label);
        assert_eq_lbl(INTR_REASON_MEMORY, ev.reason,         label);
        /* U/S=1 with W/R=0 and I/D=0 is still a READ access. */
        assert_eq_lbl(INTR_ACCESS_READ,  ev.access,         label);
        assert_eq_lbl(true,              ev.fault_addr_valid, label);
        assert_eq_lbl(X86_CR2_SOME,      ev.fault_addr,     label);
        assert_eq_lbl(X86_PF_ERROR_USER, ev.native_status,  label);
    }
}

/* ── Case: x86_pf_access_and_zero ────────────────────────────── */

static void case_x86_pf_access_and_zero(void)
{
    pt_regs_t regs;

    TEST_SUITE("x86_pf_access_and_zero");

    /* I/D beats W/R; otherwise W/R picks write, else read. */
    for (unsigned i = 0; i < sizeof(k_x86_pf_access_table) /
                            sizeof(k_x86_pf_access_table[0]); i++) {
        const struct x86_pf_access_expect *e = &k_x86_pf_access_table[i];
        struct intr_event ev;

        fill_regs(&regs, X86_CS_USER);
        x86_intr_decode(&ev, &regs, X86_VEC_LIT_PF, e->error_code,
                        X86_CR2_SOME);

        assert_eq_lbl(INTR_SYNC,         ev.kind,    e->name);
        assert_eq_lbl(INTR_ORIGIN_USER,   ev.origin,  e->name);
        assert_eq_lbl(INTR_REASON_MEMORY, ev.reason,  e->name);
        assert_eq_lbl(e->access,          ev.access,  e->name);
        assert_eq_lbl(true,               ev.fault_addr_valid, e->name);
        assert_eq_lbl(X86_CR2_SOME,       ev.fault_addr,       e->name);
        assert_eq_lbl(X86_VEC_LIT_PF,     ev.native_vector,    e->name);
        assert_eq_lbl(e->error_code,      ev.native_status,    e->name);
        assert_eq_lbl(X86_CR2_SOME,       ev.native_address,   e->name);
    }

    /* CR2 == 0 is still a VALID fault address — the validity bit,
     * not the numeric value, carries the information. */
    {
        struct intr_event ev;
        const char *label = "#PF with CR2 == 0 is still valid";
        fill_regs(&regs, X86_CS_KERNEL);
        x86_intr_decode(&ev, &regs, X86_VEC_LIT_PF, X86_ERRCODE_ZERO,
                        X86_CR2_ZERO);
        assert_eq_lbl(true,         ev.fault_addr_valid, label);
        assert_eq_lbl(X86_CR2_ZERO, ev.fault_addr,       label);
        assert_eq_lbl(X86_CR2_ZERO, ev.native_address,   label);
    }

    /* A non-#PF vector never borrows CR2 as an address. */
    {
        struct intr_event ev;
        const char *label = "#GP never borrows the #PF CR2";
        fill_regs(&regs, X86_CS_KERNEL);
        x86_intr_decode(&ev, &regs, X86_VEC_LIT_GP, X86_ERRCODE_ZERO,
                        X86_CR2_SOME);
        assert_eq_lbl(INTR_REASON_PROTECTION, ev.reason,         label);
        assert_eq_lbl(false,                 ev.fault_addr_valid, label);
        assert_eq_lbl(0,                     ev.fault_addr,       label);
        assert_eq_lbl(0,                     ev.native_address,   label);
        assert_eq_lbl(X86_VEC_LIT_GP,        ev.native_vector,    label);
    }
}


HOST_CASE(HOSTTEST_SUITE_ID, all_28_irq_vectors_both_origins, NULL, all_28_irq_vectors_both_origins, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, device_controller_ack_ownership, NULL, device_controller_ack_ownership, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, local_handler_eoi_ownership, NULL, local_handler_eoi_ownership, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, backend_revalidates_every_field_and_vector, NULL, backend_revalidates_every_field_and_vector, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, adapter_wrong_family_and_null_rejected, NULL, adapter_wrong_family_and_null_rejected, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, neutral_lookup_keeps_bounds_and_registration_semantics, NULL, neutral_lookup_keeps_bounds_and_registration_semantics, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, x86_vectors_and_cpl, NULL, case_x86_vectors_and_cpl, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, x86_pf_access_and_zero, NULL, case_x86_pf_access_and_zero, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
