/* @os01-test
 * id: test_vmm_gate_suite
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: pr
 * link: smp-starting-gate
 * scenarios: [sched.vmm_gate.migration]
 */
/* Aggregated VMM gate + SMP starting-gate host suite
 * (consolidates test_foundational_primitives and test_smp_starting_gate). */
/* hosttests/cases/test_smp_starting_gate.c — M3.5 Task 23.
 *
 * Integration-behavior coverage for the smp_starting / ipi_ready_publish_and_count
 * / vmm_gate_check trio (kernel/arch/aarch64/memory/vmm_gate.c).
 *
 * The atomic per-primitive semantics are pinned by
 * hosttests/cases/test_foundational_primitives.c (21/21 in suite_smp_starting_and_gate):
 *
 *   - smp_starting_enter second call → violation
 *   - vmm_gate_check pre-SMP (smp_starting==0) → pass
 *   - vmm_gate_check post-SMP, ipi_ready_count == dtb_cpu_count → pass
 *   - vmm_gate_check post-SMP, ipi_ready_count <  dtb_cpu_count → violation
 *
 * This file pins the BSP+AP INTEGRATION contract: the SAME function
 * (ipi_ready_publish_and_count) is the one-shot publication site for
 * BOTH the BSP (in main.c after IRQs unmask) and every AP (in smp.c
 * secondary_idle after its own IRQ unmask + GIC target init). The
 * end-to-end assertion is: after both BSP and AP publish, the count
 * matches dtb_cpu_count() and the gate is open.
 *
 * The BSP-side publish ordering (smp_starting_enter before
 * smp_boot_aps; ipi_ready_publish_and_count(0) after
 * arch_local_irq_enable) and the AP-side ordering (gic_target_bit_init
 * + arch_local_irq_enable before ipi_ready_publish_and_count(cpu))
 * are pinned by test_double_state_publish.c — REFERENCED, not
 * duplicated here.
 *
 * Cases (numbering matches the brief):
 *   1. Pre-SMP exception: smp_starting=0, ipi_ready_count=0 →
 *      vmm_gate_check passes. REFERENCED in
 *      test_foundational_primitives.c::suite_smp_starting_and_gate
 *      line 110; this file extends the integration scenario from the
 *      same vmm_gate production object by also asserting the negative
 *      path right BEFORE the latch fires.
 *
 *   2. Post-SMP, ipi_ready_count < dtb_cpu_count → violation.
 *      Drive via PUBLIC API: smp_starting_enter() (latch=1),
 *      ipi_ready_publish_and_count(0) (count→1); with dtb_cpu_count=2
 *      the gate trips. vmm_gate.c's static counters are deliberately
 *      NOT test-hooked — this drives the real contract.
 *
 *   3. Post-SMP, ipi_ready_count == dtb_cpu_count → pass.
 *      Continue from case 2: ipi_ready_publish_and_count(1)
 *      (count→2 == dtb_cpu_count=2); vmm_gate_check passes.
 *
 *   4. smp_starting_enter twice → violation. REFERENCED in
 *      test_foundational_primitives.c::suite_smp_starting_and_gate
 *      line 114. The second call (line 114 of the foundational test)
 *      trips the one-way latch after vmm_gate_check has already
 *      latched smp_starting.
 *
 *   5. Source-scan audit: every public entry in
 *      kernel/arch/aarch64/memory/page_table.c (aarch64_pt_*) and
 *      kernel/arch/aarch64/memory/vmm_backend.c (arch_vmm_*) calls
 *      vmm_gate_check() as the first meaningful statement of its body.
 *
 *      Exceptions (documented, NOT a regression):
 *        - aarch64_pt_init_locks: pre-SMP one-shot init (called before
 *          smp_starting_enter is even reachable).
 *        - aarch64_pt_encode_block_desc: pure descriptor encoder; never
 *          mutates a page table.
 *        - The thin forwarders aarch64_pt_map_4k / _map_4k_new /
 *          _unmap_4k delegate to their _ext twins whose first
 *          statement is vmm_gate_check(). The audit accepts "body is
 *          a single return X_ext(...)" as an equivalent gate-first
 *          contract for these wrappers.
 *        - aarch64_pt_query_4k: const-cast forwarder (one declaration
 *          `uint64_t *r = (uint64_t *)root;` before the delegating
 *          return). The cast is a pure type-pun, never touches VMM
 *          state, never allocates; the gate check fires inside the
 *          _ext sibling before any descriptor walk. Documented as a
 *          narrow exception to keep the audit contract honest.
 *
 *      arch_vmm_init() in vmm_backend.c DOES open with vmm_gate_check
 *      (line 238) — it is NOT in the exception list. All other
 *      arch_vmm_* in vmm_backend.c are first-statement vmm_gate_check.
 *
 *      The brief's main.c latch order is covered by
 *      test_double_state_publish.c (referenced, not duplicated).
 */

#include <test_framework.h>
#include <errno.h>
#include <stdint.h>
#include <stdbool.h>
#include <setjmp.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include <arch/aarch64/dtb.h>
#include <arch/aarch64/vmm_gate.h>
#include <lib/cpumask.h>

#ifndef OS01_KERNEL_SRC
#error "OS01_KERNEL_SRC must be defined to the kernel source root"
#endif

/* ── percpu_data[] stub (vmm_gate.o only references by symbol name) ──
 * Layout mirrors hosttests/mock/vmm_gate_test_runtime.h (16-byte tail:
 * self, need_resched, ipi_ready, tlb_ack_gen). The test owns the
 * definition so we can observe percpu_data[].ipi_ready in the
 * BSP/AP publish assertions. */
typedef struct {
    uint64_t self, need_resched;
    uint32_t online, scheduler_ok;
    uint32_t nr_running, cpu_capacity, cpu_arch_id;
    uint32_t ipi_ready, tlb_ack_gen;
} vmm_test_percpu_t;
#define MIG_TOPOLOGY_CPUS  65u
#define MIG_TABLE_SLOTS     66u
static vmm_test_percpu_t mock_percpu_data[MIG_TABLE_SLOTS];
vmm_test_percpu_t *percpu_data = mock_percpu_data;

static bool mock_boot_creation_open = false;
bool sched_boot_creation_open(void) { return mock_boot_creation_open; }

/* Controllable caller CPU for aarch64_user_mm_runtime_check() (M4).
 * The production gate object reads this through the mock cpu_id()
 * from vmm_gate_test_runtime.h. Default BSP. */
uint32_t g_test_cpu_id = 0;

/* dtb_cpu_count is settable so case 2/3 can drive the count-vs-cpu
 * mismatch on demand.  P3: the production gate object bounds every
 * percpu_data[] admission by the allocated per-CPU table capacity —
 * this fixture keeps the compile-time 8-slot mock table. */
