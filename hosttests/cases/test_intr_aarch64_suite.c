/* @os01-test
 * id: test_intr_aarch64_suite
 * layer: host
 * subsystem: intr
 * timing: strict
 * tier: nightly
 * link: intr-aarch64-suite
 * framework: none
 * scenarios: [intr.intr.backend_aarch64, intr.intr.decode_aarch64]
 */
/* hosttests/cases/test_intr_backend_aarch64.c
 *
 * aarch64 routing backend (dispatch phase 1, Task 3).
 *
 * Links three PRODUCTION objects:
 *   • kernel/arch/aarch64/intr/intr_decode.c  (pure ARM decoders)
 *   • kernel/arch/aarch64/intr/dispatch.c     (arch_intr_handle_sync/irq)
 *   • kernel/intr/dispatch.c                  (common arch_intr_dispatch)
 *
 * and replaces the terminal ends with spies defined in this TU:
 *   • aarch64_el1_sync_fatal — records the raw esr/far it was handed and
 *     escapes via longjmp (a real fatal never returns),
 *   • gic_dev_dispatch       — counts calls and records dev/regs,
 *   • gic_dev_current        — returns a fixed fake device (gic.c is too
 *     heavy for the host harness),
 *   • arch_intr_bad_event    — noreturn spy escaping via longjmp.
 *
 * Named cases (task brief):
 *   sync_fatal_preserves_raw — slot 0x200; the ORIGINAL ESR/FAR reach the
 *     fatal spy unchanged (also with FnV=1 and a nonzero raw FAR); the GIC
 *     is never called; an unknown EC goes to the original fatal path, not
 *     bad-event.
 *   irq_gic_once — slot 0x280; the GIC dispatcher is called EXACTLY once
 *     with the current device and the original regs.
 *   bad_mode_or_payload — a non-EL1h frame, an UNKNOWN origin, a wrong
 *     slot, a wrong kind, a source/decode field inconsistency and the
 *     lower-EL EC contradiction all reach bad-event (and nothing else).
 *
 * The aarch64 pt_regs_t comes from the same mock shim Task 1 used
 * (mock/intr_dispatch/aarch64/arch/regs.h shadows the arch/regs.h facade
 * on an x86_64 host).  All expectations are independent literals; event
 * comparisons are member by member — struct intr_event has padding, so
 * memcmp is never used on it.
 *
 * The sync and the IRQ backend are NOT symmetric in what they can
 * prove, and the difference is structural rather than an oversight: the
 * fatal terminal end is handed a PAYLOAD (the raw ESR and FAR), so
 * reset_spies() seeds those fields with a sentinel (1) and the sync
 * case asserts the payload equals the expected literal — that is the
 * payload canary, and it proves the value came from the event instead
 * of from the spy's own state.  The GIC path carries NO payload
 * (gic_dev_dispatch(dev, regs)), so there is nothing to canary there:
 * the IRQ case can only assert the call count and the pointer
 * identity.  Both paths assert that no other handler fired.
 */
#include <test_framework.h>
#include <setjmp.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#include <arch/regs.h>
#include <intr/dispatch.h>
#include <arch/intr.h>
#include <arch/aarch64/intr_decode.h>
#include <arch/aarch64/intr_dispatch.h>
#include <arch/aarch64/gic.h>
#include <arch/aarch64/user_task.h>

/* ── Independent literal expectations ────────────────────────────────── */

#define A64_SYNC_SLOT_LIT   0x200ULL      /* VBAR slot: Sync  SP_ELx    */
#define A64_IRQ_SLOT_LIT    0x280ULL      /* VBAR slot: IRQ   SP_ELx    */
#define A64_EL0_SYNC_LIT    0x400ULL      /* VBAR slot: Sync  from EL0  */

#define SPSR_EL1H_LIT       0x5ULL        /* M[4:0] = 0b00101           */
#define SPSR_EL0T_LIT       0x0ULL        /* M[4:0] = 0b00000 → USER    */
#define SPSR_EL1T_LIT       0x4ULL        /* M[4:0] = 0b00100 → UNKNOWN */

#define ESR_DA_SAME_LIT     ((0x25ULL << 26) | 0x05ULL)
        /* data abort, same EL, translation-fault FSC 0x05, WnR=0 → READ */
#define ESR_DA_SAME_FNV_LIT (((0x25ULL << 26) | 0x05ULL) | (1ULL << 10))
        /* same data abort with ISS.FnV=1 → normalized addr invalid      */
#define ESR_UNKNOWN_EC_LIT  (0x3CULL << 26)   /* BRK — OTHER to the decoder */
#define ESR_DA_LOWER_LIT    ((0x24ULL << 26) | 0x05ULL)
        /* data abort, LOWER EL — contradicts a saved EL1h frame         */

#define FAR_LIT             0x0000123456789000ULL
#define FAR_FNV_LIT         0x00000000DEAD0000ULL
#define ELR_LIT             0x00000000DEADBEEFULL
#define X0_LIT              0x00000000CAFEBABEULL

/* The roots the admission stub feeds into the REAL pure matcher. */
#define ROOT_LIT            0x0000000000001000ULL
#define OTHER_ROOT_LIT      0x0000000000002000ULL

/* ── Spy state ───────────────────────────────────────────────────────── */

static int g_fatal_calls;
static int g_gic_calls;
static int g_bad_calls;

static uint64_t g_fatal_esr;
static uint64_t g_fatal_far;
static struct pt_regs *g_fatal_regs;

static struct gic_dev *g_gic_dev;
static struct pt_regs *g_gic_regs;

static struct gic_dev g_fake_dev;    /* gic_dev_current()'s fixed answer */

static const struct intr_event *g_bad_event;
static pt_regs_t              *g_bad_regs;

static jmp_buf g_fatal_jb;
static jmp_buf g_bad_jb;

/* ── The formal EL0 admission and the formal handler ─────────────────── */

/* The facts the admission stub feeds into the REAL pure matcher.  The
 * stub is the only thing the host replaces: the RULE it applies is the
 * production one (kernel/include/arch/aarch64/user_task.h). */
static uint64_t g_expected_frame;
static uint64_t g_mm_root;
static uint64_t g_image_root;
static uint64_t g_installed_root;

static int g_admission_calls;
static const struct pt_regs *g_admission_regs;

static int g_user_sync_calls;
static pt_regs_t *g_user_sync_regs;
static const struct intr_event *g_user_sync_event;

/* The admission stub: it hands the controlled facts to the REAL pure
 * matcher, so a wrong frame or a wrong root is rejected by the
 * production rule and not by a test-local imitation of it. */
