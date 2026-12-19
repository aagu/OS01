/* @os01-test
 * id: test_aarch64_pt_software_bits
 * layer: host
 * subsystem: memory
 * timing: strict
 * tier: nightly
 * scenarios: []
 */
/*
 * hosttests/cases/test_aarch64_pt_software_bits.c — aarch64 M3.3 Task 16
 * Step 1 RED test: software-bit round-trip + PROT_NONE stash + block
 * encoding contract (spec §4.2 / §4.4.3 / §5.1).
 *
 * Six cases per the brief:
 *   1. map + sw=PROTNONE → query returns -EPROT_NONE 且 phys_out 有效
 *   2. unmap 带 PROTNONE → 返回 phys 且不释放（ownership 契约 §4.4.4）
 *   3. update 切到 VALID → query 正常
 *   4. update 切回 PROTNONE（保留 PA） → query -EPROT_NONE
 *   5. 拒绝组合 sw=PROTNONE|COW → -EINVAL
 *   6. encode_block_desc 输出 bit1=0、bit55/56 正确
 *
 * The brief allows tests that "compile the primitive logic into a
 * testable form" — page_table.c has inline aarch64 asm (tlbi / dsb) that
 * prevents host cross-compilation.  The two asm ops in page_table.c are
 * guarded with #ifdef __aarch64__ (their #else branch is a no-op for the
 * host); arch_get_page_table() in <arch/mmu.h> is already #elif-guarded
 * for __aarch64__ vs __x86_64__.  We link the REAL page_table.c against
 * mocks for aarch64_read_ttbr1() / alloc_4k_page() / free_4k_page() and
 * drive the production primitives directly.  is_active_root() returns
 * false on host (mock TTBR1 != test root, real CR3 != test root) so the
 * guarded TLBI path is never reached.
 *
 * Heap-backed mock pool: 16 host-aligned 4 KiB slots live in a static
 * array; alloc_4k_page returns monotonic PAs (0x1000, 0x2000, ...),
 * direct-mapped via the host's mmap of the kernel half window so the
 * production code's pa + ARCH_PAGE_OFFSET trick resolves cleanly.
 */
#include "test_framework.h"

#include <errno.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <sys/mman.h>

#include <arch/mmu.h>
#include <arch/aarch64/page_table.h>
#include <arch/aarch64/vmm_backend.h>

/* ── Mock PMM pool (host heap-backed, mmap'd into the kernel window) ──
 * page_table.c treats PA + ARCH_PAGE_OFFSET as a valid VA.  Map a
 * scratch region at ARCH_PAGE_OFFSET and slot the 16 mock 4 KiB
 * "physical" frames at fixed offsets inside it.  Each pool slot also
 * serves as the direct-mapped PTE table page that the production
 * walk_to_l3 / walk_to_l2 write into. */
#define MOCK_PA_BASE       0x10000ULL       /* first "physical" PA */
#define MOCK_PA_STRIDE     0x1000ULL        /* 4 KiB */
#define MOCK_POOL_SIZE     16
static uint64_t g_pool_pa[MOCK_POOL_SIZE];
static uint64_t g_next_alloc_idx;
static int      g_free_calls;

/* Forward declaration — mock_pool_reset (above) and individual tests
 * both call reset_branch_counters. */
static void reset_branch_counters(void);

static void mock_pool_reset(void)
{
    g_next_alloc_idx = 0;
    g_free_calls = 0;
    reset_branch_counters();
    for (int i = 0; i < MOCK_POOL_SIZE; i++) g_pool_pa[i] = 0;
}

/* ── Mocks for the symbols page_table.c references ────────────────── */
uint64_t aarch64_read_ttbr1(void) { return 0; }    /* not active */

/* page_table.c calls vmm_gate_check() on every public entry.  The
 * production vmm_gate.c is not linked in this test (would pull in
 * percpu_data[] / dtb_cpu_count() mocks), so we stub it directly.
 * The stub is a no-op — pre-SMP gate is implicitly satisfied on
 * the single-host-thread of the test runner. */
void vmm_gate_check(void) { (void)0; }
/* page_table.c calls aarch64_pt_root_is_published() inside the new
 * split_block_2m path (Task 21).  These tests do NOT link the REAL
 * vmm_gate.c (it would pull in percpu_data[] / dtb_cpu_count() mocks
 * they do not need), so we stub it directly.  Returning false means
 * split always proceeds to the unpublished-root branch — same
 * behaviour the production code has on a freshly-allocated scratch
 * root. */
bool aarch64_pt_root_is_published(const uint64_t *root) { (void)root; return false; }

uint64_t alloc_4k_page(void)
{
    if (g_next_alloc_idx >= MOCK_POOL_SIZE) return 0;
    uint64_t pa = MOCK_PA_BASE + (uint64_t)g_next_alloc_idx * MOCK_PA_STRIDE;
    g_pool_pa[g_next_alloc_idx] = pa;
    g_next_alloc_idx++;
    return pa;
}

void free_4k_page(uint64_t phys)
{
    (void)phys;
    g_free_calls++;
}

/* ── Test VA bookkeeping ────────────────────────────────────────────
 * Each test allocates a fresh root PA from the pool, mmap's a VA
 * window for it, and exercises the primitive.  The root pointer is
 * the high-half direct-map window, which is what production expects. */
#define TEST_VA_BASE 0xffff800000100000ULL  /* far enough from M1 selftest VA */

static uint64_t *fresh_root_va(uint64_t *out_pa)
{
    uint64_t pa = alloc_4k_page();
    if (pa == 0) return NULL;
    uint64_t *va = (uint64_t *)(uintptr_t)(pa + ARCH_PAGE_OFFSET);
    memset(va, 0, MOCK_PA_STRIDE);
    if (out_pa) *out_pa = pa;
    return va;
}

/* ── Branch-instrumentation overrides (weak default no-ops in
 * page_table.c).  Counters let each test start fresh and assert
 * exactly which branch fired for which classification. */
static int g_atomic_count;
static int g_bbm_count;
void aarch64_pt_test_note_atomic_replace(void) { g_atomic_count++; }
void aarch64_pt_test_note_bbm_replace(void)   { g_bbm_count++; }

static void reset_branch_counters(void)
{
    g_atomic_count = 0;
    g_bbm_count = 0;
}