static uint32_t mock_cpu_count_val = 2;
uint32_t num_cpus = 2;
static uint32_t mock_percpu_capacity_val = 8;
uint32_t percpu_table_capacity(void) { return mock_percpu_capacity_val; }
uint32_t dtb_cpu_count(void) { return mock_cpu_count_val; }
static uint32_t g_kfree_calls = 0;
void *kzalloc(size_t sz) { return calloc(1, sz); }
size_t kfree(void *p)
{
    if (p)
        g_kfree_calls++;
    free(p);
    return 0;
}

/* Weak-default vmm_gate_violation override (the kernel default spins
 * forever). Mirrors test_foundational_primitives.c exactly. */
static jmp_buf viol_jb;
static int viol_armed;
void vmm_gate_violation(const char *reason)
{
    (void)reason;
    if (viol_armed) {
        viol_armed = 0;
        longjmp(viol_jb, 1);
    }
    fprintf(stderr, "vmm_gate_violation outside armed test\n");
    exit(2);
}

/* A violation = one assertion passes. The macro expansion keeps
 * setjmp and longjmp in the same function frame (statement
 * expression), so the probed statement must run inside the armed
 * window. */
#define EXPECT_VIOLATION(stmt) __extension__ ({ \
    int _hit; \
    if (setjmp(viol_jb) == 0) { \
        viol_armed = 1; \
        stmt; \
        viol_armed = 0; \
        _hit = 0;                       /* violation did NOT fire */ \
    } else { \
        _hit = 1;                       /* captured */ \
    } \
    _hit; })

/* ── Case 1: pre-SMP exception (extends the foundational coverage) ── */

static void case_pre_smp_exception(void)
{
    TEST_SUITE("case 1: pre-SMP vmm_gate_check is a pass (extends foundational)");

    /* smp_starting is 0 at process start; vmm_gate_check must return
     * without violation. foundational_primitives.c asserts the same
     * property (suite_smp_starting_and_gate line 110); we re-assert
     * here because cases 2–3 latch smp_starting permanently and we
     * need the negative baseline right before that latch fires. */
    vmm_gate_check();
    /* And once more, deterministically, to prove idempotence. */
    vmm_gate_check();

    /* M4: before bring-up starts the user-mm runtime check must refuse
     * with -EAGAIN regardless of the (ambient) mock topology. */
    assert_eq(-EAGAIN, aarch64_user_mm_runtime_check());
}

/* ── Cases 2 + 3: BSP+AP both publish via the SAME function ───────── */

/* Cases 2 and 3 share state (smp_starting is process-static in
 * vmm_gate.c). They run in one ordered flow: enter the SMP bring-up
 * gate, publish BSP, observe the count<cpu_count violation, then
 * publish AP and observe the gate opening. */
static void case_post_smp_count_mismatch_then_match(void)
{
    TEST_SUITE("case 2 + 3: smp_starting=1, count < cpu_count → violation; "
               "count == cpu_count → pass (BSP+AP both publish)");

    /* BSP-side: latch the SMP gate. After this, vmm_gate_check refuses
     * to admit a VMM change until every DTB CPU has published ipi_ready. */
    smp_starting_enter();

    /* M4: single-core topology, BSP caller, no IPI published yet →
     * -EAGAIN (bring-up entered but readiness not reached). The mock
     * values are restored immediately so the M3 flow below is unchanged. */
    mock_cpu_count_val = 1;
    assert_eq(-EAGAIN, aarch64_user_mm_runtime_check());
    mock_cpu_count_val = 2;

    /* ipi_ready_publish_and_count is the SINGLE one-shot publication
     * site for BSP and APs alike — per the v3 fix for item 9. */
    ipi_ready_publish_and_count(0);
    assert_eq(1u, percpu_data[0].ipi_ready);

    /* BSP alone is not enough — DTB reports 2 CPUs (mock_cpu_count_val=2),
     * so the gate MUST refuse. vmm_gate_check pre-condition: count(1)
     * < cpu_count(2). */
    assert_true(EXPECT_VIOLATION(vmm_gate_check()));

    /* M4/C2: with 2 DTB CPUs and only BSP ipi_ready published (AP IPI
     * not ready yet), aarch64_user_mm_runtime_check() must return -EAGAIN. */
    percpu_data[0].online = 1;
    percpu_data[0].scheduler_ok = 1;
    mock_cpu_count_val = 2;
    assert_eq(-EAGAIN, aarch64_user_mm_runtime_check());

    /* M4: BSP published (count == 1) on a single-core topology → the
     * user-mm runtime check admits. Restored right after. */
    mock_cpu_count_val = 1;
    assert_eq(0, aarch64_user_mm_runtime_check());
    mock_cpu_count_val = 2;

    /* AP(1) publishes through the same function. count is now 2. */
    ipi_ready_publish_and_count(1);
    assert_eq(1u, percpu_data[1].ipi_ready);

    /* Now count(2) == cpu_count(2): the gate opens. The harness
     * exercising this contract is the integration-level proof that
     * BSP and AP both publish ipi_ready through ipi_ready_publish_and_count. */
    vmm_gate_check();

    /* C2: during BSP boot-5 creation window, aarch64_user_pick_cpu()
     * only picks 0 even when all DTB IPIs are ready, with mask 1. */
    cpumask_t picked_mask = {0};
    num_cpus = mock_cpu_count_val;
    percpu_data[0].scheduler_ok = 0;
    mock_boot_creation_open = true;
    assert_eq(0, aarch64_user_pick_cpu(&picked_mask));
    assert_true(cpumask_test(0, &picked_mask) && cpumask_next(0, &picked_mask) >= num_cpus);
    assert_eq(0, aarch64_user_pick_cpu(&picked_mask));
    assert_true(cpumask_test(0, &picked_mask) && cpumask_next(0, &picked_mask) >= num_cpus);
    mock_boot_creation_open = false;

    /* C2: after BSP and AP scheduler_ok are published, two runtime
     * aarch64_user_pick_cpu() calls return 1, 0 in order, mask 3. */
    percpu_data[0].scheduler_ok = 1;
    percpu_data[1].online = 1;
    percpu_data[1].scheduler_ok = 1;
    assert_eq(1, aarch64_user_pick_cpu(&picked_mask));
    assert_true(cpumask_test(0, &picked_mask) && cpumask_test(1, &picked_mask));
    assert_eq(0, aarch64_user_pick_cpu(&picked_mask));
    assert_true(cpumask_test(0, &picked_mask) && cpumask_test(1, &picked_mask));

    /* Three target gates (online, ipi_ready, scheduler_ok) each exclude
     * CPU0 when cleared, leaving CPU1 (mask 2). */
    percpu_data[0].online = 0;
    assert_eq(1, aarch64_user_pick_cpu(&picked_mask));
    assert_true(!cpumask_test(0, &picked_mask) && cpumask_test(1, &picked_mask));
    percpu_data[0].online = 1;

    percpu_data[0].ipi_ready = 0;
    assert_eq(1, aarch64_user_pick_cpu(&picked_mask));
    assert_true(!cpumask_test(0, &picked_mask) && cpumask_test(1, &picked_mask));
    percpu_data[0].ipi_ready = 1;

    percpu_data[0].scheduler_ok = 0;
    assert_eq(1, aarch64_user_pick_cpu(&picked_mask));
    assert_true(!cpumask_test(0, &picked_mask) && cpumask_test(1, &picked_mask));

    /* Empty ready set returns -EAGAIN and frees/zeroes allowed_cpus. */
    percpu_data[1].scheduler_ok = 0;
    assert_eq(-EAGAIN, aarch64_user_pick_cpu(&picked_mask));
    assert_true(picked_mask.bits == NULL);

    percpu_data[0].scheduler_ok = 1;
    percpu_data[1].scheduler_ok = 1;

    /* Bumping cpu_count up again makes the gate re-trip (defensive —
     * confirms we are reading the live counter, not a cached value). */
    mock_cpu_count_val = 3;
    assert_true(EXPECT_VIOLATION(vmm_gate_check()));
    mock_cpu_count_val = 2;
    vmm_gate_check();
}