bool aarch64_user_frame_is_valid(const struct pt_regs *regs)
{
    g_admission_calls++;
    g_admission_regs = regs;
    return aarch64_user_frame_matches(regs, g_expected_frame, g_mm_root,
                                       g_image_root, g_installed_root);
}

/* The formal user-task handler spy: it counts the calls and keeps the
 * event it was handed.  The real handler lives in
 * kernel/arch/aarch64/cpu/user_task.c and is NOT linked here. */
void aarch64_user_task_sync(pt_regs_t *regs, const struct intr_event *event)
{
    g_user_sync_calls++;
    g_user_sync_regs = regs;
    g_user_sync_event = event;
}

/* ── Spy terminal ends ───────────────────────────────────────────────── */

/* The production declaration (arch/aarch64/intr_dispatch.h) is included
 * above, so a signature drift is a compile error.  A real fatal masks
 * DAIF and parks forever; the spy records and escapes the same way the
 * caller would never come back. */
__attribute__((noreturn))
void aarch64_el1_sync_fatal(struct pt_regs *regs, uint64_t esr, uint64_t far)
{
    g_fatal_calls++;
    g_fatal_esr  = esr;
    g_fatal_far  = far;
    g_fatal_regs = regs;
    longjmp(g_fatal_jb, 1);
}

void gic_dev_dispatch(struct gic_dev *dev, struct pt_regs *regs)
{
    g_gic_calls++;
    g_gic_dev  = dev;
    g_gic_regs = regs;
}

struct gic_dev *gic_dev_current(void)
{
    return &g_fake_dev;
}

__attribute__((noreturn))
void arch_intr_bad_event(const struct intr_event *event, pt_regs_t *regs)
{
    g_bad_calls++;
    g_bad_event = event;
    g_bad_regs  = regs;
    longjmp(g_bad_jb, 1);
}

/* ── Fixtures ────────────────────────────────────────────────────────── */

static void fill_regs(pt_regs_t *regs, uint64_t spsr)
{
    memset(regs, 0, sizeof(*regs));
    regs->x0        = X0_LIT;
    regs->elr_el1   = ELR_LIT;
    regs->spsr_el1  = spsr;
}

static void reset_spies(void)
{
    g_fatal_calls = 0;
    g_gic_calls   = 0;
    g_bad_calls   = 0;
    g_fatal_esr   = 1;
    g_fatal_far   = 1;
    g_fatal_regs  = NULL;
    g_gic_dev     = NULL;
    g_gic_regs    = NULL;
    g_bad_event   = NULL;
    g_bad_regs    = NULL;

    g_admission_calls = 0;
    g_admission_regs  = NULL;
    g_user_sync_calls = 0;
    g_user_sync_regs  = NULL;
    g_user_sync_event = NULL;

    /* The default facts admit a frame that lives at its own address and
     * runs on one root. */
    g_expected_frame = 0;
    g_mm_root        = ROOT_LIT;
    g_image_root     = ROOT_LIT;
    g_installed_root = ROOT_LIT;
}

/* Member-by-member expected-event check for a decoded EL1h sync event.
 * Independent literals only — never the decoder's own output. */
static void check_sync_event_members(const struct intr_event *ev,
                                     uint64_t esr, uint64_t far)
{
    assert_eq(INTR_SYNC,            ev->kind);
    assert_eq(INTR_ORIGIN_KERNEL,   ev->origin);
    assert_eq(A64_SYNC_SLOT_LIT,    ev->native_vector);
    assert_eq(esr,                  ev->native_status);
    assert_eq(far,                  ev->native_address);
    /* EC 0x25 is a data abort → MEMORY.  FSC 0x05, WnR=0, CM=0, S1PTW=0
     * is inside the read/write whitelist → READ. */
    assert_eq(INTR_REASON_MEMORY,   ev->reason);
    assert_eq(INTR_ACCESS_READ,     ev->access);
    /* The NORMALIZED address: the FAR validity is the truth source
     * (aarch64_sync_far_valid()), so a valid FAR yields a valid
     * normalized address that equals the raw FAR. */
    assert_eq(true,                 ev->fault_addr_valid);
    assert_eq(far,                  ev->fault_addr);
}

/* ── Case: sync_fatal_preserves_raw ──────────────────────────────────── */

TEST_FUNC(sync_fatal_preserves_raw)
{
    /* Static storage duration: the fatal spy longjmps out of the dispatch
     * chain, so nothing on an unwound stack may be read afterwards
     * (C17 7.13.2.1p3). */
    static struct intr_event ev;
    static pt_regs_t regs;

    TEST_SUITE("sync_fatal_preserves_raw");

    /* (a) plain same-EL data abort: the raw ESR/FAR reach the fatal spy
     * unchanged, the GIC is never called, no bad-event. */
    reset_spies();
    fill_regs(&regs, SPSR_EL1H_LIT);
    aarch64_intr_decode_sync(&ev, &regs, ESR_DA_SAME_LIT, FAR_LIT);

    /* Slot check against the independent literal BEFORE dispatch. */
    assert_eq(A64_SYNC_SLOT_LIT, ev.native_vector);
    check_sync_event_members(&ev, ESR_DA_SAME_LIT, FAR_LIT);

    if (setjmp(g_fatal_jb) == 0) {
        arch_intr_dispatch(&ev, &regs);
        assert_true(false);    /* the sync terminal end never returns */
    }
    assert_eq(1, g_fatal_calls);
    assert_eq(ESR_DA_SAME_LIT, g_fatal_esr);
    assert_eq(FAR_LIT,         g_fatal_far);
    assert_true(g_fatal_regs == &regs);
    assert_eq(0, g_gic_calls);
    assert_eq(0, g_bad_calls);

    /* (b) FnV=1 with a NONZERO raw FAR: the normalized address is invalid
     * and zeroed, but the ORIGINAL FAR is still handed to the fatal spy —
     * the diagnostic payload must not be lost to normalization. */
    reset_spies();
    fill_regs(&regs, SPSR_EL1H_LIT);
    aarch64_intr_decode_sync(&ev, &regs, ESR_DA_SAME_FNV_LIT, FAR_FNV_LIT);

    assert_eq(A64_SYNC_SLOT_LIT, ev.native_vector);
    assert_eq(false,             ev.fault_addr_valid);
    assert_eq(0,                 ev.fault_addr);
    assert_eq(FAR_FNV_LIT,       ev.native_address);

    if (setjmp(g_fatal_jb) == 0) {
        arch_intr_dispatch(&ev, &regs);
        assert_true(false);
    }
    assert_eq(1, g_fatal_calls);
    assert_eq(ESR_DA_SAME_FNV_LIT, g_fatal_esr);
    assert_eq(FAR_FNV_LIT,         g_fatal_far);
    assert_eq(0, g_gic_calls);
    assert_eq(0, g_bad_calls);

    /* (c) an EC the decoder maps to OTHER is NOT a contract violation:
     * it goes to the ORIGINAL fatal path, never to bad-event.  The FAR
     * validity follows aarch64_sync_far_valid(): an EC outside the
     * abort/alignment/watchpoint set has NO valid FAR, so the NORMALIZED
     * address is invalid and zeroed — while the raw FAR survives in
     * native_address for the diagnostic payload. */
    reset_spies();
    fill_regs(&regs, SPSR_EL1H_LIT);
    aarch64_intr_decode_sync(&ev, &regs, ESR_UNKNOWN_EC_LIT, FAR_LIT);

    assert_eq(A64_SYNC_SLOT_LIT,  ev.native_vector);
    assert_eq(INTR_REASON_OTHER,  ev.reason);
    assert_eq(INTR_ACCESS_UNKNOWN, ev.access);
    assert_eq(false,              ev.fault_addr_valid);
    assert_eq(0,                  ev.fault_addr);
    assert_eq(FAR_LIT,            ev.native_address);

    if (setjmp(g_fatal_jb) == 0) {
        arch_intr_dispatch(&ev, &regs);
        assert_true(false);
    }
    assert_eq(1, g_fatal_calls);
    assert_eq(ESR_UNKNOWN_EC_LIT, g_fatal_esr);
    assert_eq(FAR_LIT,            g_fatal_far);
    assert_eq(0, g_bad_calls);
    assert_eq(0, g_gic_calls);
}