/* ── Tests ────────────────────────────────────────────────────────── */

TEST_FUNC(test_map_protnone_query_returns_e_prot_none_with_pa)
{
    /* Case 1: map with software_bits=PROTNONE → query returns
     * -EPROT_NONE with valid phys_out.  The descriptor must have
     * VALID cleared but the PROTNONE software bit set. */
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_va(&root_pa);
    assert_not_null(root);

    uint64_t data_pa = 0x5000ULL;       /* arbitrary but page-aligned */
    int rc = aarch64_pt_map_4k_ext(root, TEST_VA_BASE, data_pa,
                                   AARCH64_PT_KERNEL_RW,
                                   AARCH64_PT_SOFTWARE_PROTNONE);
    assert_eq(0, rc);

    uint64_t got_pa = 0;
    uint32_t got_perm = 0;
    uint64_t got_sw = 0;
    rc = aarch64_pt_query_4k_ext(root, TEST_VA_BASE, &got_pa, &got_perm, &got_sw);
    assert_eq(AARCH64_PT_EPROT_NONE, rc);
    assert_eq(data_pa, got_pa);
    /* sw bit MUST be present in the out param so callers can act on it */
    assert_true((got_sw & AARCH64_PT_SOFTWARE_PROTNONE) != 0);
    assert_eq(0, g_free_calls);
}

TEST_FUNC(test_unmap_protnone_returns_pa_does_not_free)
{
    /* Case 2: unmap a PROT_NONE-stashed descriptor returns the PA but
     * does NOT free it (spec §4.4.4: backend never frees data pages). */
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_va(&root_pa);
    assert_not_null(root);

    uint64_t data_pa = 0x6000ULL;
    int rc = aarch64_pt_map_4k_ext(root, TEST_VA_BASE, data_pa,
                                   AARCH64_PT_KERNEL_RW,
                                   AARCH64_PT_SOFTWARE_PROTNONE);
    assert_eq(0, rc);

    uint64_t got_pa = 0;
    uint32_t got_perm = 0;
    uint64_t got_sw = 0;
    rc = aarch64_pt_unmap_4k_ext(root, TEST_VA_BASE, &got_pa, &got_perm, &got_sw);
    assert_eq(AARCH64_PT_EPROT_NONE, rc);
    assert_eq(data_pa, got_pa);
    assert_eq(0, g_free_calls);

    /* After unmap the slot is genuinely empty — a follow-up query
     * returns -ENOENT, not -EPROT_NONE. */
    rc = aarch64_pt_query_4k_ext(root, TEST_VA_BASE, &got_pa, &got_perm, &got_sw);
    assert_eq(-3 /* AARCH64_PT_ENOENT */, rc);
}

TEST_FUNC(test_update_to_valid_recovers_query)
{
    /* Case 3: starting from a PROT_NONE stash, update to a plain
     * VALID KERNEL_RW mapping → query returns 0 with the same PA
     * and no PROTNONE bit. */
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_va(&root_pa);
    assert_not_null(root);

    uint64_t data_pa = 0x7000ULL;
    int rc = aarch64_pt_map_4k_ext(root, TEST_VA_BASE, data_pa,
                                   AARCH64_PT_KERNEL_RO,
                                   AARCH64_PT_SOFTWARE_PROTNONE);
    assert_eq(0, rc);

    uint64_t old_pa = 0;
    uint32_t old_perm_unused = 0;
    uint64_t old_sw = 0;
    rc = aarch64_pt_replace_4k(root, TEST_VA_BASE, data_pa,
                               AARCH64_PT_KERNEL_RW,
                               /* new sw: zero = drop PROTNONE */
                               0,
                               &old_pa, &old_perm_unused, &old_sw);
    assert_eq(0, rc);
    assert_eq(data_pa, old_pa);
    assert_true((old_sw & AARCH64_PT_SOFTWARE_PROTNONE) != 0);

    uint64_t qpa = 0;
    uint32_t qperm = 0;
    uint64_t qsw = 0;
    rc = aarch64_pt_query_4k_ext(root, TEST_VA_BASE, &qpa, &qperm, &qsw);
    assert_eq(0, rc);
    assert_eq(data_pa, qpa);
    assert_eq(AARCH64_PT_KERNEL_RW, qperm);
    assert_eq(0, qsw);
}

TEST_FUNC(test_update_to_protnone_keeps_pa_query_e_prot_none)
{
    /* Case 4: update from VALID to PROTNONE (same PA) → query returns
     * -EPROT_NONE with the SAME phys_out.  Old perm is also reported
     * so callers can reconstruct the prior VMA state. */
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_va(&root_pa);
    assert_not_null(root);

    uint64_t data_pa = 0x8000ULL;
    int rc = aarch64_pt_map_4k_ext(root, TEST_VA_BASE, data_pa,
                                   AARCH64_PT_KERNEL_RW, 0);
    assert_eq(0, rc);

    uint64_t old_pa = 0;
    uint32_t old_perm_unused = 0;
    uint64_t old_sw = 0;
    rc = aarch64_pt_replace_4k(root, TEST_VA_BASE, data_pa,
                               /* perm out param unused; PROTNONE swap keeps the perm
                                * word of the original descriptor — pass KERNEL_RW to
                                * match the prior mapping.  replace_4k derives the
                                * PROTNONE stash directly from new sw bits. */
                               AARCH64_PT_KERNEL_RW,
                               AARCH64_PT_SOFTWARE_PROTNONE,
                               &old_pa, &old_perm_unused, &old_sw);
    assert_eq(0, rc);
    assert_eq(data_pa, old_pa);
    assert_eq(0, old_sw);

    uint64_t qpa = 0;
    uint32_t qperm = 0;
    uint64_t qsw = 0;
    rc = aarch64_pt_query_4k_ext(root, TEST_VA_BASE, &qpa, &qperm, &qsw);
    assert_eq(AARCH64_PT_EPROT_NONE, rc);
    assert_eq(data_pa, qpa);
    assert_true((qsw & AARCH64_PT_SOFTWARE_PROTNONE) != 0);
    assert_eq(0, g_free_calls);
}