/* ── Case 4: smp_starting_enter twice → violation (REFERENCED) ─────── */

/* foundational_primitives.c::suite_smp_starting_and_gate line 114
 * already proves this in isolation. We deliberately do NOT call
 * smp_starting_enter() again here — by cases 2/3 the latch is already
 * armed, and another call would be redundant. The case is a
 * documentation/test-list marker; the actual assertion lives in the
 * foundational suite. */
static void case_smp_starting_enter_twice_referenced(void)
{
    TEST_SUITE("case 4: smp_starting_enter twice → violation (REFERENCED in "
               "test_foundational_primitives.c::suite_smp_starting_and_gate)");
    /* Marker only — see comment. No runtime assertion here. */
    assert_true(true);
}

/* ── Case 5: source-scan audit (gate-check-first per public entry) ── */

/* Tiny file slurper. The libc stdio.h shim (force-included via
 * test_platform.h) has no fseek/ftell, so grow the buffer by read
 * chunks. */
static char *slurp(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) return NULL;
    size_t cap = 1 << 14, len = 0;
    char *buf = malloc(cap);
    if (!buf) { fclose(f); return NULL; }
    for (;;) {
        if (len + 4096 + 1 > cap) {
            cap *= 2;
            char *nb = realloc(buf, cap);
            if (!nb) { free(buf); fclose(f); return NULL; }
            buf = nb;
        }
        size_t got = fread(buf + len, 1, 4096, f);
        len += got;
        if (got < 4096) break;
    }
    buf[len] = '\0';
    fclose(f);
    return buf;
}

/* Strip C++ line and C block comments IN PLACE so tokens inside
 * comments can never satisfy the gate-check scan. */
static void strip_comments(char *s)
{
    char *w = s, *r = s;
    while (*r) {
        if (r[0] == '/' && r[1] == '/') {
            while (*r && *r != '\n') r++;
        } else if (r[0] == '/' && r[1] == '*') {
            r += 2;
            while (*r && !(r[0] == '*' && r[1] == '/')) r++;
            if (*r) r += 2;
        } else {
            *w++ = *r++;
        }
    }
    *w = '\0';
}

/* Find the byte offset of the first `{` that opens the body of the
 * function whose signature begins at `sig_start`. Returns -1 if no
 * brace is found before the next top-level `{` (the heuristic is
 * enough for the audited files: no nested function definitions). */
static long find_body_open(const char *src, long sig_start)
{
    const char *p = src + sig_start;
    while (*p && *p != '{') p++;
    return (p && *p == '{') ? (long)(p - src) : -1L;
}

/* Find the matching closing brace for the `{` at `body_open`. Returns
 * the offset just past the `}`. Brace depth counting; the audited
 * files do not carry macros with unbalanced braces inside the function
 * bodies. */
static long find_body_close(const char *src, long body_open)
{
    int depth = 0;
    const char *p = src + body_open;
    while (*p) {
        if (*p == '{') depth++;
        else if (*p == '}') {
            depth--;
            if (depth == 0) return (long)(p - src + 1);
        }
        p++;
    }
    return -1L;
}

/* The "first meaningful statement" predicate. True iff the first
 * non-whitespace, non-comment token after the opening `{` is the
 * literal string `vmm_gate_check();`, OR the body is a single
 * `return <ident>(...);` forwarder (delegates to a sibling whose
 * own first statement is the gate check — audited separately for
 * the _ext twins below). */
static int first_stmt_is_gate_check(const char *body, size_t body_len)
{
    /* Skip whitespace. */
    size_t i = 0;
    while (i < body_len && (body[i] == ' ' || body[i] == '\t' ||
                            body[i] == '\n' || body[i] == '\r'))
        i++;
    if (i >= body_len) return 0;

    /* Direct check: "vmm_gate_check();" at the head. */
    static const char k_gate[] = "vmm_gate_check();";
    size_t klen = sizeof(k_gate) - 1;
    if (i + klen <= body_len && memcmp(body + i, k_gate, klen) == 0)
        return 1;

    /* Forwarder check: "return <ident>(...)" then optional whitespace
     * then closing brace. The <ident> must end with `_ext` and the
     * next char must be `(` (the audited _ext twins are the canonical
     * delegation target). */
    static const char k_ret[] = "return ";
    size_t rlen = sizeof(k_ret) - 1;
    if (i + rlen > body_len || memcmp(body + i, k_ret, rlen) != 0)
        return 0;
    size_t j = i + rlen;
    while (j < body_len && (body[j] == ' ' || body[j] == '\t')) j++;
    size_t name_start = j;
    while (j < body_len && (body[j] == '_' || body[j] == ':' ||
                            (body[j] >= 'a' && body[j] <= 'z') ||
                            (body[j] >= 'A' && body[j] <= 'Z') ||
                            (body[j] >= '0' && body[j] <= '9')))
        j++;
    /* Must reference the _ext variant — the four documented wrappers
     * in page_table.c all delegate to a *_ext sibling. Check the LAST
     * 4 chars of the identifier are `_ext` and the next char is `(`. */
    static const char k_ext[] = "_ext";
    size_t elen = sizeof(k_ext) - 1;
    if (j - name_start < elen) return 0;
    if (memcmp(body + j - elen, k_ext, elen) != 0) return 0;
    if (j >= body_len || body[j] != '(') return 0;
    /* Closing brace must come within the next 256 bytes (the
     * forwarders are single-line returns). */
    size_t k = j;
    while (k < body_len && k < i + 256) {
        if (body[k] == '}') return 1;
        k++;
    }
    return 0;
}

/* Public-entry list for page_table.c (aarch64_pt_*). Exceptions are
 * either pre-SMP init (init_locks) or a pure encoder (encode_block_desc)
 * and are documented in the audit's failure message so a future
 * contributor sees why they are skipped.
 *
 * `via_prepare` (aarch64 M4 user-mm plan Task 2): the four 4 KiB
 * arch_vmm_* entries open with the shared prepare_4k_root() preflight
 * instead of a literal vmm_gate_check() first statement — the gate
 * moves INSIDE the helper, after the user-mm ownership/runtime/busy
 * checks. Such entries are audited by audit_prepare_4k_root_entry()
 * (preflight before any page-table call, error return before it, and
 * the helper itself passing the M3 gate before admitting). Partial
 * initializers leave the field 0 for every other entry. */