/* ── Case: irq_gic_once ──────────────────────────────────────────────── */

TEST_FUNC(irq_gic_once)
{
    static struct intr_event ev;
    static pt_regs_t regs;
    static pt_regs_t regs_before;

    TEST_SUITE("irq_gic_once");

    reset_spies();
    fill_regs(&regs, SPSR_EL1H_LIT);
    memcpy(&regs_before, &regs, sizeof(regs));

    aarch64_intr_decode_irq(&ev, &regs);

    /* Payload contract against independent literals (spec §5.1): IRQ
     * event from the 0x280 slot with an all-zero native payload and no
     * fault fields. */
    assert_eq(INTR_IRQ,             ev.kind);
    assert_eq(INTR_ORIGIN_KERNEL,   ev.origin);
    assert_eq(A64_IRQ_SLOT_LIT,     ev.native_vector);
    assert_eq(0,                    ev.native_status);
    assert_eq(0,                    ev.native_address);
    assert_eq(INTR_REASON_OTHER,    ev.reason);
    assert_eq(INTR_ACCESS_UNKNOWN,  ev.access);
    assert_eq(false,                ev.fault_addr_valid);
    assert_eq(0,                    ev.fault_addr);

    /* The IRQ path RETURNS normally — no setjmp escape here. */
    arch_intr_dispatch(&ev, &regs);

    assert_eq(1, g_gic_calls);
    assert_true(g_gic_dev  == &g_fake_dev);
    assert_true(g_gic_regs == &regs);
    assert_eq(0, g_fatal_calls);
    assert_eq(0, g_bad_calls);

    /* The normal-return contract: the register frame is untouched. */
    assert_eq(0, memcmp(&regs_before, &regs, sizeof(regs)));
}

/* ── Case: bad_mode_or_payload ───────────────────────────────────────── */

/* One bad-path probe: dispatch (event, regs) and require bad-event exactly
 * once with nothing else touched. */
static void expect_bad_event(struct intr_event *ev, pt_regs_t *regs)
{
    if (setjmp(g_bad_jb) == 0) {
        arch_intr_dispatch(ev, regs);
        assert_true(false);    /* bad-event never returns */
    }
    assert_eq(1, g_bad_calls);
    assert_true(g_bad_event == ev);
    assert_true(g_bad_regs   == regs);
    assert_eq(0, g_fatal_calls);
    assert_eq(0, g_gic_calls);
    /* The formal user-task handler must never have run. */
    assert_eq(0, g_user_sync_calls);
}

TEST_FUNC(bad_mode_or_payload)
{
    static struct intr_event ev;
    static pt_regs_t regs;

    TEST_SUITE("bad_mode_or_payload");

    /* (a) non-EL1h frame: SPSR mode EL0t decodes to USER; the EL1h sync
     * entry must reject it via the origin, not claim an EL0 path. */
    reset_spies();
    fill_regs(&regs, SPSR_EL0T_LIT);
    aarch64_intr_decode_sync(&ev, &regs, ESR_DA_SAME_LIT, FAR_LIT);
    assert_eq(INTR_ORIGIN_USER, ev.origin);
    expect_bad_event(&ev, &regs);

    /* (b) UNKNOWN origin: SPSR mode EL1t (0b00100) is neither EL1h nor
     * EL0t — the decoder reports UNKNOWN and the backend must halt. */
    reset_spies();
    fill_regs(&regs, SPSR_EL1T_LIT);
    aarch64_intr_decode_sync(&ev, &regs, ESR_DA_SAME_LIT, FAR_LIT);
    assert_eq(INTR_ORIGIN_UNKNOWN, ev.origin);
    expect_bad_event(&ev, &regs);

    /* (c) wrong slot: a decoded EL1h sync event whose native_vector was
     * corrupted no longer re-decodes member by member. */
    reset_spies();
    fill_regs(&regs, SPSR_EL1H_LIT);
    aarch64_intr_decode_sync(&ev, &regs, ESR_DA_SAME_LIT, FAR_LIT);
    ev.native_vector = A64_IRQ_SLOT_LIT;    /* tampered */
    expect_bad_event(&ev, &regs);

    /* (d) wrong kind: an IRQ-decoded event tampered to INTR_SYNC reaches
     * the sync backend, whose re-decode (slot 0x200, EC from a zero ESR)
     * disagrees member by member. */
    reset_spies();
    fill_regs(&regs, SPSR_EL1H_LIT);
    aarch64_intr_decode_irq(&ev, &regs);
    ev.kind = INTR_SYNC;                     /* tampered */
    expect_bad_event(&ev, &regs);

    /* (e) source/decode field inconsistency: a correctly decoded sync
     * event with one normalized member tampered must not pass the
     * deterministic re-validation. */
    reset_spies();
    fill_regs(&regs, SPSR_EL1H_LIT);
    aarch64_intr_decode_sync(&ev, &regs, ESR_DA_SAME_LIT, FAR_LIT);
    ev.reason = INTR_REASON_ARITHMETIC;      /* tampered */
    expect_bad_event(&ev, &regs);

    /* (f) lower-EL EC contradiction: ESR.EC 0x24 (data abort, lower EL)
     * cannot come from a frame whose saved SPSR is EL1h. */
    reset_spies();
    fill_regs(&regs, SPSR_EL1H_LIT);
    aarch64_intr_decode_sync(&ev, &regs, ESR_DA_LOWER_LIT, FAR_LIT);
    expect_bad_event(&ev, &regs);
}