TEST_FUNC(test_map_rejects_protnone_and_cow_combination)
{
    /* Case 5: software_bits = PROTNONE | COW is an illegal stash
     * combination — return -EINVAL.  Both bits represent distinct
     * page states; setting both is meaningless. */
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_va(&root_pa);
    assert_not_null(root);

    int rc = aarch64_pt_map_4k_ext(root, TEST_VA_BASE, 0x9000,
                                   AARCH64_PT_KERNEL_RW,
                                   AARCH64_PT_SOFTWARE_PROTNONE |
                                   AARCH64_PT_SOFTWARE_COW);
    assert_eq(AARCH64_PT_EINVAL, rc);

    /* replace_4k should likewise reject */
    uint64_t old_pa = 0;
    uint32_t old_perm_unused = 0;
    uint64_t old_sw = 0;
    rc = aarch64_pt_replace_4k(root, TEST_VA_BASE, 0x9000,
                               AARCH64_PT_KERNEL_RW,
                               AARCH64_PT_SOFTWARE_PROTNONE |
                               AARCH64_PT_SOFTWARE_COW,
                               &old_pa, &old_perm_unused, &old_sw);
    assert_eq(AARCH64_PT_EINVAL, rc);
}

TEST_FUNC(test_encode_block_desc_produces_correct_bit_layout)
{
    /* Case 6: encode_block_desc outputs:
     *   - bit 0 (VALID)  = 1
     *   - bit 1 (TABLE)  = 0  ← block vs page-leaf distinction
     *   - PA bits [39:21] (2 MiB aligned)
     *   - AP[2:1] bits [7:6] mirror encode_perm's policy
     *   - software bits 55 / 56 reflect the sw input */
    uint64_t block_pa = 0x200000ULL;          /* 2 MiB aligned */
    uint64_t desc = aarch64_pt_encode_block_desc(block_pa,
                                                 AARCH64_PT_KERNEL_RW, 0);
    assert_true((desc & AARCH64_PT_DESC_VALID) != 0);
    assert_true((desc & AARCH64_PT_DESC_TABLE) == 0);  /* block */
    /* block OA bits [39:21] */
    assert_eq(block_pa, desc & UINT64_C(0xffffffe00000));
    assert_true((desc & AARCH64_PT_DESC_AF) != 0);
    /* KERNEL_RW without EXEC → PXN | UXN both set */
    assert_true((desc & AARCH64_PT_DESC_PXN) != 0);
    assert_true((desc & AARCH64_PT_DESC_UXN) != 0);
    /* no software bits */
    assert_eq(0, desc & (AARCH64_PT_SOFTWARE_PROTNONE |
                         AARCH64_PT_SOFTWARE_COW));

    /* NOCACHE forces PXN|UXN on aarch64 (spec §4.2 4-rejected-combos
     * accepted: VM_DEVICE = RO+RW × USER+KERNEL, all carry VM_NO_EXEC,
     * so the reject is encoded via the lower-level encode_perm which
     * already forces both XN bits for DEVICE.  Belt-and-braces assert.
     * DEVICE must be combined with a kernel/user access class — bare
     * DEVICE alone is invalid (no AP bits to encode), so pass
     * DEVICE | KERNEL_RW (the natural aarch64 NOCACHE combo). */
    uint64_t desc_dev = aarch64_pt_encode_block_desc(block_pa,
                                                    AARCH64_PT_DEVICE |
                                                    AARCH64_PT_KERNEL_RW,
                                                    0);
    assert_true((desc_dev & AARCH64_PT_DESC_PXN) != 0);
    assert_true((desc_dev & AARCH64_PT_DESC_UXN) != 0);
    /* DEVICE forces SH = non-shareable (bits [9:8] = 0; literal
     * 0x300 is the inner-shareable mask from page_table.c — page
     * table header doesn't expose it). */
    assert_eq(0, desc_dev & UINT64_C(0x300));

    /* software bits round-trip on blocks */
    uint64_t desc_sw = aarch64_pt_encode_block_desc(block_pa,
                                                   AARCH64_PT_KERNEL_RW,
                                                   AARCH64_PT_SOFTWARE_PROTNONE |
                                                   AARCH64_PT_SOFTWARE_COW);
    assert_true((desc_sw & AARCH64_PT_SOFTWARE_PROTNONE) != 0);
    assert_true((desc_sw & AARCH64_PT_SOFTWARE_COW) != 0);
    /* still a block (bit1=0), still valid, PA preserved */
    assert_true((desc_sw & AARCH64_PT_DESC_VALID) != 0);
    assert_true((desc_sw & AARCH64_PT_DESC_TABLE) == 0);
    assert_eq(block_pa, desc_sw & UINT64_C(0xffffffe00000));
}

TEST_FUNC(test_replace_returns_correct_old_perm_for_perm_only_update)
{
    /* Case 7 (review round 1 — Finding A): replace_4k must report the
     * PRIOR decoded perm via `*old_perm_out`, not the NEW perm.  The
     * arch_vmm_update_4k backend derives old_vm_out from this value;
     * a regression here silently breaks VMA-prot save/restore.
     *
     * Review round 2: also pin the branch selection.  Spec §4.4.3
     * row 1 (perm-only) must take the atomic-store fast path; rows
     * 2-4 (memtype / PA / validity) take BBM.  The branch-instrument
     * hooks let us assert WHICH branch fired for which category. */
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_va(&root_pa);
    assert_not_null(root);

    uint64_t data_pa = 0xa000ULL;
    /* Map KERNEL_RW → then downgrade to KERNEL_RO.  Same PA, same
     * memory type, same validity → perm-only fast path.  Round-1
     * bug masked AP[2:1] differences, so this used to route to BBM
     * (and silently break VMA-prot restore downstream).  The new
     * classification lets AP/PXN/UXN bits differ, so this lands
     * in the atomic-store branch. */
    int rc = aarch64_pt_map_4k_ext(root, TEST_VA_BASE, data_pa,
                                   AARCH64_PT_KERNEL_RW, 0);
    assert_eq(0, rc);

    uint64_t old_pa = 0;
    uint32_t old_perm = 0xdeadbeef;
    uint64_t old_sw = 0xdeadbeef;
    rc = aarch64_pt_replace_4k(root, TEST_VA_BASE, data_pa,
                               AARCH64_PT_KERNEL_RO, 0,
                               &old_pa, &old_perm, &old_sw);
    assert_eq(0, rc);
    assert_eq(data_pa, old_pa);
    assert_eq((uint32_t)AARCH64_PT_KERNEL_RW, old_perm);
    assert_eq((uint64_t)0, old_sw);
    /* Round-2 pin: perm-only atomic path taken, no BBM. */
    assert_eq(1, g_atomic_count);
    assert_eq(0, g_bbm_count);

    /* Reverse direction: RO → RW.  AP[2:1] still differs → atomic. */
    reset_branch_counters();
    old_pa = 0;
    old_perm = 0xdeadbeef;
    old_sw = 0xdeadbeef;
    rc = aarch64_pt_replace_4k(root, TEST_VA_BASE, data_pa,
                               AARCH64_PT_KERNEL_RW, 0,
                               &old_pa, &old_perm, &old_sw);
    assert_eq(0, rc);
    assert_eq((uint32_t)AARCH64_PT_KERNEL_RO, old_perm);
    assert_eq(1, g_atomic_count);
    assert_eq(0, g_bbm_count);

    /* After both updates the slot is queryable as the latest state. */
    uint64_t qpa = 0;
    uint32_t qperm = 0;
    uint64_t qsw = 0;
    rc = aarch64_pt_query_4k_ext(root, TEST_VA_BASE, &qpa, &qperm, &qsw);
    assert_eq(0, rc);
    assert_eq(data_pa, qpa);
    assert_eq((uint32_t)AARCH64_PT_KERNEL_RW, qperm);
    assert_eq((uint64_t)0, qsw);
}