typedef struct {
    const char *signature;   /* needle: the exact signature line */
    int         exempt;      /* 1 = documented exception */
    const char *reason;      /* why exempt */
    int         via_prepare; /* 1 = audited via prepare_4k_root() */
} entry_spec_t;

static const entry_spec_t k_page_table_entries[] = {
    { "int aarch64_pt_init_locks(void)",
      1, "pre-SMP one-shot lock init (called before smp_starting_enter is reachable)" },
    { "int aarch64_pt_map_4k(uint64_t *root, uint64_t va, uint64_t pa,",
      0, NULL },
    { "int aarch64_pt_map_4k_new(uint64_t *root, uint64_t va, uint64_t pa,",
      0, NULL },
    { "int aarch64_pt_query_4k(const uint64_t *root, uint64_t va,",
      1, "const-cast forwarder to _ext sibling; the cast is a pure type-pun "
         "and the gate check fires inside the _ext call before any walk" },
    { "int aarch64_pt_unmap_4k(uint64_t *root, uint64_t va,",
      0, NULL },
    { "int aarch64_pt_map_4k_ext(uint64_t *root, uint64_t va, uint64_t pa,",
      0, NULL },
    { "int aarch64_pt_query_4k_ext(const uint64_t *root, uint64_t va,",
      0, NULL },
    { "int aarch64_pt_unmap_4k_ext(uint64_t *root, uint64_t va,",
      0, NULL },
    { "int aarch64_pt_replace_4k(uint64_t *root, uint64_t va, uint64_t pa,",
      0, NULL },
    { "uint64_t aarch64_pt_encode_block_desc(uint64_t pa, uint32_t perm,",
      1, "pure descriptor encoder; never mutates a page table" },
    { "int aarch64_pt_map_2m_block(uint64_t *root, uint64_t va, uint64_t pa,",
      0, NULL },
    { "int aarch64_pt_unmap_2m_block(uint64_t *root, uint64_t va,",
      0, NULL },
    { "int aarch64_pt_split_block_2m(uint64_t *root, uint64_t va)",
      0, NULL },
    { "int aarch64_pt_read_l2_desc(const uint64_t *root, uint64_t va,",
      0, NULL },
    { "bool aarch64_pt_range_accessible(const uint64_t *root, uint64_t va,",
      0, NULL },
    { "int aarch64_pt_walk_4k(uint64_t *root, uint64_t start_va, uint64_t end_va,",
      0, NULL },
    { "int aarch64_pt_teardown_user_4k(uint64_t *root,",
      0, NULL },
};

static const entry_spec_t k_vmm_backend_entries[] = {
    { "int arch_vmm_init(void)",
      0, NULL, 0 },
    { "int arch_vmm_map_4k_new(uint64_t *pgdir, uint64_t phys, uint64_t virt,",
      0, NULL, 1 },
    { "int arch_vmm_query_4k(uint64_t *pgdir, uint64_t virt, uint64_t *phys_out,",
      0, NULL, 1 },
    { "int arch_vmm_unmap_4k(uint64_t *pgdir, uint64_t virt, uint64_t *phys_out,",
      0, NULL, 1 },
    { "int arch_vmm_update_4k(uint64_t *pgdir, uint64_t phys, uint64_t virt,",
      0, NULL, 1 },
    { "int arch_vmm_walk_4k(uint64_t *pgdir, uint64_t start_va, uint64_t end_va,",
      0, NULL, 1 },
    { "int arch_vmm_user_teardown_4k(uint64_t *pgdir,",
      0, NULL, 1 },
    { "int arch_vmm_user_batch_begin(uint64_t *pgdir, bool write,",
      0, NULL, 1 },
    { "int arch_vmm_map_2m(uint64_t *pgdir, uint64_t phys, uint64_t virt,",
      0, NULL, 0 },
    { "int arch_vmm_unmap_2m(uint64_t *pgdir, uint64_t virt, uint64_t *phys_out)",
      0, NULL, 0 },
    { "int arch_vmm_split_2m_to_4k(uint64_t *pgdir, uint64_t virt)",
      0, NULL, 0 },
};

static long find_idx(const char *hay, const char *needle)
{
    const char *p = strstr(hay, needle);
    return p ? (long)(p - hay) : -1L;
}

/* Bounded needle search (the audited bodies are slices of a larger
 * buffer, not NUL-terminated). Returns the offset inside [hay, hay+len)
 * or -1. */
static long find_in(const char *hay, size_t len, const char *needle)
{
    size_t n = strlen(needle);
    if (n == 0 || len < n) return -1L;
    for (size_t i = 0; i + n <= len; i++)
        if (memcmp(hay + i, needle, n) == 0)
            return (long)i;
    return -1L;
}

/* Audit one via_prepare entry (aarch64 M4 user-mm plan Task 2): the
 * shared prepare_4k_root() preflight must run BEFORE any page-table
 * call in the entry body, its error must return before that call
 * (`if (rc) return rc;` guard), and the helper's own body must order
 * ownership → runtime check → busy → vmm_gate_check so the M3 gate
 * is the LAST thing to admit. The caller has already stripped
 * comments from `src`. Returns the number of failures (0 or 1). */