/* ── Case: el0_sync_formal_frame ────────────────────────────────────── */

/* A legal lower-EL synchronous frame reaches the formal user-task
 * handler exactly once — and only after the backend re-decoded the
 * event and the admission accepted the frame. */
TEST_FUNC(el0_sync_formal_frame)
{
    static struct intr_event ev;
    static pt_regs_t regs;

    TEST_SUITE("el0_sync_formal_frame");

    reset_spies();
    fill_regs(&regs, SPSR_EL0T_LIT);
    aarch64_intr_decode_sync(&ev, &regs, ESR_DA_LOWER_LIT, FAR_LIT);
    /* The lower-EL sync entry states the real slot it was taken
     * through. */
    ev.native_vector = A64_EL0_SYNC_LIT;
    /* The frame the running user task owns IS this frame. */
    g_expected_frame = (uint64_t)(uintptr_t)&regs;

    arch_intr_dispatch(&ev, &regs);

    assert_eq(1, g_admission_calls);
    assert_true(g_admission_regs == &regs);
    assert_eq(1, g_user_sync_calls);
    assert_true(g_user_sync_regs == &regs);
    assert_true(g_user_sync_event == &ev);
    assert_eq(0, g_fatal_calls);
    assert_eq(0, g_bad_calls);
    assert_eq(0, g_gic_calls);
}

/* ── Case: el0_sync_rejects ─────────────────────────────────────────── */

/* Every way a formal lower-EL frame can be refused: a wrong slot, a
 * wrong mode, a frame the task does not own, a root disagreement and
 * an abort EC that contradicts the saved mode.  None of them may reach
 * the formal handler. */
TEST_FUNC(el0_sync_rejects)
{
    static struct intr_event ev;
    static pt_regs_t regs;

    TEST_SUITE("el0_sync_rejects");

    /* (a) wrong slot: the event claims the EL1h sync slot while the
     *     frame was taken at EL0 — the re-decode disagrees. */
    reset_spies();
    fill_regs(&regs, SPSR_EL0T_LIT);
    aarch64_intr_decode_sync(&ev, &regs, ESR_DA_LOWER_LIT, FAR_LIT);
    ev.native_vector = A64_SYNC_SLOT_LIT;          /* tampered */
    g_expected_frame = (uint64_t)(uintptr_t)&regs;
    expect_bad_event(&ev, &regs);

    /* (b) wrong mode: the frame says EL1h but the event claims the
     *     lower-EL slot. */
    reset_spies();
    fill_regs(&regs, SPSR_EL1H_LIT);
    aarch64_intr_decode_sync(&ev, &regs, ESR_DA_SAME_LIT, FAR_LIT);
    ev.native_vector = A64_EL0_SYNC_LIT;           /* tampered */
    expect_bad_event(&ev, &regs);

    /* (c) wrong frame: the frame is on the same stack, but not the one
     *     the running user task owns. */
    reset_spies();
    fill_regs(&regs, SPSR_EL0T_LIT);
    aarch64_intr_decode_sync(&ev, &regs, ESR_DA_LOWER_LIT, FAR_LIT);
    ev.native_vector = A64_EL0_SYNC_LIT;
    g_expected_frame = (uint64_t)(uintptr_t)&regs + 0x100;
    expect_bad_event(&ev, &regs);

    /* (d) the mm root and the image root disagree. */
    reset_spies();
    fill_regs(&regs, SPSR_EL0T_LIT);
    aarch64_intr_decode_sync(&ev, &regs, ESR_DA_LOWER_LIT, FAR_LIT);
    ev.native_vector = A64_EL0_SYNC_LIT;
    g_expected_frame = (uint64_t)(uintptr_t)&regs;
    g_image_root = OTHER_ROOT_LIT;
    expect_bad_event(&ev, &regs);

    /* (e) the root actually installed in TTBR0 is not the mm root. */
    reset_spies();
    fill_regs(&regs, SPSR_EL0T_LIT);
    aarch64_intr_decode_sync(&ev, &regs, ESR_DA_LOWER_LIT, FAR_LIT);
    ev.native_vector = A64_EL0_SYNC_LIT;
    g_expected_frame = (uint64_t)(uintptr_t)&regs;
    g_installed_root = OTHER_ROOT_LIT;
    expect_bad_event(&ev, &regs);

    /* (f) a same-EL abort EC contradicts a saved EL0t frame. */
    reset_spies();
    fill_regs(&regs, SPSR_EL0T_LIT);
    aarch64_intr_decode_sync(&ev, &regs, ESR_DA_SAME_LIT, FAR_LIT);
    ev.native_vector = A64_EL0_SYNC_LIT;
    g_expected_frame = (uint64_t)(uintptr_t)&regs;
    expect_bad_event(&ev, &regs);

    /* (g) an ordinary EL1h frame keeps the frozen fatal path and never
     *     reaches the formal user-task handler. */
    reset_spies();
    fill_regs(&regs, SPSR_EL1H_LIT);
    aarch64_intr_decode_sync(&ev, &regs, ESR_DA_SAME_LIT, FAR_LIT);
    ev.native_vector = A64_SYNC_SLOT_LIT;
    if (setjmp(g_fatal_jb) == 0) {
        arch_intr_dispatch(&ev, &regs);
        assert_true(false);        /* the fatal terminal end never returns */
    }
    assert_eq(1, g_fatal_calls);
    assert_eq(0, g_user_sync_calls);
    assert_eq(0, g_admission_calls);
    assert_eq(0, g_bad_calls);
}


/* =========================================================================
 * Folded from test_intr_decode_aarch64.c: AArch64 interrupt event decoder
 * ========================================================================= */
#include <arch/aarch64/uaccess.h>

/* ── Independent expectation tables ────────────────────────────── */

/* spec §6.2: ESR_EL1.EC → reason. */
struct a64_ec_expect {
    unsigned         ec;
    enum intr_reason reason;
    const char      *name;
};

static const struct a64_ec_expect k_a64_ec_table[] = {
    { 0x20, INTR_REASON_MEMORY,     "instruction abort, lower EL" },
    { 0x21, INTR_REASON_MEMORY,     "instruction abort, same EL"  },
    { 0x24, INTR_REASON_MEMORY,     "data abort, lower EL"        },
    { 0x25, INTR_REASON_MEMORY,     "data abort, same EL"         },
    { 0x22, INTR_REASON_PROTECTION, "PC alignment fault"          },
    { 0x3c, INTR_REASON_OTHER,      "BRK"                         },
    { 0x00, INTR_REASON_OTHER,      "unknown EC"                  },
};