TEST_FUNC(test_replace_classifies_pa_change_and_protnone_flip_as_bbm)
{
    /* Case 8 (review round 2): rows 2-4 (memtype / PA / validity-flip)
     * of spec §4.4.3 must take the PTE-level BBM branch, NOT the
     * atomic-store fast path.  Pin each category separately, each on
     * a fresh root so the prior slot state is unambiguous. */
    uint64_t data_pa = 0xb000ULL;
    uint64_t old_pa = 0; uint32_t old_perm_unused = 0; uint64_t old_sw_unused = 0;

    /* (a) PA change → row 3 → BBM.  Start from a KERNEL_RW map at
     * data_pa; flip the PA.  same_pa = false → BBM. */
    {
        mock_pool_reset();
        uint64_t root_pa; uint64_t *root = fresh_root_va(&root_pa);
        assert_not_null(root);
        int rc = aarch64_pt_map_4k_ext(root, TEST_VA_BASE, data_pa,
                                       AARCH64_PT_KERNEL_RW, 0);
        assert_eq(0, rc);
        reset_branch_counters();
        rc = aarch64_pt_replace_4k(root, TEST_VA_BASE,
                                   data_pa + 0x1000,        /* new PA */
                                   AARCH64_PT_KERNEL_RW, 0,
                                   &old_pa, &old_perm_unused, &old_sw_unused);
        assert_eq(0, rc);
        assert_eq(0, g_atomic_count);
        assert_eq(1, g_bbm_count);
    }

    /* (b) PROTNONE-stash flip from VALID → row 4 → BBM.  same_valid
     * transitions from true to false. */
    {
        mock_pool_reset();
        uint64_t root_pa; uint64_t *root = fresh_root_va(&root_pa);
        assert_not_null(root);
        int rc = aarch64_pt_map_4k_ext(root, TEST_VA_BASE, data_pa,
                                       AARCH64_PT_KERNEL_RW, 0);
        assert_eq(0, rc);
        reset_branch_counters();
        rc = aarch64_pt_replace_4k(root, TEST_VA_BASE, data_pa,
                                   AARCH64_PT_KERNEL_RW,
                                   AARCH64_PT_SOFTWARE_PROTNONE,
                                   &old_pa, &old_perm_unused, &old_sw_unused);
        assert_eq(0, rc);
        assert_eq(0, g_atomic_count);
        assert_eq(1, g_bbm_count);
    }

    /* (c) PROTNONE recovery → row 4 → BBM.  Start from a PROTNONE
     * stash; replace back to VALID.  same_valid flips the other way. */
    {
        mock_pool_reset();
        uint64_t root_pa; uint64_t *root = fresh_root_va(&root_pa);
        assert_not_null(root);
        int rc = aarch64_pt_map_4k_ext(root, TEST_VA_BASE, data_pa,
                                       AARCH64_PT_KERNEL_RW,
                                       AARCH64_PT_SOFTWARE_PROTNONE);
        assert_eq(0, rc);
        reset_branch_counters();
        rc = aarch64_pt_replace_4k(root, TEST_VA_BASE, data_pa,
                                   AARCH64_PT_KERNEL_RW, 0,
                                   &old_pa, &old_perm_unused, &old_sw_unused);
        assert_eq(0, rc);
        assert_eq(0, g_atomic_count);
        assert_eq(1, g_bbm_count);
    }
}

#ifndef AARCH64_PT_DESC_NG
#define AARCH64_PT_DESC_NG UINT64_C(0x800)
#endif

static uint64_t read_l3_desc(const uint64_t *root, uint64_t va)
{
    uint64_t l0 = root[(va >> 39) & 0x1ffULL];
    assert_true((l0 & (AARCH64_PT_DESC_VALID | AARCH64_PT_DESC_TABLE)) ==
                (AARCH64_PT_DESC_VALID | AARCH64_PT_DESC_TABLE));
    const uint64_t *l1_tbl =
        (const uint64_t *)(uintptr_t)((l0 & UINT64_C(0xffffffffff000)) +
                                       ARCH_PAGE_OFFSET);
    uint64_t l1 = l1_tbl[(va >> 30) & 0x1ffULL];
    assert_true((l1 & (AARCH64_PT_DESC_VALID | AARCH64_PT_DESC_TABLE)) ==
                (AARCH64_PT_DESC_VALID | AARCH64_PT_DESC_TABLE));
    const uint64_t *l2_tbl =
        (const uint64_t *)(uintptr_t)((l1 & UINT64_C(0xffffffffff000)) +
                                       ARCH_PAGE_OFFSET);
    uint64_t l2 = l2_tbl[(va >> 21) & 0x1ffULL];
    assert_true((l2 & (AARCH64_PT_DESC_VALID | AARCH64_PT_DESC_TABLE)) ==
                (AARCH64_PT_DESC_VALID | AARCH64_PT_DESC_TABLE));
    const uint64_t *l3_tbl =
        (const uint64_t *)(uintptr_t)((l2 & UINT64_C(0xffffffffff000)) +
                                       ARCH_PAGE_OFFSET);
    return l3_tbl[(va >> 12) & 0x1ffULL];
}