static int audit_prepare_4k_root_entry(const char *src,
                                       const char *body, size_t body_len,
                                       const char *file_desc,
                                       const char *sig_name)
{
    static const char k_prep_sig[] = "static int prepare_4k_root(";
    static const char k_prepare[]  = "prepare_4k_root(";
    static const char k_guard[]    = "if (rc) return rc;";
    static const char k_pt[]       = "aarch64_pt_";
    static const char k_owns[]     = "aarch64_user_mm_owns_root";
    static const char k_runtime[]  = "aarch64_user_mm_runtime_check";
    static const char k_busy[]     = "aarch64_user_mm_root_busy";
    static const char k_gate[]     = "vmm_gate_check";

    long prep = find_in(body, body_len, k_prepare);
    if (prep < 0) {
        printf("  [AUDIT-FAIL] %s: \"%s\" does not call prepare_4k_root()\n",
               file_desc, sig_name);
        return 1;
    }
    long first_pt = find_in(body, body_len, k_pt);
    if (first_pt >= 0) {
        if (prep > first_pt) {
            printf("  [AUDIT-FAIL] %s: \"%s\" reaches aarch64_pt_* "
                   "before prepare_4k_root()\n", file_desc, sig_name);
            return 1;
        }
        long guard = find_in(body, body_len, k_guard);
        if (guard < 0 || guard < prep || guard > first_pt) {
            printf("  [AUDIT-FAIL] %s: \"%s\" lacks an `if (rc) return rc;` "
                   "guard between prepare_4k_root() and the first "
                   "page-table call\n", file_desc, sig_name);
            return 1;
        }
    }

    long psig = find_idx(src, k_prep_sig);
    if (psig < 0) {
        printf("  [AUDIT-FAIL] %s: prepare_4k_root() definition not found\n",
               file_desc);
        return 1;
    }
    long pbody_open = find_body_open(src, psig);
    long pbody_close = (pbody_open >= 0) ? find_body_close(src, pbody_open) : -1L;
    if (pbody_open < 0 || pbody_close < 0) {
        printf("  [AUDIT-FAIL] %s: prepare_4k_root() body not found\n",
               file_desc);
        return 1;
    }
    const char *pbody = src + pbody_open + 1;
    size_t plen = (size_t)(pbody_close - pbody_open - 1);
    long o_owns  = find_in(pbody, plen, k_owns);
    long o_rt    = find_in(pbody, plen, k_runtime);
    long o_busy  = find_in(pbody, plen, k_busy);
    if (o_owns < 0 || o_rt < 0 || o_busy < 0 ||
        !(o_owns < o_rt && o_rt < o_busy)) {
        printf("  [AUDIT-FAIL] %s: prepare_4k_root() order is not "
               "owns_root → runtime_check → root_busy\n", file_desc);
        return 1;
    }
    /* The M3 gate must ADMIT the user path: a vmm_gate_check() call
     * must follow the busy check.  (The kernel_map branch legitimately
     * gates first, so first-occurrence ordering would false-fail —
     * search only the tail after root_busy.) */
    long o_gate = find_in(pbody + o_busy, plen - (size_t)o_busy, k_gate);
    if (o_gate < 0) {
        printf("  [AUDIT-FAIL] %s: prepare_4k_root() admits without "
               "passing vmm_gate_check after the busy check\n", file_desc);
        return 1;
    }
    return 0;
}

/* Audit one file: walk k_entries[], for each non-exempt entry find
 * the body and assert first_stmt_is_gate_check. Returns the number
 * of failures. */
static int audit_gate_check_first(const char *path,
                                  const entry_spec_t *entries,
                                  size_t n_entries,
                                  const char *file_desc)
{
    char *src = slurp(path);
    assert_not_null(src);
    if (!src) return (int)n_entries;
    strip_comments(src);

    int fails = 0;
    for (size_t i = 0; i < n_entries; i++) {
        const entry_spec_t *e = &entries[i];
        if (e->exempt) {
            /* Documented exception — confirm the signature exists
             * (the file still owns it) but skip the gate-check
             * assertion. */
            long sig = find_idx(src, e->signature);
            assert_true(sig >= 0);
            continue;
        }
        long sig = find_idx(src, e->signature);
        if (sig < 0) {
            printf("  [AUDIT-MISS] %s: signature \"%s\" not found\n",
                   file_desc, e->signature);
            fails++;
            continue;
        }
        long body_open = find_body_open(src, sig);
        if (body_open < 0) {
            printf("  [AUDIT-MISS] %s: body open not found for \"%s\"\n",
                   file_desc, e->signature);
            fails++;
            continue;
        }
        long body_close = find_body_close(src, body_open);
        if (body_close < 0) {
            printf("  [AUDIT-MISS] %s: body close not found for \"%s\"\n",
                   file_desc, e->signature);
            fails++;
            continue;
        }
        size_t body_len = (size_t)(body_close - body_open - 1);
        /* The body we hand the predicate starts AFTER the opening `{`
         * (the open brace itself is not a statement). */
        const char *body = src + body_open + 1;
        if (e->via_prepare) {
            /* M4: the four 4 KiB entries route through the shared
             * prepare_4k_root() preflight; audited separately below
             * (prepare before any page-table call, error return
             * guard, helper passes the M3 gate). */
            if (audit_prepare_4k_root_entry(src, body, body_len,
                                            file_desc,
                                            e->signature) != 0)
                fails++;
            continue;
        }
        if (!first_stmt_is_gate_check(body, body_len)) {
            printf("  [AUDIT-FAIL] %s: first stmt of \"%s\" is NOT "
                   "vmm_gate_check(); (or a return ..._ext(...) delegator)\n",
                   file_desc, e->signature);
            fails++;
        }
    }
    free(src);
    return fails;
}

static int g_gate_audit_fails = 0;

/* M4 spec (运行期门控与检查顺序): "创建、销毁和用户根的四个 M3 入口均
 * 使用该检查" — aarch64_user_mm_destroy must run the user-mm runtime
 * gate like create does.  Pinned by source scan: the destroy body must
 * call aarch64_user_mm_runtime_check.  (user_mm.c is aarch64-kernel
 * only, so a link-level host test cannot reach it.) */
static int audit_destroy_runtime_gate(const char *path)
{
    static const char k_sig[] = "int aarch64_user_mm_destroy(mm_t *mm)";
    static const char k_gate[] = "aarch64_user_mm_runtime_check";
    char *src = slurp(path);
    assert_not_null(src);
    strip_comments(src);
    int fails = 0;
    long sig = find_idx(src, k_sig);
    if (sig < 0) {
        printf("  [AUDIT-MISS] user_mm.c: destroy signature not found\n");
        fails++;
    } else {
        long body_open = find_body_open(src, sig);
        long body_close = (body_open >= 0) ? find_body_close(src, body_open) : -1L;
        if (body_open < 0 || body_close < 0) {
            printf("  [AUDIT-MISS] user_mm.c: destroy body not found\n");
            fails++;
        } else {
            const char *body = src + body_open + 1;
            size_t len = (size_t)(body_close - body_open - 1);
            if (find_in(body, len, k_gate) < 0) {
                printf("  [AUDIT-FAIL] user_mm.c: aarch64_user_mm_destroy "
                       "does not call aarch64_user_mm_runtime_check\n");
                fails++;
            }
        }
    }
    free(src);
    return fails;
}

static void case_source_scan_gate_check_first(void)
{
    TEST_SUITE("case 5: source-scan — every public aarch64_pt_*/arch_vmm_* "
               "entry calls vmm_gate_check() first");

    char pt_path[512], vb_path[512], um_path[512];
    snprintf(pt_path, sizeof(pt_path), "%s/kernel/arch/aarch64/memory/page_table.c",
             OS01_KERNEL_SRC);
    snprintf(vb_path, sizeof(vb_path), "%s/kernel/arch/aarch64/memory/vmm_backend.c",
             OS01_KERNEL_SRC);
    snprintf(um_path, sizeof(um_path), "%s/kernel/arch/aarch64/memory/user_mm.c",
             OS01_KERNEL_SRC);

    g_gate_audit_fails = 0;
    g_gate_audit_fails += audit_gate_check_first(
        pt_path, k_page_table_entries,
        sizeof(k_page_table_entries) / sizeof(k_page_table_entries[0]),
        "page_table.c");
    g_gate_audit_fails += audit_gate_check_first(
        vb_path, k_vmm_backend_entries,
        sizeof(k_vmm_backend_entries) / sizeof(k_vmm_backend_entries[0]),
        "vmm_backend.c");
    g_gate_audit_fails += audit_destroy_runtime_gate(um_path);

    assert_eq(0, g_gate_audit_fails);
}