/* spec §6.2: SPSR_EL1 mode M[4:0] → origin. */
struct a64_mode_expect {
    uint64_t         mode;
    enum intr_origin origin;
    const char      *name;
};

static const struct a64_mode_expect k_a64_mode_table[] = {
    { 0x05, INTR_ORIGIN_KERNEL,  "EL1h"     },
    { 0x00, INTR_ORIGIN_USER,    "EL0t"     },
    { 0x04, INTR_ORIGIN_UNKNOWN, "EL1t"     },
    { 0x0d, INTR_ORIGIN_UNKNOWN, "SVC"      },
};

/* spec §6.2: data abort syndrome → access.  The READ/WRITE
 * whitelist is the translation/access-flag/permission fault FSC
 * range 0x04..0x0f with CM = 0 and S1PTW = 0. */
struct a64_data_access_expect {
    unsigned     fsc;
    unsigned     extra_iss;   /* CM / S1PTW bits, already shifted */
    bool         wnr;         /* syndrome says "write"            */
    enum intr_access access;
    const char  *name;
};

static const struct a64_data_access_expect k_a64_data_access_table[] = {
    { 0x04, 0,         false, INTR_ACCESS_READ,    "translation fault L0, read"  },
    { 0x07, 0,         true,  INTR_ACCESS_WRITE,   "translation fault L3, write" },
    { 0x08, 0,         false, INTR_ACCESS_READ,    "access flag fault L0"       },
    { 0x0b, 0,         true,  INTR_ACCESS_WRITE,   "access flag fault L3"       },
    { 0x0c, 0,         false, INTR_ACCESS_READ,    "permission fault L0"        },
    { 0x0f, 0,         true,  INTR_ACCESS_WRITE,   "permission fault L3"        },
    { 0x10, 0,         false, INTR_ACCESS_UNKNOWN, "alignment fault FSC"        },
    { 0x1f, 0,         false, INTR_ACCESS_UNKNOWN, "exception identification"   },
    { 0x05, (1u << 7), false, INTR_ACCESS_UNKNOWN, "stage-1 walk (S1PTW=1)"     },
    { 0x05, (1u << 8), false, INTR_ACCESS_UNKNOWN, "cache maintenance (CM=1)"   },
    /* ISS[9] is reserved: on its own it changes nothing, so the
     * syndrome is still classified by WnR. */
    { 0x05, (1u << 9), false, INTR_ACCESS_READ,    "reserved ISS[9] alone"      },
    { 0x05, (1u << 9), true,  INTR_ACCESS_WRITE,   "reserved ISS[9] with WnR"   },
};

/* Constants of the contract, spelled out here so the test does not
 * depend on any production decoder symbol. */
#define A64_ESR_EC_SHIFT   26
#define A64_ESR_ISS_WNR     6u    /* WnR (data abort)          */
#define A64_ESR_ISS_S1PTW   7u    /* stage-1 page-table walk   */
#define A64_ESR_ISS_CM      8u    /* cache maintenance         */
#define A64_ESR_ISS_RES9    9u    /* reserved — no effect      */
#define A64_ESR_ISS_FNV    10u    /* FAR not valid             */

#define A64_EC_SVC_LOWER   0x15u
#define A64_EC_INSN_LOWER 0x20u
#define A64_EC_INSN_SAME  0x21u
#define A64_EC_PC_ALIGN   0x22u
#define A64_EC_DATA_LOWER 0x24u
#define A64_EC_DATA_SAME  0x25u

#define A64_MODE_EL0T 0x00u
#define A64_MODE_EL1H 0x05u

#define A64_FAR_RAW   0x12345678ULL
#define A64_FAR_ZERO  0ULL

#define A64_SLOT_SYNC     0x200ULL
#define A64_SLOT_IRQ      0x280ULL
#define A64_SLOT_EL0_SYNC 0x400ULL

/* ── Helpers ───────────────────────────────────────────────────── */

static uint64_t mk_esr(unsigned ec, unsigned iss)
{
    return ((uint64_t)ec << A64_ESR_EC_SHIFT) | (uint64_t)iss;
}

static void dec_fill_regs(pt_regs_t *regs, uint64_t mode)
{
    for (unsigned i = 0; i < sizeof(*regs) / sizeof(uint64_t); i++) {
        ((uint64_t *)regs)[i] = 0;
    }
    regs->spsr_el1 = mode;
}

/* Member-by-member comparison of the normalized event against the
 * expectation table row. */
static void check_event(const struct intr_event *ev,
                        enum intr_kind kind,
                        enum intr_origin origin,
                        enum intr_reason reason,
                        enum intr_access access,
                        bool fault_addr_valid,
                        uint64_t fault_addr,
                        uint64_t native_vector,
                        uint64_t native_status,
                        uint64_t native_address)
{
    assert_eq(kind, ev->kind);
    assert_eq(origin, ev->origin);
    assert_eq(reason, ev->reason);
    assert_eq(access, ev->access);
    assert_eq(fault_addr_valid, ev->fault_addr_valid);
    assert_eq(fault_addr, ev->fault_addr);
    assert_eq(native_vector, ev->native_vector);
    assert_eq(native_status, ev->native_status);
    assert_eq(native_address, ev->native_address);
}

/* ── Case: a64_modes_and_classes ─────────────────────────────── */

static void case_a64_modes_and_classes(void)
{
    pt_regs_t regs;

    TEST_SUITE("a64_modes_and_classes");

    /* ESR.EC → reason.  The origin is EL1h for all of these rows. */
    for (unsigned i = 0; i < sizeof(k_a64_ec_table) /
                            sizeof(k_a64_ec_table[0]); i++) {
        const struct a64_ec_expect *e = &k_a64_ec_table[i];
        struct intr_event ev;
        uint64_t esr = mk_esr(e->ec, 0);

        dec_fill_regs(&regs, A64_MODE_EL1H);
        aarch64_intr_decode_sync(&ev, &regs, esr, A64_FAR_RAW);

        assert_eq(INTR_SYNC, ev.kind);
        assert_eq(INTR_ORIGIN_KERNEL, ev.origin);
        assert_eq(e->reason, ev.reason);
        assert_eq(A64_SLOT_SYNC, ev.native_vector);
        assert_eq(esr, ev.native_status);
        /* The raw FAR is always retained, valid or not. */
        assert_eq(A64_FAR_RAW, ev.native_address);
    }

    /* The saved SPSR mode decides the origin. */
    for (unsigned i = 0; i < sizeof(k_a64_mode_table) /
                            sizeof(k_a64_mode_table[0]); i++) {
        const struct a64_mode_expect *e = &k_a64_mode_table[i];
        struct intr_event ev;

        dec_fill_regs(&regs, e->mode);
        aarch64_intr_decode_sync(&ev, &regs, mk_esr(A64_EC_DATA_SAME, 0),
                                 A64_FAR_RAW);

        assert_eq(INTR_SYNC, ev.kind);
        assert_eq(e->origin, ev.origin);
    }
}

