/* @os01-test
 * id: test_intr_decode_x86
 * layer: host
 * subsystem: intr
 * timing: strict
 * tier: nightly
 * link: intr-decode-x86
 * framework: none
 * scenarios: []
 */
/* hosttests/cases/test_intr_decode_x86.c
 *
 * x86_64 normalized interrupt-event decoder (dispatch phase 1, Task 1).
 *
 * Links the PRODUCTION decoder
 *   kernel/arch/x86_64/intr/intr_decode.c :: x86_intr_decode()
 * and checks it against independent expectation tables written here.
 * No expected value is derived from calling the decoder or from any
 * shared helper: the tables below are literal constants of the
 * contract (spec §5.1 event shape, §6.1 x86 decoding rules).
 *
 * The event struct has padding, so every comparison is member by
 * member — never memcmp.
 */
#include <test_framework.h>
#include <stdint.h>
#include <stdbool.h>

#include <arch/regs.h>
#include <intr/dispatch.h>
#include <arch/x86_64/intr_decode.h>

/* The four vector numbers this case asserts on — one literal source
 * shared with the dispatcher and backend layers. */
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

int main(void)
{
    case_x86_vectors_and_cpl();
    case_x86_pf_access_and_zero();
    TEST_RESULTS();
    printf("\n%s: %d total, %d passed, %d failed\n", "test_intr_decode_x86",
           __test_stats.total, __test_stats.passed, __test_stats.failed);
    return __test_stats.failed ? 1 : 0;
}