/* ==== Folded from test_foundational_primitives.c ==== */
static void suite_root_registry(void)
{
    TEST_SUITE("aarch64_pt_root_publish registry");

    /* 空 root：返回 false，不进注册表 */
    assert_false(aarch64_pt_root_publish(0));
    assert_false(aarch64_pt_root_is_published(&(uint64_t){0}));

    /* 首次发布 + 幂等重发布 */
    assert_true(aarch64_pt_root_publish(0x1000));
    assert_true(aarch64_pt_root_publish(0x1000));      /* 幂等 */
    assert_true(aarch64_pt_root_is_published(&(uint64_t){0x1000}));
    assert_false(aarch64_pt_root_is_published(&(uint64_t){0x2000}));

    /* 灌满注册表（P3 §3.3.2：注册表以 AARCH64_PT_EARLY_ROOTS 静态槽起步，
     * 0x1000 已占 1 槽；扩容由 aarch64_pt_registry_init 负责，
     * test_vmm_gate_migration.c 覆盖该路径） */
    for (unsigned i = 1; i < AARCH64_PT_EARLY_ROOTS; i++) {
        uint64_t pa = 0x5000 + (uint64_t)i * 0x1000;
        assert_true(aarch64_pt_root_publish(pa));
    }

    /* 超限一个不同 root → violation */
    assert_true(EXPECT_VIOLATION(aarch64_pt_root_publish(0x21000)));
}

static void suite_ipi_ready(void)
{
    TEST_SUITE("ipi_ready_publish_and_count");

    /* BSP(0) 与 AP(1) 用同一函数 */
    ipi_ready_publish_and_count(0);
    assert_true(percpu_data[0].ipi_ready == 1);
    ipi_ready_publish_and_count(1);
    assert_true(percpu_data[1].ipi_ready == 1);

    /* 重复发布 → violation（单次发布语义） */
    assert_true(EXPECT_VIOLATION(ipi_ready_publish_and_count(0)));
    assert_true(percpu_data[0].ipi_ready == 1);
}

static void suite_smp_starting_and_gate(void)
{
    TEST_SUITE("smp_starting_enter + vmm_gate_check");

    /* smp_starting==0：gate 直接放行（pre-SMP 例外） */
    vmm_gate_check();

    smp_starting_enter();
    /* 第二次 → violation，状态不回退 */
    assert_true(EXPECT_VIOLATION(smp_starting_enter()));

    /* smp_starting==1 后：count(2) < cpu_count(8) → violation */
    assert_true(EXPECT_VIOLATION(vmm_gate_check()));

    /* count(2) == cpu_count(2) → 放行 */
    mock_cpu_count_val = 2;
    vmm_gate_check();

    /* count(2) < cpu_count(3) → violation */
    mock_cpu_count_val = 3;
    assert_true(EXPECT_VIOLATION(vmm_gate_check()));
}


/* Isolate each stateful vmm_gate sequence in a forked child so process-global
 * one-way latches (smp_starting, ipi_ready_count, root registry) never leak
 * across shuffled HOST_CASE orderings. */
extern int fork(void);
extern int waitpid(int pid, int *status, int options);
extern void _exit(int status);

static void run_isolated_vmm_sequence(void (*fn)(void))
{
    fflush(NULL);
    int pid = fork();
    assert_true(pid >= 0);
    if (pid == 0) {
        __test_stats.failed = 0;
        fn();
        _exit(__test_stats.failed > 0 ? 1 : 0);
    }
    int status = 0;
    int wp = waitpid(pid, &status, 0);
    assert_eq(wp, pid);
    assert_true(((status & 0x7f) == 0));
    assert_eq(0, ((status >> 8) & 0xff));
}

static void seq_foundational_primitives(void)
{
    mock_cpu_count_val = 8;
    mock_boot_creation_open = false;
    suite_root_registry();
    suite_ipi_ready();
    suite_smp_starting_and_gate();
}

static void seq_smp_starting_gate(void)
{
    case_pre_smp_exception();
    case_post_smp_count_mismatch_then_match();
    case_smp_starting_enter_twice_referenced();
}

static void test_foundational_primitives_isolated(void)
{
    run_isolated_vmm_sequence(seq_foundational_primitives);
}

static void test_smp_starting_gate_isolated(void)
{
    run_isolated_vmm_sequence(seq_smp_starting_gate);
}

/* ── Folded from test_vmm_gate_migration.c ── */
/* ── Case 1 + 2: early M1 root, growth migration, no root loss ──── */

static void case_registry_early_slot_and_growth(void)
{
    TEST_SUITE("case 1: M1 root published before num_cpus lands in the early table");

    assert_eq((uint32_t)AARCH64_PT_EARLY_ROOTS,
              aarch64_pt_registry_capacity());

    /* arch_boot_direct_map_init() shape: the M1 kernel root enters the
     * registry long before DTB parsing. */
    const uint64_t m1_root = 0x1000;
    assert_true(aarch64_pt_root_publish(m1_root));
    assert_true(aarch64_pt_root_is_published(&m1_root));

    TEST_SUITE("case 2: fill the early table -> overflow is a violation");
    for (uint32_t i = 1; i < AARCH64_PT_EARLY_ROOTS; i++) {
        uint64_t pa = 0x5000 + (uint64_t)i * 0x1000;
        assert_true(aarch64_pt_root_publish(pa));
    }
    assert_eq((unsigned)AARCH64_PT_EARLY_ROOTS,
              aarch64_pt_published_root_count());
    assert_true(EXPECT_VIOLATION(aarch64_pt_root_publish(0x21000)));

    TEST_SUITE("case 3: aarch64_pt_registry_init(65) -> 138 slots, M1 root survives");

    /* ncpus == 0 fails closed. */
    assert_eq(-EINVAL, aarch64_pt_registry_init(0));

    /* Grow for the approved 65-CPU topology: exactly 2 * 65 + 8.
     * The previous table was the static early_published_roots array,
     * so kfree must NOT be called on the first growth. */
    assert_eq(0, aarch64_pt_registry_init(MIG_TOPOLOGY_CPUS));
    assert_eq(2u * MIG_TOPOLOGY_CPUS + 8u, aarch64_pt_registry_capacity());
    assert_eq(0u, g_kfree_calls);

    /* The M1 root (and every early root) is still findable after the
     * table swap — the §3.3.2 migration contract. */
    assert_true(aarch64_pt_root_is_published(&m1_root));
    assert_eq((unsigned)AARCH64_PT_EARLY_ROOTS,
              aarch64_pt_published_root_count());
    for (uint32_t i = 1; i < AARCH64_PT_EARLY_ROOTS; i++) {
        uint64_t pa = 0x5000 + (uint64_t)i * 0x1000;
        assert_true(aarch64_pt_root_is_published(&pa));
    }

    /* The grown registry accepts roots the early table could not. */
    uint64_t late_root = 0x100000;
    assert_true(aarch64_pt_root_publish(late_root));
    assert_true(aarch64_pt_root_is_published(&late_root));

    /* Re-init with the same count reuses the table (idempotent). */
    assert_eq(0, aarch64_pt_registry_init(MIG_TOPOLOGY_CPUS));
    assert_eq(2u * MIG_TOPOLOGY_CPUS + 8u, aarch64_pt_registry_capacity());
    assert_true(aarch64_pt_root_is_published(&m1_root));

    /* Fill to the exact 138-slot capacity, then overflow again. */
    for (uint32_t i = 0;
         aarch64_pt_published_root_count() < 2u * MIG_TOPOLOGY_CPUS + 8u;
         i++) {
        uint64_t pa = 0x200000 + (uint64_t)i * 0x1000;
        if (!aarch64_pt_root_is_published(&pa))
            assert_true(aarch64_pt_root_publish(pa));
    }
    assert_eq(2u * MIG_TOPOLOGY_CPUS + 8u, aarch64_pt_published_root_count());
    assert_true(EXPECT_VIOLATION(aarch64_pt_root_publish(0x900000)));

    TEST_SUITE("case 4: a second growth request migrates again, no root loss");
    assert_eq(0, aarch64_pt_registry_init(MIG_TABLE_SLOTS));
    assert_eq(2u * MIG_TABLE_SLOTS + 8u, aarch64_pt_registry_capacity());
    assert_eq(1u, g_kfree_calls);
    assert_true(aarch64_pt_root_is_published(&m1_root));
    assert_true(aarch64_pt_root_is_published(&late_root));
    assert_eq(2u * MIG_TOPOLOGY_CPUS + 8u, aarch64_pt_published_root_count());
}