/* ── Case: a64_el0_slots ────────────────────────────────────────── */

/* The decoder derives the VBAR slot from the SAVED mode: an EL0t
 * frame was taken through the lower-EL sync slot (0x400), an EL1h
 * frame through the EL1h sync slot (0x200).  The entry adapter states
 * the slot it was really taken through and the backend re-decodes and
 * compares — a frame that claims one slot and arrives through another
 * is rejected. */
static void case_a64_el0_slots(void)
{
    pt_regs_t regs;
    struct intr_event ev;

    TEST_SUITE("a64_el0_slots");

    /* An EL0t sync frame: the lower-EL sync slot. */
    dec_fill_regs(&regs, A64_MODE_EL0T);
    aarch64_intr_decode_sync(&ev, &regs, mk_esr(A64_EC_DATA_LOWER, 0x05u),
                             A64_FAR_RAW);

    assert_eq(INTR_SYNC,            ev.kind);
    assert_eq(INTR_ORIGIN_USER,     ev.origin);
    assert_eq(A64_SLOT_EL0_SYNC,    ev.native_vector);
    assert_eq(INTR_REASON_MEMORY,   ev.reason);
    assert_eq(INTR_ACCESS_READ,     ev.access);
    assert_eq(true,                 ev.fault_addr_valid);
    assert_eq(A64_FAR_RAW,          ev.fault_addr);

    /* An EL1h sync frame keeps the EL1h slot. */
    dec_fill_regs(&regs, A64_MODE_EL1H);
    aarch64_intr_decode_sync(&ev, &regs, mk_esr(A64_EC_DATA_SAME, 0x05u),
                             A64_FAR_RAW);
    assert_eq(A64_SLOT_SYNC, ev.native_vector);

    /* An SVC carries no FAR at all: the address is invalid and
     * zeroed, while the raw FAR stays in the diagnostic payload. */
    dec_fill_regs(&regs, A64_MODE_EL0T);
    aarch64_intr_decode_sync(&ev, &regs, mk_esr(A64_EC_SVC_LOWER, 0x4d40u),
                             A64_FAR_RAW);

    assert_eq(INTR_SYNC,            ev.kind);
    assert_eq(INTR_ORIGIN_USER,     ev.origin);
    assert_eq(A64_SLOT_EL0_SYNC,    ev.native_vector);
    assert_eq(INTR_REASON_OTHER,    ev.reason);
    assert_eq(INTR_ACCESS_UNKNOWN,  ev.access);
    assert_eq(false,                ev.fault_addr_valid);
    assert_eq(0,                    ev.fault_addr);
    assert_eq(A64_FAR_RAW,          ev.native_address);
}

/* ── Case: a64_far_validity ───────────────────────────────────── */

static void case_a64_far_validity(void)
{
    pt_regs_t regs;

    TEST_SUITE("a64_far_validity");

    /* FnV = 1: the normalized address is invalid and zeroed, while
     * the raw FAR survives in native_address. */
    {
        struct intr_event ev;
        uint64_t esr = mk_esr(A64_EC_DATA_LOWER, (1u << A64_ESR_ISS_FNV));

        dec_fill_regs(&regs, A64_MODE_EL1H);
        aarch64_intr_decode_sync(&ev, &regs, esr, A64_FAR_RAW);

        /* The FSC is 0 here, so the access stays conservative. */
        check_event(&ev, INTR_SYNC, INTR_ORIGIN_KERNEL, INTR_REASON_MEMORY,
                    INTR_ACCESS_UNKNOWN, false, 0, A64_SLOT_SYNC, esr,
                    A64_FAR_RAW);
    }

    /* FnV = 0: the FAR is the normalized fault address. */
    {
        struct intr_event ev;
        uint64_t esr = mk_esr(A64_EC_DATA_LOWER, 0);

        dec_fill_regs(&regs, A64_MODE_EL1H);
        aarch64_intr_decode_sync(&ev, &regs, esr, A64_FAR_RAW);

        assert_eq(true, ev.fault_addr_valid);
        assert_eq(A64_FAR_RAW, ev.fault_addr);
        assert_eq(A64_FAR_RAW, ev.native_address);
    }

    /* An instruction abort with FnV = 1 is equally invalid. */
    {
        struct intr_event ev;
        uint64_t esr = mk_esr(A64_EC_INSN_SAME, (1u << A64_ESR_ISS_FNV));

        dec_fill_regs(&regs, A64_MODE_EL1H);
        aarch64_intr_decode_sync(&ev, &regs, esr, A64_FAR_RAW);

        assert_eq(false, ev.fault_addr_valid);
        assert_eq(0, ev.fault_addr);
        assert_eq(A64_FAR_RAW, ev.native_address);
    }

    /* PC alignment does not follow FnV — the FAR stays valid. */
    {
        struct intr_event ev;
        uint64_t esr = mk_esr(A64_EC_PC_ALIGN, (1u << A64_ESR_ISS_FNV));

        dec_fill_regs(&regs, A64_MODE_EL1H);
        aarch64_intr_decode_sync(&ev, &regs, esr, A64_FAR_RAW);

        assert_eq(INTR_REASON_PROTECTION, ev.reason);
        assert_eq(true, ev.fault_addr_valid);
        assert_eq(A64_FAR_RAW, ev.fault_addr);
        assert_eq(A64_FAR_RAW, ev.native_address);
    }

    /* FAR == 0 is a valid address too — the validity bit decides. */
    {
        struct intr_event ev;
        uint64_t esr = mk_esr(A64_EC_DATA_LOWER, 0);

        dec_fill_regs(&regs, A64_MODE_EL1H);
        aarch64_intr_decode_sync(&ev, &regs, esr, A64_FAR_ZERO);

        assert_eq(true, ev.fault_addr_valid);
        assert_eq(A64_FAR_ZERO, ev.fault_addr);
        assert_eq(A64_FAR_ZERO, ev.native_address);
    }
}

/* ── Case: a64_abort_access ───────────────────────────────────── */