TEST_FUNC(test_user_leaf_sets_ng_and_kernel_leaf_stays_global)
{
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_va(&root_pa);
    assert_not_null(root);

    uint64_t va_kern = TEST_VA_BASE;
    uint64_t va_user_norm = TEST_VA_BASE + 0x1000ULL;
    uint64_t va_user_dev  = TEST_VA_BASE + 0x2000ULL;
    uint64_t va_user_cow  = TEST_VA_BASE + 0x3000ULL;

    /* Kernel leaf keeps nG == 0 (global). */
    assert_eq(0, aarch64_pt_map_4k_ext(root, va_kern, 0x10000ULL,
                                       AARCH64_PT_KERNEL_RW, 0));
    uint64_t kdesc = read_l3_desc(root, va_kern);
    assert_eq(0ULL, kdesc & AARCH64_PT_DESC_NG);

    /* User normal leaf sets nG (bit 11). */
    assert_eq(0, aarch64_pt_map_4k_ext(root, va_user_norm, 0x11000ULL,
                                       AARCH64_PT_USER_RW, 0));
    uint64_t udesc = read_l3_desc(root, va_user_norm);
    assert_true((udesc & AARCH64_PT_DESC_NG) != 0);

    /* User device leaf sets nG (bit 11). */
    assert_eq(0, aarch64_pt_map_4k_ext(root, va_user_dev, 0x09000000ULL,
                                       AARCH64_PT_USER_RO | AARCH64_PT_DEVICE, 0));
    uint64_t ddesc = read_l3_desc(root, va_user_dev);
    assert_true((ddesc & AARCH64_PT_DESC_NG) != 0);

    /* User PROT_NONE -> restore -> COW leaf keeps nG (bit 11). */
    assert_eq(0, aarch64_pt_map_4k_ext(root, va_user_cow, 0x12000ULL,
                                       AARCH64_PT_USER_RO,
                                       AARCH64_PT_SOFTWARE_PROTNONE));
    assert_eq(0, aarch64_pt_replace_4k(root, va_user_cow, 0x12000ULL,
                                       AARCH64_PT_USER_RO,
                                       AARCH64_PT_SOFTWARE_SHARED |
                                       AARCH64_PT_SOFTWARE_COW,
                                       NULL, NULL, NULL));
    uint64_t cdesc = read_l3_desc(root, va_user_cow);
    assert_true((cdesc & AARCH64_PT_DESC_NG) != 0);
}

/* Stage-3 framebuffer VRAM pre-map primitive: aarch64_pt_ensure_normal_nc_2m()
 * installs a 2 MiB Normal-NC block (AttrIdx 2) and conflicts with any other
 * live descriptor at the same VA — this pins "one PA never carries two live
 * mappings with different attributes" for the bochs BAR0 pre-map.  The
 * descriptor is read back through aarch64_pt_read_l2_desc() and compared
 * against aarch64_pt_encode_block_desc() so OA/attr/AP bits are checked as
 * a whole, not field-by-field. */
TEST_FUNC(test_ensure_normal_nc_2m_block_and_alias_conflict)
{
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_va(&root_pa);
    assert_not_null(root);

    uint64_t va2m = (TEST_VA_BASE & ~UINT64_C(0x1fffff)) + UINT64_C(0x200000);
    uint64_t pa2m = 0x0a000000ULL;

    /* First ensure installs a Normal-NC block descriptor. */
    assert_eq(0, aarch64_pt_ensure_normal_nc_2m(root, va2m, pa2m));

    uint64_t desc = 0;
    assert_eq(0, aarch64_pt_read_l2_desc(root, va2m, &desc));
    assert_true((desc & AARCH64_PT_DESC_VALID) != 0);
    assert_true((desc & AARCH64_PT_DESC_TABLE) == 0);
    assert_eq(aarch64_pt_encode_block_desc(pa2m,
                                           AARCH64_PT_KERNEL_RW | AARCH64_PT_NORMAL_NC,
                                           0),
              desc);

    /* Idempotent re-ensure with the identical descriptor. */
    assert_eq(0, aarch64_pt_ensure_normal_nc_2m(root, va2m, pa2m));

    /* A Device mapping of the same VA is rejected: no Device alias over the
     * Normal-NC block (bochs BAR2 must stay Device while BAR0 stays NC). */
    assert_eq(AARCH64_PT_ECONFLICT,
              aarch64_pt_ensure_device_2m(root, va2m, pa2m));
    assert_eq(AARCH64_PT_ECONFLICT,
              aarch64_pt_ensure_normal_nc_2m(root, va2m, pa2m + PAGE_2M_SIZE));

    /* The rollback query primitive (boot_mmio uses it to undo exactly the
     * blocks a failed pre-map call installed) sees the block with the
     * precise (PA, perm) pair the pre-map writes. */
    uint64_t qpa = 0;
    uint32_t qperm = 0;
    assert_eq(0, aarch64_pt_query_2m_block(root, va2m, &qpa, &qperm));
    assert_eq(pa2m, qpa);
    assert_eq((uint32_t)(AARCH64_PT_KERNEL_RW | AARCH64_PT_NORMAL_NC), qperm);
}