/* ── Case 5: 65-CPU fixture, CPU 64 runtime consumers ───────────── */

static void case_cpu64_runtime_consumers(void)
{
    TEST_SUITE("case 5: CPU 64 ipi_ready publication / user-mm gate / pick");

    /* Bring-up latch (one-way, process-global in vmm_gate.c). */
    smp_starting_enter();

    /* Every discovered CPU — CPU 64 included — publishes through the
     * single one-shot site; the pre-P3 fixed-capacity guard rejected
     * CPU 64 here. */
    for (uint32_t c = 0; c < MIG_TOPOLOGY_CPUS; c++)
        ipi_ready_publish_and_count(c);
    assert_eq(1u, mock_percpu_data[MIG_TOPOLOGY_CPUS - 1].ipi_ready);

    /* count == dtb_cpu_count: the M3 gate opens. */
    vmm_gate_check();

    /* User-mm runtime gate admits a CPU-64 caller once it is fully
     * ready; the BSP (scheduler_ok not yet published, no boot-creation
     * window) is still -EAGAIN. */
    for (uint32_t c = 0; c < MIG_TOPOLOGY_CPUS; c++)
        mock_percpu_data[c].online = 1;
    mock_percpu_data[MIG_TOPOLOGY_CPUS - 1].scheduler_ok = 1;

    g_test_cpu_id = MIG_TOPOLOGY_CPUS - 1;
    assert_eq(0, aarch64_user_mm_runtime_check());
    g_test_cpu_id = 0;
    assert_eq(-EAGAIN, aarch64_user_mm_runtime_check());

    /* pick_cpu: with CPU 64 the ONLY scheduler-ready CPU, the snapshot
     * contains exactly bit 64 and the round-robin picks 64. */
    cpumask_t picked_mask = {0};
    int picked = aarch64_user_pick_cpu(&picked_mask);
    assert_eq((int)(MIG_TOPOLOGY_CPUS - 1), picked);
    assert_true(cpumask_test(MIG_TOPOLOGY_CPUS - 1, &picked_mask));
    assert_true(cpumask_next(MIG_TOPOLOGY_CPUS - 1, &picked_mask) >=
                MIG_TOPOLOGY_CPUS);

    /* With every CPU ready the snapshot spans the whole topology —
     * bit 64 included (the high word of the dynamic mask). */
    for (uint32_t c = 0; c < MIG_TOPOLOGY_CPUS; c++)
        mock_percpu_data[c].scheduler_ok = 1;
    picked = aarch64_user_pick_cpu(&picked_mask);
    assert_true(picked >= 0 && (uint32_t)picked < MIG_TOPOLOGY_CPUS);
    assert_true(cpumask_test(0, &picked_mask));
    assert_true(cpumask_test(MIG_TOPOLOGY_CPUS - 1, &picked_mask));

    /* ...and the BSP is admitted too (the "x86 normal user creation"
     * contract shared by both architectures' spawn paths). */
    assert_eq(0, aarch64_user_mm_runtime_check());

    /* The runtime gate stays topology-bound: a caller beyond the
     * discovered set is -EOPNOTSUPP, not a crash. */
    g_test_cpu_id = MIG_TOPOLOGY_CPUS;   /* == 65: out of topology */
    assert_eq(-EOPNOTSUPP, aarch64_user_mm_runtime_check());
    g_test_cpu_id = 0;

    /* Bumping cpu_count past the allocated table capacity fails
     * closed instead of indexing off the end. */
    mock_cpu_count_val = MIG_TABLE_SLOTS + 1u;
    assert_eq(-EOPNOTSUPP, aarch64_user_mm_runtime_check());
    cpumask_t over_mask = {0};
    assert_eq(-EOPNOTSUPP, aarch64_user_pick_cpu(&over_mask));
    mock_cpu_count_val = MIG_TOPOLOGY_CPUS;

    /* Defensive: the gate is still open at the real topology. */
    vmm_gate_check();
}


static void seq_vmm_gate_migration(void)
{
    memset(mock_percpu_data, 0, sizeof(mock_percpu_data));
    mock_percpu_capacity_val = MIG_TABLE_SLOTS;
    mock_cpu_count_val = MIG_TOPOLOGY_CPUS;
    num_cpus = MIG_TOPOLOGY_CPUS;
    g_test_cpu_id = 0;
    g_kfree_calls = 0;
    mock_boot_creation_open = false;
    case_registry_early_slot_and_growth();
    case_cpu64_runtime_consumers();
}

static void test_vmm_gate_migration_isolated(void)
{
    run_isolated_vmm_sequence(seq_vmm_gate_migration);
}