static void case_a64_abort_access(void)
{
    pt_regs_t regs;

    TEST_SUITE("a64_abort_access");

    /* An instruction abort is an instruction fetch. */
    {
        struct intr_event ev;
        dec_fill_regs(&regs, A64_MODE_EL1H);
        aarch64_intr_decode_sync(&ev, &regs, mk_esr(A64_EC_INSN_LOWER, 0),
                                 A64_FAR_RAW);
        assert_eq(INTR_REASON_MEMORY, ev.reason);
        assert_eq(INTR_ACCESS_EXEC, ev.access);
    }
    {
        struct intr_event ev;
        dec_fill_regs(&regs, A64_MODE_EL1H);
        aarch64_intr_decode_sync(&ev, &regs, mk_esr(A64_EC_INSN_SAME, 0),
                                 A64_FAR_RAW);
        assert_eq(INTR_REASON_MEMORY, ev.reason);
        assert_eq(INTR_ACCESS_EXEC, ev.access);
    }

    /* A data abort only yields READ/WRITE inside the FSC whitelist
     * with CM = 0 and S1PTW = 0. */
    for (unsigned i = 0; i < sizeof(k_a64_data_access_table) /
                            sizeof(k_a64_data_access_table[0]); i++) {
        const struct a64_data_access_expect *e = &k_a64_data_access_table[i];
        struct intr_event ev;
        unsigned iss = e->fsc | e->extra_iss;
        if (e->wnr) {
            iss |= (1u << A64_ESR_ISS_WNR);
        }
        uint64_t esr = mk_esr(A64_EC_DATA_SAME, iss);

        dec_fill_regs(&regs, A64_MODE_EL1H);
        aarch64_intr_decode_sync(&ev, &regs, esr, A64_FAR_RAW);

        assert_eq(INTR_REASON_MEMORY, ev.reason);
        assert_eq(e->access, ev.access);
    }

    /* WnR selects write, otherwise read. */
    {
        struct intr_event ev;
        dec_fill_regs(&regs, A64_MODE_EL1H);
        aarch64_intr_decode_sync(&ev, &regs,
                                 mk_esr(A64_EC_DATA_SAME,
                                        0x05u | (1u << A64_ESR_ISS_WNR)),
                                 A64_FAR_RAW);
        assert_eq(INTR_ACCESS_WRITE, ev.access);
    }
    {
        struct intr_event ev;
        dec_fill_regs(&regs, A64_MODE_EL1H);
        aarch64_intr_decode_sync(&ev, &regs,
                                 mk_esr(A64_EC_DATA_LOWER, 0x05u),
                                 A64_FAR_RAW);
        assert_eq(INTR_ACCESS_READ, ev.access);
    }
}

/* ── Case: a64_irq_fields ─────────────────────────────────────── */

static void case_a64_irq_fields(void)
{
    pt_regs_t regs;

    TEST_SUITE("a64_irq_fields");

    /* An IRQ carries no fault payload at all. */
    {
        struct intr_event ev;
        dec_fill_regs(&regs, A64_MODE_EL1H);
        aarch64_intr_decode_irq(&ev, &regs);

        check_event(&ev, INTR_IRQ, INTR_ORIGIN_KERNEL, INTR_REASON_OTHER,
                    INTR_ACCESS_UNKNOWN, false, 0, A64_SLOT_IRQ, 0, 0);
    }

    /* The IRQ origin follows the saved SPSR mode as well. */
    {
        struct intr_event ev;
        dec_fill_regs(&regs, A64_MODE_EL0T);
        aarch64_intr_decode_irq(&ev, &regs);
        assert_eq(INTR_ORIGIN_USER, ev.origin);
    }
    {
        struct intr_event ev;
        dec_fill_regs(&regs, 0x04u);
        aarch64_intr_decode_irq(&ev, &regs);
        assert_eq(INTR_ORIGIN_UNKNOWN, ev.origin);
    }
}

/* ── Case: a64_uaccess_abort_match ────────────────────────────── */

/* The PURE formal EL1 copy-fixup predicate
 * (kernel/include/arch/aarch64/uaccess.h).  It compares INPUTS only:
 * the exception snapshot, the registered window and the live
 * task/mm/root/TTBR0 facts are all plain values here, so no case
 * fabricates hardware recovery evidence — every assertion is the
 * predicate's own boolean. */
#define A64_FIX_LOAD_PC   0x00000000A0001000ULL
#define A64_FIX_STORE_PC  0x00000000A0002000ULL
#define A64_FIX_WIN_LO    0x0000000010000000ULL
#define A64_FIX_WIN_HI    0x0000000010001000ULL
#define A64_FIX_FAR       0x0000000010000080ULL
#define A64_FIX_TASK      0x0000000000011100ULL
#define A64_FIX_MM        0x0000000000022200ULL
#define A64_FIX_ROOT      0x0000000000003000ULL

struct a64_fix_fixture {
    struct aarch64_uaccess_abort  ab;
    struct aarch64_uaccess_window win;
    struct aarch64_uaccess_live   live;
};

static void fix_fixture(struct a64_fix_fixture *f, bool write)
{
    uint64_t iss = 0x05ULL | (write ? (1u << A64_ESR_ISS_WNR) : 0);

    f->ab = (struct aarch64_uaccess_abort){
        .esr       = ((uint64_t)A64_EC_DATA_SAME << A64_ESR_EC_SHIFT) | iss,
        .spsr      = 0x3c5ULL,      /* EL1h with D/A/F/I set */
        .pc        = write ? A64_FIX_STORE_PC : A64_FIX_LOAD_PC,
        .far       = A64_FIX_FAR,
        .read_ptr  = A64_FIX_FAR,   /* x1 at the LDTRB */
        .write_ptr = A64_FIX_FAR,   /* x0 at the STTRB */
    };
    f->win = (struct aarch64_uaccess_window){
        .present = true,
        .write   = write,
        .lo      = A64_FIX_WIN_LO,
        .hi      = A64_FIX_WIN_HI,
        .task    = (const void *)(uintptr_t)A64_FIX_TASK,
        .mm      = (const void *)(uintptr_t)A64_FIX_MM,
        .root_pa = A64_FIX_ROOT,
    };
    f->live = (struct aarch64_uaccess_live){
        .task     = (const void *)(uintptr_t)A64_FIX_TASK,
        .mm       = (const void *)(uintptr_t)A64_FIX_MM,
        .root_pa  = A64_FIX_ROOT,
        .ttbr0_pa = A64_FIX_ROOT,
    };
}

static bool fix_matches(const struct a64_fix_fixture *f)
{
    return aarch64_uaccess_abort_matches(&f->ab, &f->win, &f->live,
                                         A64_FIX_LOAD_PC, A64_FIX_STORE_PC);
}