TEST_FUNC(test_normal_nc_encode_decode_and_rejections)
{
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_va(&root_pa);
    assert_not_null(root);

    uint64_t va_nc = TEST_VA_BASE + 0x10000ULL;
    uint64_t pa_nc = 0x08000000ULL;

    /* Valid KERNEL_RW | NORMAL_NC mapping. */
    assert_eq(0, aarch64_pt_map_4k_ext(root, va_nc, pa_nc,
                                       AARCH64_PT_KERNEL_RW | AARCH64_PT_NORMAL_NC, 0));
    uint64_t desc = read_l3_desc(root, va_nc);
    assert_eq(AARCH64_PT_ATTR_NORMAL_NC, desc & (UINT64_C(0x7) << 2));
    assert_true((desc & AARCH64_PT_DESC_PXN) != 0);
    assert_true((desc & AARCH64_PT_DESC_UXN) != 0);

    uint64_t qpa = 0;
    uint32_t qperm = 0;
    uint64_t qsw = 0;
    assert_eq(0, aarch64_pt_query_4k_ext(root, va_nc, &qpa, &qperm, &qsw));
    assert_eq(pa_nc, qpa);
    assert_eq((uint32_t)(AARCH64_PT_KERNEL_RW | AARCH64_PT_NORMAL_NC), qperm);
    assert_eq((uint64_t)0, qsw);

    /* Reject DEVICE | NORMAL_NC and NORMAL_NC | EXEC. */
    assert_eq(AARCH64_PT_EINVAL,
              aarch64_pt_map_4k_ext(root, va_nc + 0x1000ULL, pa_nc,
                                    AARCH64_PT_KERNEL_RW | AARCH64_PT_DEVICE | AARCH64_PT_NORMAL_NC, 0));
    assert_eq(AARCH64_PT_EINVAL,
              aarch64_pt_map_4k_ext(root, va_nc + 0x2000ULL, pa_nc,
                                    AARCH64_PT_KERNEL_RW | AARCH64_PT_NORMAL_NC | AARCH64_PT_EXEC, 0));
    assert_eq(AARCH64_PT_EINVAL,
              aarch64_pt_map_4k_ext(root, va_nc + 0x3000ULL, pa_nc,
                                    AARCH64_PT_USER_RW | AARCH64_PT_NORMAL_NC | AARCH64_PT_EXEC, 0));
}


TEST_FUNC(test_4bit_sw_truth_table_passthrough_and_bbm_classification)
{
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_va(&root_pa);
    assert_not_null(root);

    uint64_t pa = 0x20000ULL;
    uint64_t qpa = 0, qsw = 0;
    uint32_t qperm = 0;

    /* Legal valid + PROTNONE combinations round-trip through map/query/replace/unmap. */
    struct {
        uint64_t va;
        uint32_t perm;
        uint64_t sw;
        int      expect_rc;
    } legal[] = {
        { TEST_VA_BASE + 0x20000ULL, AARCH64_PT_USER_RO, AARCH64_PT_SOFTWARE_SHARED, AARCH64_PT_OK },
        { TEST_VA_BASE + 0x21000ULL, AARCH64_PT_USER_RO | AARCH64_PT_EXEC, AARCH64_PT_SOFTWARE_SHARED, AARCH64_PT_OK },
        { TEST_VA_BASE + 0x22000ULL, AARCH64_PT_USER_RO, AARCH64_PT_SOFTWARE_SHARED | AARCH64_PT_SOFTWARE_COW, AARCH64_PT_OK },
        { TEST_VA_BASE + 0x23000ULL, AARCH64_PT_USER_RO, AARCH64_PT_SOFTWARE_PROTNONE | AARCH64_PT_SOFTWARE_SHARED, AARCH64_PT_EPROT_NONE },
        { TEST_VA_BASE + 0x24000ULL, AARCH64_PT_USER_RO, AARCH64_PT_SOFTWARE_BACKING, AARCH64_PT_OK },
        { TEST_VA_BASE + 0x25000ULL, AARCH64_PT_USER_RW, AARCH64_PT_SOFTWARE_BACKING, AARCH64_PT_OK },
        { TEST_VA_BASE + 0x26000ULL, AARCH64_PT_USER_RO | AARCH64_PT_EXEC, AARCH64_PT_SOFTWARE_BACKING, AARCH64_PT_OK },
        { TEST_VA_BASE + 0x27000ULL, AARCH64_PT_USER_RO, AARCH64_PT_SOFTWARE_PROTNONE | AARCH64_PT_SOFTWARE_BACKING, AARCH64_PT_EPROT_NONE },
    };

    for (size_t i = 0; i < sizeof(legal) / sizeof(legal[0]); ++i) {
        uint64_t cur_pa = pa + i * 0x1000ULL;
        assert_eq(AARCH64_PT_OK,
                  aarch64_pt_map_4k_ext(root, legal[i].va, cur_pa,
                                        legal[i].perm, legal[i].sw));
        assert_eq(legal[i].expect_rc,
                  aarch64_pt_query_4k_ext(root, legal[i].va, &qpa, &qperm, &qsw));
        assert_eq(cur_pa, qpa);
        assert_eq(legal[i].sw, qsw);
        if (legal[i].expect_rc == AARCH64_PT_OK)
            assert_eq(legal[i].perm, qperm);
        else
            assert_eq((uint32_t)0, qperm);

        /* Unmap preserves full sw bits. */
        qpa = 0; qperm = 0; qsw = 0;
        assert_eq(legal[i].expect_rc,
                  aarch64_pt_unmap_4k_ext(root, legal[i].va, &qpa, &qperm, &qsw));
        assert_eq(cur_pa, qpa);
        assert_eq(legal[i].sw, qsw);
    }

    /* Illegal combinations must all return AARCH64_PT_EINVAL. */
    struct {
        uint32_t perm;
        uint64_t sw;
    } illegal[] = {
        { AARCH64_PT_USER_RO, AARCH64_PT_SOFTWARE_COW }, /* bare COW */
        { AARCH64_PT_USER_RO, AARCH64_PT_SOFTWARE_PROTNONE | AARCH64_PT_SOFTWARE_COW },
        { AARCH64_PT_USER_RO, AARCH64_PT_SOFTWARE_PROTNONE | AARCH64_PT_SOFTWARE_SHARED | AARCH64_PT_SOFTWARE_BACKING },
        { AARCH64_PT_USER_RW, AARCH64_PT_SOFTWARE_SHARED | AARCH64_PT_SOFTWARE_COW },
        { AARCH64_PT_USER_RO | AARCH64_PT_EXEC, AARCH64_PT_SOFTWARE_SHARED | AARCH64_PT_SOFTWARE_COW },
        { AARCH64_PT_USER_RW, AARCH64_PT_SOFTWARE_SHARED },
        { AARCH64_PT_USER_RO, AARCH64_PT_SOFTWARE_SHARED | AARCH64_PT_SOFTWARE_BACKING },
        { AARCH64_PT_KERNEL_RO, AARCH64_PT_SOFTWARE_SHARED },
        { AARCH64_PT_KERNEL_RO, AARCH64_PT_SOFTWARE_BACKING },
        { AARCH64_PT_USER_RO | AARCH64_PT_DEVICE, AARCH64_PT_SOFTWARE_SHARED },
        { AARCH64_PT_USER_RO | AARCH64_PT_DEVICE, AARCH64_PT_SOFTWARE_BACKING },
        { AARCH64_PT_USER_RO | AARCH64_PT_NORMAL_NC, AARCH64_PT_SOFTWARE_SHARED },
        { AARCH64_PT_USER_RW | AARCH64_PT_NORMAL_NC, AARCH64_PT_SOFTWARE_BACKING },
        { AARCH64_PT_USER_RW | AARCH64_PT_EXEC, AARCH64_PT_SOFTWARE_BACKING },
        { AARCH64_PT_USER_RO, (1UL << 59) }, /* unknown bit */
    };
    for (size_t i = 0; i < sizeof(illegal) / sizeof(illegal[0]); ++i) {
        assert_eq(AARCH64_PT_EINVAL,
                  aarch64_pt_map_4k_ext(root, TEST_VA_BASE + 0x30000ULL,
                                        pa, illegal[i].perm, illegal[i].sw));
    }

    /* Atomic replace vs BBM classification for software-bit transitions. */
    uint64_t va_rx = TEST_VA_BASE + 0x40000ULL;
    uint64_t va_pn = TEST_VA_BASE + 0x41000ULL;
    assert_eq(AARCH64_PT_OK,
              aarch64_pt_map_4k_ext(root, va_rx, pa,
                                    AARCH64_PT_USER_RO | AARCH64_PT_EXEC, 0));
    assert_eq(AARCH64_PT_OK,
              aarch64_pt_map_4k_ext(root, va_pn, pa + 0x1000ULL,
                                    AARCH64_PT_USER_RO,
                                    AARCH64_PT_SOFTWARE_PROTNONE));

    /* RO/X -> RO/X | SHARED: same PA, attr, valid -> atomic replace (no BBM). */
    reset_branch_counters();
    assert_eq(AARCH64_PT_OK,
              aarch64_pt_replace_4k(root, va_rx, pa,
                                    AARCH64_PT_USER_RO | AARCH64_PT_EXEC,
                                    AARCH64_PT_SOFTWARE_SHARED,
                                    &qpa, &qperm, &qsw));
    assert_eq(1, g_atomic_count);
    assert_eq(0, g_bbm_count);
    assert_eq((uint64_t)0, qsw);

    /* PROTNONE -> PROTNONE | SHARED: same PA, attr(0), valid(0) -> atomic replace. */
    reset_branch_counters();
    assert_eq(AARCH64_PT_OK,
              aarch64_pt_replace_4k(root, va_pn, pa + 0x1000ULL,
                                    AARCH64_PT_USER_RO,
                                    AARCH64_PT_SOFTWARE_PROTNONE |
                                    AARCH64_PT_SOFTWARE_SHARED,
                                    &qpa, &qperm, &qsw));
    assert_eq(1, g_atomic_count);
    assert_eq(0, g_bbm_count);
    assert_eq((uint64_t)AARCH64_PT_SOFTWARE_PROTNONE, qsw);

    /* PROTNONE | SHARED -> RO/X | SHARED: validity flip -> BBM, old_sw preserved. */
    reset_branch_counters();
    assert_eq(AARCH64_PT_OK,
              aarch64_pt_replace_4k(root, va_pn, pa + 0x1000ULL,
                                    AARCH64_PT_USER_RO | AARCH64_PT_EXEC,
                                    AARCH64_PT_SOFTWARE_SHARED,
                                    &qpa, &qperm, &qsw));
    assert_eq(0, g_atomic_count);
    assert_eq(1, g_bbm_count);
    assert_eq((uint64_t)(AARCH64_PT_SOFTWARE_PROTNONE | AARCH64_PT_SOFTWARE_SHARED), qsw);
}