HOST_CASE(HOSTTEST_SUITE_ID, test_foundational_primitives_isolated, NULL, test_foundational_primitives_isolated, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_smp_starting_gate_isolated, NULL, test_smp_starting_gate_isolated, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_vmm_gate_migration_isolated, NULL, test_vmm_gate_migration_isolated, NULL);
static void seq_vmm_gate_hetero_pick(void)
{
    memset(mock_percpu_data, 0, sizeof(mock_percpu_data));
    const uint32_t ncpus = 12u;
    mock_percpu_capacity_val = MIG_TABLE_SLOTS;
    mock_cpu_count_val = ncpus;
    num_cpus = ncpus;
    g_test_cpu_id = 0;
    mock_boot_creation_open = false;

    smp_starting_enter();
    for (uint32_t c = 0u; c < ncpus; c++) {
        mock_percpu_data[c].online = 1u;
        mock_percpu_data[c].scheduler_ok = 1u;
        mock_percpu_data[c].nr_running = 0u;
        mock_percpu_data[c].cpu_capacity = (c < 8u) ? 1024u : 386u;
        ipi_ready_publish_and_count(c);
    }

    /* First 8 spawns must land on idle big cores in RR order (cursor starts at 1: 1..7, 0). */
    for (uint32_t k = 0u; k < 8u; k++) {
        cpumask_t m = {0};
        int c = aarch64_user_pick_cpu(&m);
        assert_eq((int)((k + 1u) % 8u), c);
        mock_percpu_data[c].nr_running++;
        cpumask_free(&m);
    }

    /* Next 4 spawns spill onto idle little cores 8..11. */
    for (uint32_t k = 8u; k < 12u; k++) {
        cpumask_t m = {0};
        int c = aarch64_user_pick_cpu(&m);
        assert_eq((int)k, c);
        mock_percpu_data[c].nr_running++;
        cpumask_free(&m);
    }

    /* 13th spawn (all 12 cores nr=1): big projected 2/1024 < little 2/386 -> big core. */
    cpumask_t m = {0};
    int c13 = aarch64_user_pick_cpu(&m);
    assert_true(c13 >= 0 && c13 < 8);
    cpumask_free(&m);
}

static void test_vmm_gate_hetero_pick_isolated(void)
{
    run_isolated_vmm_sequence(seq_vmm_gate_hetero_pick);
}

HOST_CASE(HOSTTEST_SUITE_ID, test_vmm_gate_hetero_pick_isolated, NULL, test_vmm_gate_hetero_pick_isolated, NULL);
/* ── Pool-backed O(1) page_meta CAS tests (M3 Task 12) ──────────── */

#define POOL_META_SLOTS 8
static bool g_pool_meta_enabled = false;
static uint64_t g_pool_meta_pa[POOL_META_SLOTS];
static uint32_t g_pool_meta_word[POOL_META_SLOTS];

uint32_t *pmm_4k_meta_ptr(uint64_t phys)
{
    if (!g_pool_meta_enabled)
        return NULL;
    for (int i = 0; i < POOL_META_SLOTS; i++) {
        if (g_pool_meta_pa[i] != 0 && g_pool_meta_pa[i] == phys)
            return &g_pool_meta_word[i];
    }
    return NULL;
}

static void seq_vmm_gate_pool_meta(void)
{
    TEST_SUITE("O(1) pool-backed page_meta CAS state machine");
    memset(g_pool_meta_pa, 0, sizeof(g_pool_meta_pa));
    memset(g_pool_meta_word, 0, sizeof(g_pool_meta_word));
    g_pool_meta_enabled = true;

    uint64_t r1 = 0x40201000ULL;
    uint64_t r2 = 0x40202000ULL;
    uint64_t fallback = 0x80001000ULL; /* not in pool_meta -> static fallback */
    g_pool_meta_pa[0] = r1;
    g_pool_meta_pa[1] = r2;

    assert_eq(0u, aarch64_pt_published_root_count());
    assert_false(aarch64_pt_root_is_owned(r1));
    assert_false(aarch64_pt_root_is_published(&r1));

    /* Ownership mark + query */
    assert_true(aarch64_pt_root_mark_owned(r1));
    assert_true(aarch64_pt_root_is_owned(r1));
    assert_false(aarch64_pt_root_is_published(&r1));
    assert_eq(A64_ROOT_OWNED, g_pool_meta_word[0]);

    /* Idempotent publish increments count once and preserves OWNED */
    assert_true(aarch64_pt_root_publish(r1));
    assert_true(aarch64_pt_root_publish(r1));
    assert_true(aarch64_pt_root_is_published(&r1));
    assert_true(aarch64_pt_root_is_owned(r1));
    assert_eq(1u, aarch64_pt_published_root_count());

    /* Acquire bumps refcount; release decrements until 0 */
    assert_true(aarch64_pt_root_acquire(r1)); /* refs: 1 -> 2 */
    assert_eq(A64_ROOT_OWNED | 2u, g_pool_meta_word[0]);
    assert_eq(1u, aarch64_pt_published_root_count());

    /* Busy destroy must fail with -EBUSY while refs > 0 */
    assert_eq(-EBUSY, aarch64_pt_root_try_begin_destroy(r1));
    assert_true(aarch64_pt_root_is_owned(r1));

    aarch64_pt_root_release(r1); /* refs: 2 -> 1 */
    assert_true(aarch64_pt_root_is_published(&r1));
    assert_eq(1u, aarch64_pt_published_root_count());
    aarch64_pt_root_release(r1); /* refs: 1 -> 0 */
    assert_false(aarch64_pt_root_is_published(&r1));
    assert_true(aarch64_pt_root_is_owned(r1));
    assert_eq(0u, aarch64_pt_published_root_count());

    /* Mixed pool + fallback root count */
    assert_true(aarch64_pt_root_acquire(r2));
    assert_true(aarch64_pt_root_publish(fallback));
    assert_eq(2u, aarch64_pt_published_root_count());
    aarch64_pt_root_unpublish_local(r2);
    assert_false(aarch64_pt_root_is_published(&r2));
    assert_eq(1u, aarch64_pt_published_root_count());
    aarch64_pt_root_unpublish_local(fallback);
    assert_eq(0u, aarch64_pt_published_root_count());

    /* Unowned destroy -> -EINVAL */
    assert_eq(-EINVAL, aarch64_pt_root_try_begin_destroy(r2));

    /* Idle owned destroy -> 0, clears OWNED; abort restores OWNED */
    assert_eq(0, aarch64_pt_root_try_begin_destroy(r1));
    assert_false(aarch64_pt_root_is_owned(r1));
    assert_eq(-EINVAL, aarch64_pt_root_try_begin_destroy(r1));
    aarch64_pt_root_abort_destroy(r1);
    assert_true(aarch64_pt_root_is_owned(r1));
    assert_eq(0, aarch64_pt_root_try_begin_destroy(r1));
    assert_false(aarch64_pt_root_is_owned(r1));

    g_pool_meta_enabled = false;
}

static void test_vmm_gate_pool_meta_isolated(void)
{
    run_isolated_vmm_sequence(seq_vmm_gate_pool_meta);
}

HOST_CASE(HOSTTEST_SUITE_ID, test_vmm_gate_pool_meta_isolated, NULL, test_vmm_gate_pool_meta_isolated, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, case_source_scan_gate_check_first, NULL, case_source_scan_gate_check_first, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