static void case_a64_uaccess_abort_match(void)
{
    struct a64_fix_fixture f;

    TEST_SUITE("a64_uaccess_abort_match");

    /* The two positive shapes: a recoverable read and a recoverable
     * write abort of the exact unprivileged instruction, at the exact
     * user pointer, inside the registered window. */
    fix_fixture(&f, false);
    assert_true(fix_matches(&f));
    fix_fixture(&f, true);
    assert_true(fix_matches(&f));

    /* The complete M[4:0] must be EL1h.  Extra PSTATE bits are
     * allowed; a different mode is not. */
    fix_fixture(&f, false);
    f.ab.spsr = 0x05ULL;
    assert_true(fix_matches(&f));
    fix_fixture(&f, false);
    f.ab.spsr = 0x00ULL;                    /* EL0t */
    assert_false(fix_matches(&f));
    fix_fixture(&f, false);
    f.ab.spsr = 0x04ULL;                    /* EL1t */
    assert_false(fix_matches(&f));
    fix_fixture(&f, false);
    f.ab.spsr = 0x0dULL;                    /* SVC/other mode */
    assert_false(fix_matches(&f));

    /* EC: only the same-EL data abort is a copy fault. */
    fix_fixture(&f, false);
    f.ab.esr = ((uint64_t)A64_EC_DATA_LOWER << A64_ESR_EC_SHIFT) | 0x05ULL;
    assert_false(fix_matches(&f));
    fix_fixture(&f, false);
    f.ab.esr = ((uint64_t)A64_EC_INSN_SAME << A64_ESR_EC_SHIFT) | 0x05ULL;
    assert_false(fix_matches(&f));
    fix_fixture(&f, false);
    f.ab.esr = ((uint64_t)A64_EC_SVC_LOWER << A64_ESR_EC_SHIFT);
    assert_false(fix_matches(&f));

    /* FSC outside translation/access/permission faults. */
    fix_fixture(&f, false);
    f.ab.esr = ((uint64_t)A64_EC_DATA_SAME << A64_ESR_EC_SHIFT) | 0x03ULL;
    assert_false(fix_matches(&f));
    fix_fixture(&f, false);
    f.ab.esr = ((uint64_t)A64_EC_DATA_SAME << A64_ESR_EC_SHIFT) | 0x10ULL;
    assert_false(fix_matches(&f));

    /* Real syndrome bits: S1PTW (bit 7), CM (bit 8) and FnV (bit 10)
     * each make the abort unrecoverable on their own. */
    fix_fixture(&f, false);
    f.ab.esr |= (1u << A64_ESR_ISS_S1PTW);
    assert_false(fix_matches(&f));
    fix_fixture(&f, false);
    f.ab.esr |= (1u << A64_ESR_ISS_CM);
    assert_false(fix_matches(&f));
    fix_fixture(&f, false);
    f.ab.esr |= (1u << A64_ESR_ISS_FNV);
    assert_false(fix_matches(&f));

    /* WnR must agree with the registered direction. */
    fix_fixture(&f, true);
    f.ab.esr &= ~(1u << A64_ESR_ISS_WNR);         /* read abort, write window */
    f.ab.pc = A64_FIX_LOAD_PC;
    assert_false(fix_matches(&f));
    fix_fixture(&f, false);
    f.ab.esr |= (1u << A64_ESR_ISS_WNR);          /* write abort, read window */
    f.ab.pc = A64_FIX_STORE_PC;
    assert_false(fix_matches(&f));

    /* The faulting PC must be exactly the direction's user instruction. */
    fix_fixture(&f, false);
    f.ab.pc = A64_FIX_STORE_PC;
    assert_false(fix_matches(&f));
    fix_fixture(&f, true);
    f.ab.pc = A64_FIX_LOAD_PC;
    assert_false(fix_matches(&f));
    fix_fixture(&f, false);
    f.ab.pc += 4;
    assert_false(fix_matches(&f));

    /* FAR must equal the user pointer the instruction still holds. */
    fix_fixture(&f, false);
    f.ab.far = A64_FIX_FAR + 1;
    assert_false(fix_matches(&f));
    fix_fixture(&f, true);
    f.ab.far = A64_FIX_FAR + 1;
    assert_false(fix_matches(&f));

    /* FAR must lie inside the registered half-open window. */
    fix_fixture(&f, false);
    f.ab.far = A64_FIX_WIN_LO - 1;
    f.ab.read_ptr = f.ab.far;
    assert_false(fix_matches(&f));
    fix_fixture(&f, false);
    f.ab.far = A64_FIX_WIN_HI;
    f.ab.read_ptr = f.ab.far;
    assert_false(fix_matches(&f));

    /* No window: the fixup never invents one. */
    fix_fixture(&f, false);
    f.win.present = false;
    assert_false(fix_matches(&f));

    /* The window's own identity fields must be present. */
    fix_fixture(&f, false);
    f.win.task = NULL;
    assert_false(fix_matches(&f));
    fix_fixture(&f, false);
    f.win.mm = NULL;
    assert_false(fix_matches(&f));
    fix_fixture(&f, false);
    f.win.root_pa = 0;
    assert_false(fix_matches(&f));

    /* A different task, mm or root — live vs registered — is never a
     * match.  Both the mm root AND the actual TTBR0 must agree. */
    fix_fixture(&f, false);
    f.live.task = (const void *)(uintptr_t)(A64_FIX_TASK + 0x100);
    assert_false(fix_matches(&f));
    fix_fixture(&f, false);
    f.live.mm = (const void *)(uintptr_t)(A64_FIX_MM + 0x100);
    assert_false(fix_matches(&f));
    fix_fixture(&f, false);
    f.live.root_pa = A64_FIX_ROOT + 0x1000;
    assert_false(fix_matches(&f));
    fix_fixture(&f, false);
    f.live.ttbr0_pa = A64_FIX_ROOT + 0x1000;
    assert_false(fix_matches(&f));
}


HOST_CASE(HOSTTEST_SUITE_ID, sync_fatal_preserves_raw, NULL, sync_fatal_preserves_raw, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, irq_gic_once, NULL, irq_gic_once, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, bad_mode_or_payload, NULL, bad_mode_or_payload, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, el0_sync_formal_frame, NULL, el0_sync_formal_frame, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, el0_sync_rejects, NULL, el0_sync_rejects, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, a64_modes_and_classes, NULL, case_a64_modes_and_classes, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, a64_el0_slots, NULL, case_a64_el0_slots, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, a64_far_validity, NULL, case_a64_far_validity, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, a64_abort_access, NULL, case_a64_abort_access, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, a64_irq_fields, NULL, case_a64_irq_fields, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, a64_uaccess_abort_match, NULL, case_a64_uaccess_abort_match, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