struct walk_rec {
    uint64_t va;
    uint64_t pa;
    uint32_t perm;
    uint64_t sw;
    bool     stashed;
};

struct walk_collect {
    struct walk_rec items[16];
    int             count;
    int             stop_after;
    int             stop_rc;
    uint64_t       *unmap_root;
};

static int walk_collect_cb(uint64_t va, uint64_t pa, uint32_t perm,
                           uint64_t sw, bool stashed, void *ctx)
{
    struct walk_collect *c = (struct walk_collect *)ctx;
    if (c->count < 16) {
        c->items[c->count].va = va;
        c->items[c->count].pa = pa;
        c->items[c->count].perm = perm;
        c->items[c->count].sw = sw;
        c->items[c->count].stashed = stashed;
    }
    c->count++;
    if (c->unmap_root != NULL) {
        int urc = aarch64_pt_unmap_4k_ext(c->unmap_root, va, NULL, NULL, NULL);
        if (urc != AARCH64_PT_OK && urc != AARCH64_PT_EPROT_NONE)
            return urc;
    }
    if (c->stop_after > 0 && c->count >= c->stop_after)
        return c->stop_rc;
    return 0;
}

TEST_FUNC(test_walk_4k_sparse_order_reentrancy_and_stop)
{
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_va(&root_pa);
    assert_not_null(root);

    /* Invalid args */
    struct walk_collect col;
    memset(&col, 0, sizeof(col));
    assert_eq(AARCH64_PT_EINVAL, aarch64_pt_walk_4k(NULL, 0, 0x1000ULL, walk_collect_cb, &col));
    assert_eq(AARCH64_PT_EINVAL, aarch64_pt_walk_4k(root, 0, 0x1000ULL, NULL, &col));
    assert_eq(AARCH64_PT_EINVAL, aarch64_pt_walk_4k(root, 0x100ULL, 0x1000ULL, walk_collect_cb, &col));
    assert_eq(AARCH64_PT_EINVAL, aarch64_pt_walk_4k(root, 0x2000ULL, 0x1000ULL, walk_collect_cb, &col));
    assert_eq(AARCH64_PT_OK, aarch64_pt_walk_4k(root, 0x2000ULL, 0x2000ULL, walk_collect_cb, &col));
    assert_eq(0, col.count);

    /* Empty tree across wide sparse range (prunes empty L0/L1/L2 in O(1)). */
    assert_eq(AARCH64_PT_OK, aarch64_pt_walk_4k(root, 0x1000ULL, 0x0000800000000000ULL,
                                                walk_collect_cb, &col));
    assert_eq(0, col.count);

    /* Sparse leaves across different L2 subtrees + PROT_NONE|SHARED + PROT_NONE|BACKING. */
    uint64_t va0 = 0x00400000ULL;
    uint64_t va1 = 0x00601000ULL; /* different L2 */
    uint64_t va2 = 0x40002000ULL; /* different L1 */
    uint64_t va3 = 0x40003000ULL;
    assert_eq(0, aarch64_pt_map_4k_ext(root, va0, 0x30000ULL,
                                       AARCH64_PT_USER_RO | AARCH64_PT_EXEC,
                                       AARCH64_PT_SOFTWARE_SHARED));
    assert_eq(0, aarch64_pt_map_4k_ext(root, va1, 0x31000ULL,
                                       AARCH64_PT_USER_RO,
                                       AARCH64_PT_SOFTWARE_PROTNONE |
                                       AARCH64_PT_SOFTWARE_SHARED));
    assert_eq(0, aarch64_pt_map_4k_ext(root, va2, 0x32000ULL,
                                       AARCH64_PT_USER_RO,
                                       AARCH64_PT_SOFTWARE_PROTNONE |
                                       AARCH64_PT_SOFTWARE_BACKING));
    assert_eq(0, aarch64_pt_map_4k_ext(root, va3, 0x33000ULL,
                                       AARCH64_PT_USER_RW, 0));

    memset(&col, 0, sizeof(col));
    assert_eq(AARCH64_PT_OK, aarch64_pt_walk_4k(root, 0x1000ULL, 0x80000000ULL,
                                                walk_collect_cb, &col));
    assert_eq(4, col.count);
    assert_eq(va0, col.items[0].va);
    assert_eq((uint64_t)AARCH64_PT_SOFTWARE_SHARED, col.items[0].sw);
    assert_true(!col.items[0].stashed);
    assert_eq(va1, col.items[1].va);
    assert_eq((uint64_t)(AARCH64_PT_SOFTWARE_PROTNONE | AARCH64_PT_SOFTWARE_SHARED), col.items[1].sw);
    assert_true(col.items[1].stashed);
    assert_eq(va2, col.items[2].va);
    assert_eq((uint64_t)(AARCH64_PT_SOFTWARE_PROTNONE | AARCH64_PT_SOFTWARE_BACKING), col.items[2].sw);
    assert_true(col.items[2].stashed);
    assert_eq(va3, col.items[3].va);
    assert_eq((uint64_t)0, col.items[3].sw);
    assert_true(!col.items[3].stashed);

    /* Early stop (> 0) and error abort (< 0). */
    memset(&col, 0, sizeof(col));
    col.stop_after = 2;
    col.stop_rc = 7;
    assert_eq(7, aarch64_pt_walk_4k(root, 0x1000ULL, 0x80000000ULL, walk_collect_cb, &col));
    assert_eq(2, col.count);

    memset(&col, 0, sizeof(col));
    col.stop_after = 1;
    col.stop_rc = -12;
    assert_eq(-12, aarch64_pt_walk_4k(root, 0x1000ULL, 0x80000000ULL, walk_collect_cb, &col));
    assert_eq(1, col.count);

    /* Reentrant unmap inside callback (pt_lock must be released before cb). */
    memset(&col, 0, sizeof(col));
    col.unmap_root = root;
    assert_eq(AARCH64_PT_OK, aarch64_pt_walk_4k(root, 0x1000ULL, 0x80000000ULL,
                                                walk_collect_cb, &col));
    assert_eq(4, col.count);

    /* Tree is now completely empty. */
    memset(&col, 0, sizeof(col));
    assert_eq(AARCH64_PT_OK, aarch64_pt_walk_4k(root, 0x1000ULL, 0x80000000ULL,
                                                walk_collect_cb, &col));
    assert_eq(0, col.count);
}

TEST_LIST_BEGIN
    TEST_ENTRY(test_map_protnone_query_returns_e_prot_none_with_pa),
    TEST_ENTRY(test_unmap_protnone_returns_pa_does_not_free),
    TEST_ENTRY(test_update_to_valid_recovers_query),
    TEST_ENTRY(test_update_to_protnone_keeps_pa_query_e_prot_none),
    TEST_ENTRY(test_map_rejects_protnone_and_cow_combination),
    TEST_ENTRY(test_encode_block_desc_produces_correct_bit_layout),
    TEST_ENTRY(test_replace_returns_correct_old_perm_for_perm_only_update),
    TEST_ENTRY(test_replace_classifies_pa_change_and_protnone_flip_as_bbm),
    TEST_ENTRY(test_user_leaf_sets_ng_and_kernel_leaf_stays_global),
    TEST_ENTRY(test_normal_nc_encode_decode_and_rejections),
    TEST_ENTRY(test_ensure_normal_nc_2m_block_and_alias_conflict),
    TEST_ENTRY(test_4bit_sw_truth_table_passthrough_and_bbm_classification),
    TEST_ENTRY(test_walk_4k_sparse_order_reentrancy_and_stop),
TEST_LIST_END

int main(void)
{
    /* mmap the kernel half window so PA + ARCH_PAGE_OFFSET resolves.
     * The pool lives here too — every "physical" page is just an
     * offset within this region.  ARCH_PAGE_OFFSET for the host
     * test is mocked to a low user-space address (mock/page_table_aarch64_include/
     * arch/mmu.h) so MAP_FIXED succeeds on x86_64 Linux. */
    void *base = mmap((void *)(uintptr_t)ARCH_PAGE_OFFSET,
                      0x100000ULL,                          /* 1 MiB window */
                      PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED,
                      -1, 0);
    if (base == MAP_FAILED) return 2;
    memset(base, 0, 0x100000ULL);

    RUN_ALL_TESTS();
    return __test_stats.failed > 0 ? 1 : 0;
}
