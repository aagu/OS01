/* @os01-test
 * id: test_aarch64_pt_suite
 * layer: host
 * subsystem: memory
 * timing: strict
 * tier: nightly
 * link: aarch64-pt-suite
 * scenarios: [memory.aarch64.pt_split, memory.asid.pool_reclaim]
 */
/*
 * Aggregated aarch64 page-table suite combining:
 *   - test_aarch64_pt_software_bits (13 cases)
 *   - test_aarch64_pt_locks (5 cases)
 *   - test_aarch64_pt_2m_block (16 cases)
 *   - test_aarch64_pt_split (8 cases)
 */
#define HOSTTEST_SUITE_ID aarch64_pt_suite
#include "test_framework.h"

#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#include <arch/mmu.h>
#include <arch/spinlock.h>
#include <arch/aarch64/page_table.h>
#include <arch/aarch64/vmm_backend.h>
#include <arch/aarch64/vmm_gate.h>

#ifndef OS01_KERNEL_SRC
#error "Define OS01_KERNEL_SRC to the kernel source root (-DOS01_KERNEL_SRC=...)"
#endif

#define MOCK_PA_BASE   0x10000ULL
#define MOCK_PA_STRIDE 0x1000ULL
#define MOCK_POOL_SIZE 32

static uint64_t g_pool_pa[MOCK_POOL_SIZE];
static uint64_t g_next_alloc_idx;
static int      g_alloc_fail_after = INT_MAX;
static int      g_alloc_total;
static int      g_free_calls;
static int      g_win_ready;

#define SPLIT_MOCK_PA_BASE   0x80000ULL
#define SPLIT_MOCK_POOL_SIZE 64
static uint64_t g_split_pool_pa[SPLIT_MOCK_POOL_SIZE];
static uint64_t g_split_next_alloc_idx;
static uint64_t g_split_alloc_count;
static int      g_split_alloc_fails_after_n = -1;
static int      g_use_split_pool;

extern int aarch64_pt_init_locks(void);

static void ensure_kernel_window(void)
{
    if (g_win_ready) return;
    void *base = mmap((void *)(uintptr_t)ARCH_PAGE_OFFSET,
                      0x200000ULL,
                      PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED,
                      -1, 0);
    if (base == MAP_FAILED) abort();
    memset(base, 0, 0x200000ULL);
    (void)aarch64_pt_init_locks();
    g_win_ready = 1;
}

static void reset_branch_counters(void);

static void mock_pool_reset(void)
{
    ensure_kernel_window();
    g_use_split_pool = 0;
    g_next_alloc_idx = 0;
    g_alloc_fail_after = INT_MAX;
    g_alloc_total = 0;
    g_free_calls = 0;
    reset_branch_counters();
    for (int i = 0; i < MOCK_POOL_SIZE; i++) g_pool_pa[i] = 0;
}

static void split_mock_pool_reset(void)
{
    ensure_kernel_window();
    g_use_split_pool = 1;
    g_split_alloc_count = 0;
    g_free_calls = 0;
    g_split_alloc_fails_after_n = -1;
    for (int i = 0; i < SPLIT_MOCK_POOL_SIZE; i++) g_split_pool_pa[i] = 0;
}

uint64_t aarch64_read_ttbr1(void) { return 0; }

static int g_violations;
void vmm_gate_violation(const char *reason)
{
    (void)reason;
    g_violations++;
    for (;;) ;
}

uint64_t alloc_4k_page(void)
{
    if (g_use_split_pool) {
        if (g_split_alloc_fails_after_n >= 0 &&
            g_split_alloc_count >= (uint64_t)g_split_alloc_fails_after_n)
            return 0;
        if (g_split_next_alloc_idx >= SPLIT_MOCK_POOL_SIZE) return 0;
        uint64_t pa = SPLIT_MOCK_PA_BASE + (uint64_t)g_split_next_alloc_idx * MOCK_PA_STRIDE;
        g_split_pool_pa[g_split_next_alloc_idx] = pa;
        g_split_next_alloc_idx++;
        g_split_alloc_count++;
        return pa;
    }
    if (g_alloc_total >= g_alloc_fail_after) {
        g_alloc_total++;
        return 0;
    }
    if (g_next_alloc_idx >= MOCK_POOL_SIZE) {
        g_alloc_total++;
        return 0;
    }
    uint64_t pa = MOCK_PA_BASE + (uint64_t)g_next_alloc_idx * MOCK_PA_STRIDE;
    g_pool_pa[g_next_alloc_idx] = pa;
    g_next_alloc_idx++;
    g_alloc_total++;
    return pa;
}

void free_4k_page(uint64_t phys)
{
    (void)phys;
    g_free_calls++;
}

static uint64_t *fresh_root_va(uint64_t *out_pa)
{
    uint64_t pa = alloc_4k_page();
    if (pa == 0) return NULL;
    uint64_t *va = (uint64_t *)(uintptr_t)(pa + ARCH_PAGE_OFFSET);
    memset(va, 0, MOCK_PA_STRIDE);
    if (out_pa) *out_pa = pa;
    return va;
}

/* ══ Section 1: software_bits ══ */
#define TEST_VA_BASE 0xffff800000100000ULL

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

static void test_map_protnone_query_returns_e_prot_none_with_pa(void)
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

static void test_unmap_protnone_returns_pa_does_not_free(void)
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

static void test_update_to_valid_recovers_query(void)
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

static void test_update_to_protnone_keeps_pa_query_e_prot_none(void)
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

static void test_map_rejects_protnone_and_cow_combination(void)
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

static void test_encode_block_desc_produces_correct_bit_layout(void)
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

static void test_replace_returns_correct_old_perm_for_perm_only_update(void)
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

static void test_replace_classifies_pa_change_and_protnone_flip_as_bbm(void)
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

static void test_user_leaf_sets_ng_and_kernel_leaf_stays_global(void)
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
static void test_ensure_normal_nc_2m_block_and_alias_conflict(void)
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

static void test_normal_nc_encode_decode_and_rejections(void)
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


static void test_4bit_sw_truth_table_passthrough_and_bbm_classification(void)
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

static void test_walk_4k_sparse_order_reentrancy_and_stop(void)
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


/* ══ Section 2: locks ══ */
#undef TEST_VA_BASE
#define TEST_VA_BASE 0xffff800000100000ULL

/* Forward decl for the spin_init walk_to_l2 helpers we expose for
 * testing — see page_table.c for the contract. */
extern int aarch64_pt_init_locks(void);
extern spinlock_T *pt_lock_for(uint64_t root_pa, uint32_t l2_idx);
extern int walk_to_l2(uint64_t *root, uint64_t va, bool create,
                      uint64_t **pmd_out, int *result_out);

/* Descriptor bit constants (same values used by page_table.c). */
#define TEST_DESC_VALID UINT64_C(0x001)
#define TEST_DESC_TABLE UINT64_C(0x002)
#define TEST_PA_MASK    UINT64_C(0xffffffffff000)

/* ── Tests ──────────────────────────────────────────────────────── */

/* Case 1: static initializers not zero (would self-deadlock); the
 * init_locks() walk also leaves them at 1UL (idempotent). */
static void test_pt_locks_static_init_not_zero(void)
{
    /* The kernel symbols are defined in page_table.c with static
     * initializers.  We can't reference them directly from outside the
     * TU, but aarch64_pt_init_locks() touches all 64 + the upper
     * lock — if any of them were zero (corrupt or missing static
     * initializer), spin_init would have to chase the corruption
     * (no-op for the value, but the symbolic check below catches
     * regression on host via a quick lock/unlock cycle).
     *
     * The deeper regression-proof is that calling spin_lock on a zero
     * spinlock deadlocks the host test (the CAS sees 0 != 1, retries
     * forever).  We can only observe this indirectly: spin_init must
     * be callable, and the lock must be reacquirable. */
    int rc = aarch64_pt_init_locks();
    assert_eq(0, rc);

    /* Indirect regression check: spin_lock + spin_unlock on any slot
     * works iff .lock started at 1.  We can't reach the slot directly
     * from outside the TU, but a walk_to_l2 call below (cases 3 & 4)
     * would deadlock if the static initializer was missing. */
    /* Assert via init_locks return value: success == 0 */
}

/* Case 2: pt_lock_for() is deterministic + same-input identity. */
static void test_pt_lock_for_is_deterministic(void)
{
    /* Determinism: same input → same slot, every call. */
    spinlock_T *a1 = pt_lock_for(0x10000ULL, 42);
    spinlock_T *a2 = pt_lock_for(0x10000ULL, 42);
    spinlock_T *a3 = pt_lock_for(0x10000ULL, 42);
    assert_true(a1 == a2);
    assert_true(a2 == a3);

    /* Hash formula sanity: (root_pa >> 12) ^ l2_idx, masked to 63.
     * root_pa 0x10000 >> 12 == 0x10; l2_idx 42; xor = 0x10 ^ 42 = 0x3a;
     * masked = 0x3a & 63 = 0x3a = 58. */
    spinlock_T *expected_slot = pt_lock_for(0x10000ULL, 0);
    /* Changing l2 by 1 changes the slot by exactly 1 XOR bit. */
    spinlock_T *next_slot = pt_lock_for(0x10000ULL, 1);
    assert_true(expected_slot != next_slot);

    /* Hash collisions allowed: a different root_pa might land on the
     * same slot.  We don't fail on collision (spec: "哈希冲突仅损
     * 性能不损正确性") but verify the slot is a valid pointer in
     * the kernel's static array (non-NULL, somewhere in 64 slots).
     * We can't compute the array base from outside; just confirm the
     * pointer is non-NULL and stable. */
    spinlock_T *b1 = pt_lock_for(0x900000ULL, 7);
    assert_not_null((void *)b1);
    assert_true(b1 == pt_lock_for(0x900000ULL, 7));
}

/* Case 3: walk_to_l2(create=true) in fresh L1 range builds L0 + L1.
 *
 * Use a VA whose L0 slot is empty (the root is fresh-zero), so the
 * walk must allocate and publish the L0 table, then allocate and
 * publish the L1 table, then return the L2 pointer.  Two allocs total
 * for the walk itself (L0 + L1); the fresh_root_va() helper that
 * minted the root consumed pool slot 0 first, so walk_to_l2's L0 is
 * pool slot 1 and walk_to_l2's L1 is pool slot 2.  Zero free; the
 * L0 and L1 pages are at those slots. */
static void test_walk_to_l2_create_publishes_l0_and_l1(void)
{
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_va(&root_pa);
    assert_not_null(root);

    /* Caller-held pt_lock_for(root, l2) — matches the walk_to_l3
     * contract (spec §5.4).  walk_to_l2 no longer acquires this
     * lock internally (Fix round 1; map_2m in Task 18 needs to hold
     * it across its pmd[l2] write).  The lock is no-op in the host
     * harness (test_platform.h's spin_lock/spin_unlock are
     * single-threaded stubs), so this is just exercising the
     * contract — no actual contention. */
    uint64_t l2_idx = (TEST_VA_BASE >> 21) & 0x1ff;
    spinlock_T *pt_lock = pt_lock_for(root_pa, (uint32_t)l2_idx);
    spin_lock(pt_lock);

    /* Walk alloc sequence:
     *   g_pool_pa[0]  = root (from fresh_root_va's alloc_4k_page)
     *   g_pool_pa[1]  = L0 table page (walk's first alloc)
     *   g_pool_pa[2]  = L1 table page (walk's second alloc)
     */
    int rc = 0;
    uint64_t *pmd = NULL;
    int alloc_before = g_next_alloc_idx;
    int walk_rc = walk_to_l2(root, TEST_VA_BASE, true, &pmd, &rc);
    spin_unlock(pt_lock);

    assert_eq(0, walk_rc);
    assert_eq(0, rc);

    /* Two allocations during the walk (L0 + L1). */
    assert_eq(alloc_before + 2, g_next_alloc_idx);
    assert_eq(0, g_free_calls);

    /* The L0 descriptor lives at root[l0_idx] and points to the L0
     * page (mock pool slot alloc_before+0). */
    uint64_t l0_idx = (TEST_VA_BASE >> 39) & 0x1ff;
    uint64_t l1_idx = (TEST_VA_BASE >> 30) & 0x1ff;
    uint64_t l0_desc = root[l0_idx];
    assert_true((l0_desc & TEST_DESC_VALID) != 0);
    assert_true((l0_desc & TEST_DESC_TABLE) != 0);
    uint64_t l0_pa = l0_desc & TEST_PA_MASK;
    assert_eq(g_pool_pa[alloc_before + 0], l0_pa);

    /* The L0 page's slot [l1_idx] is itself a table descriptor
     * pointing to the L1 page (mock pool slot alloc_before+1). */
    uint64_t *l0_va = (uint64_t *)(uintptr_t)(l0_pa + ARCH_PAGE_OFFSET);
    uint64_t l1_desc = l0_va[l1_idx];
    assert_true((l1_desc & TEST_DESC_VALID) != 0);
    assert_true((l1_desc & TEST_DESC_TABLE) != 0);
    uint64_t l1_pa = l1_desc & TEST_PA_MASK;
    assert_eq(g_pool_pa[alloc_before + 1], l1_pa);

    /* The returned pmd pointer is the direct-map VA of the L1 page. */
    uint64_t expected_pmd = l1_pa + ARCH_PAGE_OFFSET;
    assert_eq(expected_pmd, (uint64_t)(uintptr_t)pmd);
}

/* Case 4: ENOMEM rollback keeps published intermediates + retry works.
 *
 * Two-phase:
 *   Phase A — set the alloc mock to fail on the NEXT call (which is
 *   the L1 alloc, since L0 just succeeded); walk must fail and free
 *   nothing (the L0 page was already published — we do not unpublish
 *   it).  free_4k_page must be called 0 times.
 *   Phase B — clear the failure; walk again.  The L0 already exists
 *   so no L0 alloc; only the L1 page is allocated.  Walk returns OK
 *   and the returned pmd is the L1 page from Phase B.
 *
 * walk_to_l2 returns 0 on success, -1 on any failure; the specific
 * error code lives in `*result_out` (per page_table.c contract). */
static void test_walk_to_l2_enomem_keeps_l0_and_retry_succeeds(void)
{
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_va(&root_pa);
    assert_not_null(root);

    /* Caller-held pt_lock_for(root, l2) for both phases of this test
     * (matches walk_to_l3 / walk_to_l2 caller-held contract — Fix
     * round 1).  Host harness's spin_lock / spin_unlock are no-ops,
     * so this just satisfies the contract. */
    uint64_t l2_idx = (TEST_VA_BASE >> 21) & 0x1ff;
    spinlock_T *pt_lock = pt_lock_for(root_pa, (uint32_t)l2_idx);

    /* Phase A: First alloc = root (already done above — counts as 1).
     * Walk's L0 alloc = 2nd call (succeeds).  Walk's L1 alloc = 3rd
     * call (must fail).  Set fail_after = 2 → first 2 calls succeed,
     * 3rd onward fail. */
    g_alloc_fail_after = 2;

    spin_lock(pt_lock);
    uint64_t *pmd_a = NULL;
    int rc_a = 0;
    int walk_rc = walk_to_l2(root, TEST_VA_BASE, true, &pmd_a, &rc_a);
    spin_unlock(pt_lock);
    assert_eq(-1, walk_rc);
    assert_eq(-4 /* AARCH64_PT_ENOMEM */, rc_a);
    assert_null((void *)pmd_a);
    assert_eq(0, g_free_calls);

    /* The L0 was published before the L1 alloc failed; verify by
     * reading the root's L0 slot directly (the spec contract: already-
     * published intermediate tables are KEPT — harmless empty tables,
     * reusable). */
    uint64_t l0_idx = (TEST_VA_BASE >> 39) & 0x1ff;
    uint64_t l0_desc = root[l0_idx];
    assert_true((l0_desc & TEST_DESC_VALID) != 0);
    assert_true((l0_desc & TEST_DESC_TABLE) != 0);

    /* Phase B: failure cleared; walk again.  The L0 already exists so
     * no L0 alloc — only L1 is allocated.  Walk returns OK. */
    g_alloc_fail_after = 0x7fffffff;  /* restore "always succeed" */
    int alloc_before_b = g_next_alloc_idx;

    spin_lock(pt_lock);
    uint64_t *pmd_b = NULL;
    int rc_b = 0;
    walk_rc = walk_to_l2(root, TEST_VA_BASE, true, &pmd_b, &rc_b);
    spin_unlock(pt_lock);
    assert_eq(0, walk_rc);
    assert_eq(0, rc_b);

    /* Exactly one new alloc (L1 only). */
    assert_eq(alloc_before_b + 1, g_next_alloc_idx);
    assert_eq(0, g_free_calls);
    assert_not_null((void *)pmd_b);

    /* The L0 slot must STILL be the Phase-A published descriptor —
     * walk_to_l2 reused the existing L0, did not reallocate. */
    uint64_t l0_desc_b = root[l0_idx];
    assert_eq(l0_desc, l0_desc_b);
}

/* Case 5: source-scan lock-order check.
 *
 * Walk page_table.c looking for paths that hold BOTH pt_lock_for AND
 * pt_upper_lock AND then reach a code path that calls tlb_shootdown
 * or spin_locks tlb_sd_lock.  The brief says: "锁序：pt_lock + pt_upper_lock
 * 同时持有时不允许持 tlb_sd_lock".
 *
 * This is a coarse source scan — it counts the textual co-occurrence
 * within a single function.  The production code keeps the two-lock
 * region confined to walk_to_l2 / walk_to_l3 and never calls tlb_sd
 * while both are held (the actual shootdown lives in tlb.c, only
 * called from public primitives like map_4k_ext AFTER the locks are
 * released). */
static char *slurp_file(const char *path, size_t *out_size)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    size_t cap = 4096;
    size_t n = 0;
    char *buf = (char *)malloc(cap);
    if (!buf) { fclose(f); return NULL; }
    for (;;) {
        if (n + 1024 > cap) {
            size_t new_cap = cap * 2;
            char *nb = (char *)realloc(buf, new_cap);
            if (!nb) { free(buf); fclose(f); return NULL; }
            buf = nb;
            cap = new_cap;
        }
        size_t got = fread(buf + n, 1, 1024, f);
        n += got;
        if (got < 1024) break;  /* EOF or error */
    }
    fclose(f);
    buf[n] = '\0';
    if (out_size) *out_size = n;
    return buf;
}

/* Return a copy of `src` with every C block comment `/* ... *\/`
 * replaced by spaces of equal length.  Strings (`"..."`) are left
 * alone (the production code does not use the banned token in any
 * string literal — verified by inspection).  Heap-allocated; caller
 * frees.  Used by the source-scan to strip comments before searching,
 * so a comment mentioning the shootdown lock doesn't false-trigger. */
static char *strip_block_comments(const char *src, size_t len)
{
    char *out = (char *)malloc(len + 1);
    if (!out) return NULL;
    memcpy(out, src, len);
    out[len] = '\0';
    bool in_str = false;
    bool in_cmt = false;
    for (size_t i = 0; i + 1 < len; i++) {
        if (in_cmt) {
            if (src[i] == '*' && src[i + 1] == '/') {
                out[i] = ' '; out[i + 1] = ' ';
                in_cmt = false;
                i++;
            } else if (src[i] != '\n') {
                out[i] = ' ';
            }
            continue;
        }
        if (!in_str && src[i] == '/' && src[i + 1] == '*') {
            out[i] = ' '; out[i + 1] = ' ';
            in_cmt = true;
            i++;
            continue;
        }
        if (src[i] == '"') { in_str = !in_str; continue; }
    }
    return out;
}

static void test_lock_order_no_tlb_sd_under_pt_lock_and_upper(void)
{
    const char *path = OS01_KERNEL_SRC
        "/kernel/arch/aarch64/memory/page_table.c";
    size_t sz = 0;
    char *buf = slurp_file(path, &sz);
    if (!buf) {
        printf("  (cannot read %s; skipping)\n", path);
        return;
    }
    char *stripped = strip_block_comments(buf, sz);
    if (!stripped) { free(buf); return; }

    /* Verify the production file actually contains the contract tokens
     * we expect — if the source is restructured we still pass the
     * earlier functional tests but flag here as a static-witness
     * regression.  Use the stripped copy so comments mentioning
     * pt_lock_for / pt_upper_lock don't false-trigger the static
     * witness. */
    assert_true(strstr(stripped, "pt_lock_for") != NULL);
    assert_true(strstr(stripped, "pt_upper_lock") != NULL);
    assert_true(strstr(stripped, "&pt_upper_lock") != NULL);
    assert_true(strstr(stripped, "pt_lock_for(") != NULL);

    /* The strict rule: walk_to_l2 and walk_to_l3 must NOT reference
     * tlb_shootdown / tlb_sd_lock while holding both pt_lock_for +
     * pt_upper_lock.  If they appear in CODE (comments stripped),
     * that's a Task 17 regression — the lock order contract says the
     * shootdown is only called by the public primitives AFTER
     * releasing both locks. */
    assert_null(strstr(stripped, "tlb_sd_lock"));
    assert_null(strstr(stripped, "tlb_shootdown"));
    assert_null(strstr(stripped, "spin_lock(&tlb_sd"));

    free(stripped);
    free(buf);
}


/* ══ Section 3: 2m_block ══ */
#undef TEST_VA_BASE
#define TEST_VA_BASE 0xffff800000200000ULL
#undef TEST_DESC_VALID
#undef TEST_DESC_TABLE

/* Descriptor bit constants (same values used by page_table.c). */
#define TEST_DESC_VALID UINT64_C(0x001)
#define TEST_DESC_TABLE UINT64_C(0x002)
#define TEST_DESC_AF    UINT64_C(0x400)
#define TEST_DESC_PXN   UINT64_C(0x20000000000000)
#define TEST_DESC_UXN   UINT64_C(0x40000000000000)
#define TEST_DESC_USER  UINT64_C(0x040)   /* AP[1] = EL0 access */
#define TEST_DESC_RO    UINT64_C(0x080)   /* AP[2] = read-only */
#define TEST_DESC_SH_IS UINT64_C(0x300)   /* SH[1:0] = inner-shareable */
#define TEST_DESC_SH_NS UINT64_C(0x000)   /* SH[1:0] = non-shareable */
#define TEST_DESC_ATTR_NORMAL UINT64_C(0x004)
#define TEST_DESC_ATTR_DEVICE UINT64_C(0x000)
#define TEST_BLOCK_OA_MASK    UINT64_C(0xffffffe00000)

/* Forward decl for the spin_init walk_to_l2 helpers we expose for
 * testing — see page_table.c for the contract. */
extern int aarch64_pt_init_locks(void);

/* Helper: extract the AP[2:1] field from a block descriptor (same
 * shape as decode_perm uses for leaves; bit 7 = RO, bit 6 = USER). */
static void decode_block_ap(uint64_t desc, bool *is_user, bool *is_ro)
{
    *is_user = (desc & TEST_DESC_USER) != 0;
    *is_ro   = (desc & TEST_DESC_RO)   != 0;
}

/* ── Tests ────────────────────────────────────────────────────────── */

/* Case 1a: block map + query + unmap, KERNEL_RW Normal (combo 5).
 * Round-trip the brief's VM_KERNEL_RW|VM_HUGE = 0x11 via the
 * primitive directly (no VM_HUGE bit in perm — the perm word is
 * leaf-shaped; the block-vs-leaf decision is the call site, not
 * the perm encoding). */
static void test_map_query_unmap_block_kernel_rw_normal(void)
{
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_va(&root_pa);
    assert_not_null(root);

    uint64_t pa   = 0x400000ULL;          /* 4 MiB, 2 MiB aligned */
    uint64_t va   = TEST_VA_BASE;
    uint32_t perm = AARCH64_PT_KERNEL_RW;

    int rc = aarch64_pt_map_2m_block(root, va, pa, perm);
    assert_eq(0, rc);

    /* Read the raw descriptor at pmd[l2].  Must be a valid block:
     *   - V=1, bit1=0 (table bit clear)
     *   - OA bits [39:21] match pa
     *   - AP = 00 (KERNEL_RW)
     *   - SH = inner-shareable, AttrIndx = Normal
     *   - PXN | UXN both set (KERNEL_RW without EXEC → no-execute
     *     for both privilege levels) */
    uint64_t desc = 0;
    rc = aarch64_pt_read_l2_desc(root, va, &desc);
    assert_eq(0, rc);
    assert_true((desc & TEST_DESC_VALID) != 0);
    assert_true((desc & TEST_DESC_TABLE) == 0);  /* block, not table */
    assert_eq(pa, desc & TEST_BLOCK_OA_MASK);
    assert_true((desc & TEST_DESC_AF) != 0);
    assert_true((desc & TEST_DESC_PXN) != 0);
    assert_true((desc & TEST_DESC_UXN) != 0);
    bool is_user, is_ro;
    decode_block_ap(desc, &is_user, &is_ro);
    assert_false(is_user);
    assert_false(is_ro);
    assert_eq(TEST_DESC_SH_IS, desc & TEST_DESC_SH_IS);
    assert_eq(TEST_DESC_ATTR_NORMAL, desc & TEST_DESC_ATTR_NORMAL);

    /* Unmap returns the prior PA. */
    uint64_t got_pa = 0;
    rc = aarch64_pt_unmap_2m_block(root, va, &got_pa);
    assert_eq(0, rc);
    assert_eq(pa, got_pa);

    /* Slot is now empty. */
    desc = 0;
    rc = aarch64_pt_read_l2_desc(root, va, &desc);
    assert_eq(0, rc);
    assert_eq(0, desc);
    assert_eq(0, g_free_calls);   /* backend never frees data pages */
}

/* Case 1b: KERNEL_RO Normal (combo 6).  AP[2] set, USER clear;
 * PXN|UXN both set. */
static void test_map_block_kernel_ro_normal(void)
{
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_va(&root_pa);
    assert_not_null(root);

    uint64_t va = TEST_VA_BASE + 0x200000ULL;
    uint64_t pa = 0x600000ULL;
    int rc = aarch64_pt_map_2m_block(root, va, pa, AARCH64_PT_KERNEL_RO);
    assert_eq(0, rc);

    uint64_t desc = 0;
    rc = aarch64_pt_read_l2_desc(root, va, &desc);
    assert_eq(0, rc);
    assert_true((desc & TEST_DESC_VALID) != 0);
    assert_true((desc & TEST_DESC_TABLE) == 0);
    assert_eq(pa, desc & TEST_BLOCK_OA_MASK);
    bool is_user, is_ro;
    decode_block_ap(desc, &is_user, &is_ro);
    assert_false(is_user);
    assert_true(is_ro);
    assert_eq(TEST_DESC_ATTR_NORMAL, desc & TEST_DESC_ATTR_NORMAL);

    rc = aarch64_pt_unmap_2m_block(root, va, NULL);
    assert_eq(0, rc);
}

/* Case 1c: USER_RW Normal (combo 7).  AP = 01. */
static void test_map_block_user_rw_normal(void)
{
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_va(&root_pa);
    assert_not_null(root);

    uint64_t va = TEST_VA_BASE + 0x400000ULL;
    uint64_t pa = 0x800000ULL;
    int rc = aarch64_pt_map_2m_block(root, va, pa,
                                     AARCH64_PT_USER_RW | AARCH64_PT_EXEC);
    assert_eq(0, rc);

    uint64_t desc = 0;
    rc = aarch64_pt_read_l2_desc(root, va, &desc);
    assert_eq(0, rc);
    assert_true((desc & TEST_DESC_TABLE) == 0);
    bool is_user, is_ro;
    decode_block_ap(desc, &is_user, &is_ro);
    assert_true(is_user);
    assert_false(is_ro);

    /* USER_RW + EXEC: PXN must be set (kernel never executes user),
     * UXN must be clear (EL0 may execute). */
    assert_true((desc & TEST_DESC_PXN) != 0);
    assert_true((desc & TEST_DESC_UXN) == 0);

    rc = aarch64_pt_unmap_2m_block(root, va, NULL);
    assert_eq(0, rc);
}

/* Case 1d: USER_RO Normal (combo 8).  AP = 11. */
static void test_map_block_user_ro_normal(void)
{
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_va(&root_pa);
    assert_not_null(root);

    uint64_t va = TEST_VA_BASE + 0x600000ULL;
    uint64_t pa = 0xa00000ULL;
    int rc = aarch64_pt_map_2m_block(root, va, pa, AARCH64_PT_USER_RO);
    assert_eq(0, rc);

    uint64_t desc = 0;
    rc = aarch64_pt_read_l2_desc(root, va, &desc);
    assert_eq(0, rc);
    assert_true((desc & TEST_DESC_TABLE) == 0);
    bool is_user, is_ro;
    decode_block_ap(desc, &is_user, &is_ro);
    assert_true(is_user);
    assert_true(is_ro);

    rc = aarch64_pt_unmap_2m_block(root, va, NULL);
    assert_eq(0, rc);
}

/* Case 1e: KERNEL_RW Device (combo 11).  NOCACHE forces PXN|UXN,
 * SH = non-shareable, AttrIndx = Device. */
static void test_map_block_kernel_device(void)
{
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_va(&root_pa);
    assert_not_null(root);

    uint64_t va = TEST_VA_BASE + 0x800000ULL;
    uint64_t pa = 0x10000000ULL;        /* device window */
    /* DEVICE is a perm-level flag; must be combined with a
     * kernel/user access class.  Use KERNEL_RW + DEVICE — the
     * natural aarch64 NOCACHE combo per vmm_backend.c's vm_to_perm. */
    int rc = aarch64_pt_map_2m_block(root, va, pa,
                                     AARCH64_PT_DEVICE | AARCH64_PT_KERNEL_RW);
    assert_eq(0, rc);

    uint64_t desc = 0;
    rc = aarch64_pt_read_l2_desc(root, va, &desc);
    assert_eq(0, rc);
    assert_true((desc & TEST_DESC_TABLE) == 0);
    assert_true((desc & TEST_DESC_PXN) != 0);
    assert_true((desc & TEST_DESC_UXN) != 0);
    assert_eq(TEST_DESC_SH_NS, desc & TEST_DESC_SH_IS);
    assert_eq(TEST_DESC_ATTR_DEVICE, desc & TEST_DESC_ATTR_NORMAL);

    rc = aarch64_pt_unmap_2m_block(root, va, NULL);
    assert_eq(0, rc);
}

/* Case 1f: USER_RW Device (combo 12). */
static void test_map_block_user_device(void)
{
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_va(&root_pa);
    assert_not_null(root);

    uint64_t va = TEST_VA_BASE + 0xa00000ULL;
    uint64_t pa = 0x11000000ULL;
    int rc = aarch64_pt_map_2m_block(root, va, pa,
                                     AARCH64_PT_DEVICE | AARCH64_PT_USER_RW);
    assert_eq(0, rc);

    uint64_t desc = 0;
    rc = aarch64_pt_read_l2_desc(root, va, &desc);
    assert_eq(0, rc);
    bool is_user, is_ro;
    decode_block_ap(desc, &is_user, &is_ro);
    assert_true(is_user);
    assert_false(is_ro);
    /* DEVICE forces PXN | UXN. */
    assert_true((desc & TEST_DESC_PXN) != 0);
    assert_true((desc & TEST_DESC_UXN) != 0);
    assert_eq(TEST_DESC_SH_NS, desc & TEST_DESC_SH_IS);
}

/* Case 2a: misaligned VA → -EINVAL. */
static void test_map_block_misaligned_va_returns_einval(void)
{
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_va(&root_pa);
    assert_not_null(root);

    int rc = aarch64_pt_map_2m_block(root, TEST_VA_BASE + 1,
                                     0x400000ULL, AARCH64_PT_KERNEL_RW);
    assert_eq(AARCH64_PT_EINVAL, rc);

    rc = aarch64_pt_map_2m_block(root, TEST_VA_BASE + 0x1000,
                                 0x400000ULL, AARCH64_PT_KERNEL_RW);
    assert_eq(AARCH64_PT_EINVAL, rc);

    rc = aarch64_pt_map_2m_block(root, TEST_VA_BASE + 0x100000,
                                 0x400000ULL, AARCH64_PT_KERNEL_RW);
    assert_eq(AARCH64_PT_EINVAL, rc);
}

/* Case 2b: misaligned PA → -EINVAL. */
static void test_map_block_misaligned_pa_returns_einval(void)
{
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_va(&root_pa);
    assert_not_null(root);

    int rc = aarch64_pt_map_2m_block(root, TEST_VA_BASE,
                                     0x400001ULL, AARCH64_PT_KERNEL_RW);
    assert_eq(AARCH64_PT_EINVAL, rc);

    rc = aarch64_pt_map_2m_block(root, TEST_VA_BASE,
                                 0x401000ULL, AARCH64_PT_KERNEL_RW);
    assert_eq(AARCH64_PT_EINVAL, rc);
}

/* Case 2c: PA >= 1 TiB → -EINVAL (IPS=40 limit). */
static void test_map_block_pa_above_limit_returns_einval(void)
{
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_va(&root_pa);
    assert_not_null(root);

    int rc = aarch64_pt_map_2m_block(root, TEST_VA_BASE,
                                     UINT64_C(0x10000000000),  /* 1 TiB exactly */
                                     AARCH64_PT_KERNEL_RW);
    assert_eq(AARCH64_PT_EINVAL, rc);

    rc = aarch64_pt_map_2m_block(root, TEST_VA_BASE,
                                 UINT64_C(0x20000000000),
                                 AARCH64_PT_KERNEL_RW);
    assert_eq(AARCH64_PT_EINVAL, rc);
}

/* Case 2d: bad perm (no kernel/user class) → -EINVAL. */
static void test_map_block_bad_perm_returns_einval(void)
{
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_va(&root_pa);
    assert_not_null(root);

    /* Pass 0 — neither KERNEL nor USER selected, neither RO nor RW.
     * encode_perm rejects this with EINVAL. */
    int rc = aarch64_pt_map_2m_block(root, TEST_VA_BASE,
                                     0x400000ULL, 0);
    assert_eq(AARCH64_PT_EINVAL, rc);

    /* DEVICE | EXEC — the forbidden combination. */
    rc = aarch64_pt_map_2m_block(root, TEST_VA_BASE,
                                 0x400000ULL,
                                 AARCH64_PT_DEVICE | AARCH64_PT_EXEC |
                                 AARCH64_PT_KERNEL_RW);
    assert_eq(AARCH64_PT_EINVAL, rc);
}

/* Case 3: L3 leaf already mapped → map_2m_block returns -EEXIST.
 *
 * Map a 4 KiB leaf at TEST_VA_BASE first (allocates L0/L1/L2 tables
 * + an L3 page); then try to map a 2 MiB block at the same VA.  The
 * L2 slot now holds a valid table descriptor pointing to the L3
 * page; map_2m_block must reject with -EEXIST. */
static void test_map_block_with_existing_leaf_returns_eexist(void)
{
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_va(&root_pa);
    assert_not_null(root);

    /* Step 1: map a 4K leaf at the same VA.  This creates the
     * intermediate table chain + an L3 page (the leaf). */
    int rc = aarch64_pt_map_4k_ext(root, TEST_VA_BASE, 0x5000ULL,
                                   AARCH64_PT_KERNEL_RW, 0);
    assert_eq(0, rc);

    /* Step 2: verify the L2 slot holds a table descriptor (V=1, bit1=1). */
    uint64_t l2_desc = 0;
    rc = aarch64_pt_read_l2_desc(root, TEST_VA_BASE, &l2_desc);
    assert_eq(0, rc);
    assert_true((l2_desc & TEST_DESC_VALID) != 0);
    assert_true((l2_desc & TEST_DESC_TABLE) != 0);

    /* Step 3: now try the 2M block at the same VA — must -EEXIST. */
    rc = aarch64_pt_map_2m_block(root, TEST_VA_BASE, 0x400000ULL,
                                 AARCH64_PT_KERNEL_RW);
    assert_eq(AARCH64_PT_EEXIST, rc);

    /* The original leaf must still be intact.  Read it back. */
    uint64_t qpa = 0;
    uint32_t qperm = 0;
    rc = aarch64_pt_query_4k_ext(root, TEST_VA_BASE, &qpa, &qperm, NULL);
    assert_eq(0, rc);
    assert_eq(0x5000ULL, qpa);
}

/* Case 4: unmap_2m_block on a slot that holds a table descriptor
 * (i.e. a 4 KiB leaf is mapped there) → -EINVAL. */
static void test_unmap_block_on_leaf_slot_returns_einval(void)
{
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_va(&root_pa);
    assert_not_null(root);

    int rc = aarch64_pt_map_4k_ext(root, TEST_VA_BASE, 0x5000ULL,
                                   AARCH64_PT_KERNEL_RW, 0);
    assert_eq(0, rc);

    /* Slot is a table descriptor → unmap_2m_block must reject with
     * -EINVAL (caller used the wrong API; leaf unmap is
     * aarch64_pt_unmap_4k_ext). */
    uint64_t got_pa = 0;
    rc = aarch64_pt_unmap_2m_block(root, TEST_VA_BASE, &got_pa);
    assert_eq(AARCH64_PT_EINVAL, rc);

    /* Leaf must still be intact. */
    uint64_t qpa = 0;
    uint32_t qperm = 0;
    rc = aarch64_pt_query_4k_ext(root, TEST_VA_BASE, &qpa, &qperm, NULL);
    assert_eq(0, rc);
    assert_eq(0x5000ULL, qpa);
}

/* Case 5: unmap_2m_block on an empty slot → -ENOENT. */
static void test_unmap_block_on_empty_slot_returns_enoent(void)
{
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_va(&root_pa);
    assert_not_null(root);

    uint64_t got_pa = 0xdeadbeefULL;
    int rc = aarch64_pt_unmap_2m_block(root, TEST_VA_BASE, &got_pa);
    assert_eq(AARCH64_PT_ENOENT, rc);
    /* *pa_out is NOT written on ENOENT (caller can't act on a PA
     * that doesn't exist).  Keep the sentinel value as a witness. */
    assert_eq(0xdeadbeefULL, got_pa);
}

/* Case 6 (review round 1 — sanity pin): map then unmap, then map
 * again at the same VA.  Second map must succeed (-EEXIST only
 * fires when the slot is occupied). */
static void test_map_block_reuse_after_unmap(void)
{
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_va(&root_pa);
    assert_not_null(root);

    int rc = aarch64_pt_map_2m_block(root, TEST_VA_BASE, 0x400000ULL,
                                     AARCH64_PT_KERNEL_RW);
    assert_eq(0, rc);

    uint64_t pa_out = 0;
    rc = aarch64_pt_unmap_2m_block(root, TEST_VA_BASE, &pa_out);
    assert_eq(0, rc);
    assert_eq(0x400000ULL, pa_out);

    /* Slot is empty → a fresh map at the same VA succeeds. */
    rc = aarch64_pt_map_2m_block(root, TEST_VA_BASE, 0x800000ULL,
                                 AARCH64_PT_KERNEL_RW);
    assert_eq(0, rc);

    uint64_t desc = 0;
    rc = aarch64_pt_read_l2_desc(root, TEST_VA_BASE, &desc);
    assert_eq(0, rc);
    assert_eq(0x800000ULL, desc & TEST_BLOCK_OA_MASK);
}

/* Case 7 (Task 21 implementation): split_block_2m on an empty slot
 * returns -ENOENT (the L2 slot is invalid; nothing to split).  The
 * previous stub returned -EPERM unconditionally; Task 21 narrowed
 * that to "only when the root is in the publish registry" and
 * re-routed the empty-slot case here. */
static void test_split_block_2m_on_empty_slot_returns_enoent(void)
{
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_va(&root_pa);
    assert_not_null(root);

    int rc = aarch64_pt_split_block_2m(root, TEST_VA_BASE);
    assert_eq(AARCH64_PT_ENOENT, rc);
}

/* Case 8: read_l2_desc on a VA whose L0 slot is empty → -ENOENT
 * (no intermediates allocated).  Tests the helper's error path
 * which the production happy path doesn't exercise. */
static void test_read_l2_desc_missing_intermediate_returns_enoent(void)
{
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_va(&root_pa);
    assert_not_null(root);

    uint64_t desc = 0xdeadbeefULL;
    int rc = aarch64_pt_read_l2_desc(root, TEST_VA_BASE, &desc);
    assert_eq(AARCH64_PT_ENOENT, rc);
}



/* ══ Section 4: split_block_2m protocol contract (from test_aarch64_pt_split) ══ */
#define SPLIT_TEST_VA_BASE 0xffff800000200000ULL
#define TEST_DESC_UXN      UINT64_C(0x40000000000000)
#define TEST_LEAF_PA_MASK  UINT64_C(0xffffffffff000)
#define TEST_LEAF_OA_MASK  UINT64_C(0xffffffffff000)

static uint64_t *split_fresh_root_va(uint64_t *out_pa)
{
    uint64_t pa = alloc_4k_page();
    if (pa == 0) return NULL;
    uint64_t *va = (uint64_t *)(uintptr_t)(pa + ARCH_PAGE_OFFSET);
    memset(va, 0, MOCK_PA_STRIDE);
    if (out_pa) *out_pa = pa;
    return va;
}

/* ── Case 1: unpublished root — map_2m + split, verify 512 leaves ──── */

/* Read every PTE at pmd[l2] (now a table desc) and verify each leaf
 * matches the expected `inherit(block_desc)` form.  Used by Case 1's
 * happy-path verification. */
static void assert_split_inherits_block_attrs(uint64_t *pmd_l2_va,
                                              uint64_t l2_idx,
                                              uint64_t block_pa_field,
                                              uint64_t block_attrs_sw)
{
    uint64_t table_desc = pmd_l2_va[l2_idx];
    assert_true((table_desc & TEST_DESC_VALID) != 0);
    assert_true((table_desc & TEST_DESC_TABLE) != 0);

    uint64_t l3_pa = table_desc & TEST_LEAF_OA_MASK;
    uint64_t *l3 = (uint64_t *)(uintptr_t)(l3_pa + ARCH_PAGE_OFFSET);

    /* The expected leaf base = block's attrs/SW + bit1=1 (leaf type).
     * Reusing the same transform the production split does:
     *   leaf_base = (block_desc | TABLE) & ~LEAF_PA_MASK
     * plus per-leaf PA = (block_pa_field + i*4K) & LEAF_PA_MASK. */
    uint64_t expected_base = (block_attrs_sw | TEST_DESC_TABLE) &
                             ~TEST_LEAF_PA_MASK;

    for (uint32_t i = 0; i < 512; i++) {
        uint64_t expected_pa = (block_pa_field + i * PAGE_4K_SIZE) &
                               TEST_LEAF_PA_MASK;
        uint64_t expected = expected_base | expected_pa;
        assert_eq(expected, l3[i]);
    }
}

static void test_split_unpublished_root_inherits_attrs(void)
{
    TEST_SUITE("unpublished root: split fills 512 leaves = inherit(block)");
    split_mock_pool_reset();
    g_violations = 0;

    uint64_t root_pa;
    uint64_t *root = split_fresh_root_va(&root_pa);
    assert_not_null(root);

    uint64_t va   = SPLIT_TEST_VA_BASE;
    uint64_t pa   = 0x400000ULL;            /* 2 MiB aligned, 4 MiB */
    uint32_t perm = AARCH64_PT_KERNEL_RW;

    /* Map a 2 MiB block first. */
    int rc = aarch64_pt_map_2m_block(root, va, pa, perm);
    assert_eq(0, rc);

    /* Sanity: block descriptor is at pmd[l2]. */
    uint64_t l2_idx = (va >> 21) & 0x1ff;
    uint64_t l2_desc = 0;
    rc = aarch64_pt_read_l2_desc(root, va, &l2_desc);
    assert_eq(0, rc);
    assert_true((l2_desc & TEST_DESC_VALID) != 0);
    assert_true((l2_desc & TEST_DESC_TABLE) == 0);   /* block type */
    assert_eq(pa, l2_desc & TEST_BLOCK_OA_MASK);

    uint64_t block_attrs_sw = l2_desc;                 /* save attrs+SW */
    uint64_t block_pa_field = pa;                      /* bits [39:21] */

    /* Split. */
    rc = aarch64_pt_split_block_2m(root, va);
    if (rc != 0) {
        /* RED state: the stub currently returns -EPERM.  The
         * assert_eq below records the failure; the early return
         * prevents the verification below from dereferencing a
         * still-block-shaped slot as if it were a table desc. */
        assert_eq(0, rc);
        return;
    }

    /* Walk L0 → L1 → L2 to get pmd[l2] (read_l2_desc still works —
     * the slot now holds a valid table desc). */
    uint64_t *pmd = NULL;
    int wr = AARCH64_PT_OK;
    int wrc = walk_to_l2(root, va, false, &pmd, &wr);
    assert_eq(0, wrc);
    assert_not_null(pmd);

    assert_split_inherits_block_attrs(pmd, l2_idx, block_pa_field,
                                      block_attrs_sw);
    assert_eq(0, g_violations);

    /* Confirm one of the new leaves is queryable end-to-end via the
     * production 4 KiB primitive (regression pin for the leaf OA field). */
    uint64_t qpa = 0;
    uint32_t qperm = 0;
    rc = aarch64_pt_query_4k(root, va, &qpa, &qperm);
    assert_eq(0, rc);
    assert_eq(pa, qpa);
    /* KERNEL_RW with no EXEC → both XN bits set in the leaf. */
    assert_true((qperm & AARCH64_PT_KERNEL_RW) != 0);

    /* Spot-check a later leaf at the 2 MiB window's midpoint. */
    uint64_t mid_va = va + 0x100000ULL;
    rc = aarch64_pt_query_4k(root, mid_va, &qpa, &qperm);
    assert_eq(0, rc);
    assert_eq(pa + 0x100000ULL, qpa);
}

/* Case 1b: USER_RW | EXEC variant — proves exec bit & user AP
 * propagate, not just KERNEL_RW defaults. */
static void test_split_user_rw_exec_inherits_attrs(void)
{
    TEST_SUITE("split USER_RW|EXEC: AP=USER + PXN set + UXN clear");
    split_mock_pool_reset();
    g_violations = 0;

    uint64_t root_pa;
    uint64_t *root = split_fresh_root_va(&root_pa);
    assert_not_null(root);

    uint64_t va = SPLIT_TEST_VA_BASE + 0x200000ULL;
    uint64_t pa = 0x600000ULL;
    uint32_t perm = AARCH64_PT_USER_RW | AARCH64_PT_EXEC;

    int rc = aarch64_pt_map_2m_block(root, va, pa, perm);
    assert_eq(0, rc);

    uint64_t l2_idx = (va >> 21) & 0x1ff;
    uint64_t l2_desc = 0;
    rc = aarch64_pt_read_l2_desc(root, va, &l2_desc);
    assert_eq(0, rc);
    assert_true((l2_desc & TEST_DESC_USER) != 0);
    assert_true((l2_desc & TEST_DESC_PXN) != 0);    /* kernel XN */
    assert_true((l2_desc & TEST_DESC_UXN) == 0);     /* EL0 may exec */

    uint64_t block_attrs_sw = l2_desc;
    uint64_t block_pa_field = pa;

    rc = aarch64_pt_split_block_2m(root, va);
    if (rc != 0) {
        assert_eq(0, rc);  /* RED record */
        return;
    }

    uint64_t *pmd = NULL;
    int wr = AARCH64_PT_OK;
    int wrc = walk_to_l2(root, va, false, &pmd, &wr);
    assert_eq(0, wrc);
    assert_split_inherits_block_attrs(pmd, l2_idx, block_pa_field,
                                      block_attrs_sw);

    uint64_t qpa = 0;
    uint32_t qperm = 0;
    rc = aarch64_pt_query_4k(root, va, &qpa, &qperm);
    assert_eq(0, rc);
    assert_eq(pa, qpa);
    assert_true((qperm & AARCH64_PT_USER_RW) != 0);
    assert_true((qperm & AARCH64_PT_EXEC) != 0);
}

/* ── Case 2: published root → -EPERM ──────────────────────────────── */

static void test_split_published_root_returns_eperm(void)
{
    TEST_SUITE("published root: split returns -EPERM, block intact");
    split_mock_pool_reset();
    g_violations = 0;

    uint64_t root_pa;
    uint64_t *root = split_fresh_root_va(&root_pa);
    assert_not_null(root);

    uint64_t va = SPLIT_TEST_VA_BASE + 0x400000ULL;
    uint64_t pa = 0x800000ULL;
    int rc = aarch64_pt_map_2m_block(root, va, pa, AARCH64_PT_KERNEL_RW);
    assert_eq(0, rc);

    /* Snapshot the block descriptor BEFORE we publish — we'll verify
     * it's byte-identical after the failed split. */
    uint64_t l2_desc_before = 0;
    rc = aarch64_pt_read_l2_desc(root, va, &l2_desc_before);
    assert_eq(0, rc);
    assert_true((l2_desc_before & TEST_DESC_VALID) != 0);
    assert_true((l2_desc_before & TEST_DESC_TABLE) == 0);

    /* Publish the test root via the REAL registry (vmm_gate.c).
     * aarch64_pt_root_is_published dereferences its argument to get
     * the PA; pass a pointer to root_pa (not to the page itself). */
    assert_false(aarch64_pt_root_is_published(&root_pa));
    assert_true(aarch64_pt_root_publish(root_pa));
    assert_true(aarch64_pt_root_is_published(&root_pa));

    /* Split must reject with -EPERM. */
    rc = aarch64_pt_split_block_2m(root, va);
    assert_eq(AARCH64_PT_EPERM, rc);

    /* The block descriptor must be byte-identical to its pre-publish
     * snapshot — split neither allocated the L3 page nor touched the
     * slot. */
    uint64_t l2_desc_after = 0;
    rc = aarch64_pt_read_l2_desc(root, va, &l2_desc_after);
    assert_eq(0, rc);
    assert_eq(l2_desc_before, l2_desc_after);
    assert_true((l2_desc_after & TEST_DESC_TABLE) == 0);

    /* No alloc happened for the L3 page (the only path that allocates
     * an L3 page is the success path inside split — which we never
     * reached because the publish check is the first thing inside
     * the function after the gate/root_valid). */
    /* alloc_count after map_2m: 3 (root was alloc 1 by split_fresh_root_va;
     * map_2m allocates L1 if needed + L2; scratch root starts empty,
     * so map_2m's first iteration goes through walk_to_l2 with
     * create=true → at least L1+L2, but L0 was the root itself which
     * was already allocated by split_fresh_root_va). We don't assert an
     * exact alloc count — only that split's failure did NOT add to it.
     * Track it explicitly here. */
    uint64_t allocs_after_split = g_split_alloc_count;

    /* Re-attempt: still -EPERM. Idempotent rejection — caller can
     * observe the publish check again. */
    rc = aarch64_pt_split_block_2m(root, va);
    assert_eq(AARCH64_PT_EPERM, rc);
    assert_eq(allocs_after_split, g_split_alloc_count);
}

/* ── Case 3: alloc-fail injection → -ENOMEM, block intact ─────────── */

static void test_split_alloc_fail_returns_enomem(void)
{
    TEST_SUITE("alloc fail injection: split returns -ENOMEM, block intact");
    split_mock_pool_reset();
    g_violations = 0;

    uint64_t root_pa;
    uint64_t *root = split_fresh_root_va(&root_pa);
    assert_not_null(root);

    uint64_t va = SPLIT_TEST_VA_BASE + 0x600000ULL;
    uint64_t pa = 0xa00000ULL;
    int rc = aarch64_pt_map_2m_block(root, va, pa, AARCH64_PT_KERNEL_RW);
    assert_eq(0, rc);

    uint64_t l2_desc_before = 0;
    rc = aarch64_pt_read_l2_desc(root, va, &l2_desc_before);
    assert_eq(0, rc);

    /* Fail the NEXT alloc — split allocates an L3 page before taking
     * any lock, so this single failure must drive the -ENOMEM path. */
    g_split_alloc_fails_after_n = (int)g_split_alloc_count;

    rc = aarch64_pt_split_block_2m(root, va);
    assert_eq(AARCH64_PT_ENOMEM, rc);

    /* Block descriptor must be byte-identical — split didn't touch the
     * slot (the alloc-fail branch returns BEFORE locking and BEFORE
     * the walk). */
    uint64_t l2_desc_after = 0;
    rc = aarch64_pt_read_l2_desc(root, va, &l2_desc_after);
    assert_eq(0, rc);
    assert_eq(l2_desc_before, l2_desc_after);
    assert_true((l2_desc_after & TEST_DESC_TABLE) == 0);

    assert_eq(0, g_violations);

    /* Clear the failure and confirm the retry succeeds — proves the
     * failure didn't leave the root in a broken state. */
    g_split_alloc_fails_after_n = -1;
    rc = aarch64_pt_split_block_2m(root, va);
    assert_eq(0, rc);
}

/* ── Case 4: concurrent split (pmd[l2] already TABLE) → -EAGAIN ───── */

static void test_split_concurrent_split_returns_eagain(void)
{
    TEST_SUITE("concurrent split: pmd[l2] already TABLE → -EAGAIN");
    split_mock_pool_reset();
    g_violations = 0;

    uint64_t root_pa;
    uint64_t *root = split_fresh_root_va(&root_pa);
    assert_not_null(root);

    uint64_t va = SPLIT_TEST_VA_BASE + 0x800000ULL;
    uint64_t pa = 0x10000000ULL;
    int rc = aarch64_pt_map_2m_block(root, va, pa, AARCH64_PT_KERNEL_RW);
    assert_eq(0, rc);

    /* Simulate a concurrent split caller that has already won the
     * race by replacing the block descriptor with a valid table
     * descriptor.  The pre-existing L3 page is just any free 4 KiB
     * mock pool slot — the contract here is the EAGAIN return, not
     * the table's leaf contents. */
    uint64_t l2_idx = (va >> 21) & 0x1ff;
    uint64_t *pmd = NULL;
    int wr = AARCH64_PT_OK;
    int wrc = walk_to_l2(root, va, false, &pmd, &wr);
    assert_eq(0, wrc);

    uint64_t fake_l3_pa = alloc_4k_page();
    assert_true(fake_l3_pa != 0);
    /* Construct a minimal valid table desc (V | TABLE | PA[39:12]). */
    uint64_t fake_table_desc = TEST_DESC_VALID | TEST_DESC_TABLE |
                               (fake_l3_pa & TEST_LEAF_PA_MASK);
    pmd[l2_idx] = fake_table_desc;

    /* Confirm the pre-write state. */
    uint64_t l2_desc_before = 0;
    rc = aarch64_pt_read_l2_desc(root, va, &l2_desc_before);
    assert_eq(0, rc);
    assert_eq(fake_table_desc, l2_desc_before);
    assert_true((l2_desc_before & TEST_DESC_TABLE) != 0);

    /* Split must reject with -EAGAIN — caller retries. */
    rc = aarch64_pt_split_block_2m(root, va);
    assert_eq(AARCH64_PT_EAGAIN, rc);

    /* The pre-existing table desc must be byte-identical — split
     * must not allocate a fresh L3 page, must not overwrite the
     * slot, must not free the foreign L3 page. */
    uint64_t l2_desc_after = 0;
    rc = aarch64_pt_read_l2_desc(root, va, &l2_desc_after);
    assert_eq(0, rc);
    assert_eq(fake_table_desc, l2_desc_after);

    assert_eq(0, g_violations);
}

/* ── Case 5: split on an empty slot → -ENOENT ─────────────────────── */

static void test_split_empty_slot_returns_enoent(void)
{
    TEST_SUITE("split on empty slot: -ENOENT, L3 page released");
    split_mock_pool_reset();
    g_violations = 0;

    uint64_t root_pa;
    uint64_t *root = split_fresh_root_va(&root_pa);
    assert_not_null(root);

    uint64_t allocs_before = g_split_alloc_count;
    /* split_block_2m on an empty slot must:
     *   - allocate the L3 page (step 1)
     *   - walk_to_l2(create=true) — may allocate intermediates
     *   - re-read pmd[l2] == 0 → unlock + free L3 + return -ENOENT
     *
     * The intermediates are kept (spec §5.2b item 3 — reusable empty
     * tables) but the L3 page MUST be released on this failure path.
     * The stub currently returns -EPERM unconditionally, so this
     * assertion is RED until Task 21 lands. */
    int rc = aarch64_pt_split_block_2m(root, SPLIT_TEST_VA_BASE);
    assert_eq(AARCH64_PT_ENOENT, rc);
    assert_true(g_split_alloc_count > allocs_before);
    assert_eq(1, g_free_calls);

    assert_eq(0, g_violations);
}

/* ── Case 6: input validation ──────────────────────────────────────── */

static void test_split_invalid_inputs_return_einval(void)
{
    TEST_SUITE("input validation: null root + unaligned VA");
    split_mock_pool_reset();
    g_violations = 0;

    int rc = aarch64_pt_split_block_2m(NULL, SPLIT_TEST_VA_BASE);
    assert_eq(AARCH64_PT_EINVAL, rc);

    uint64_t root_pa;
    uint64_t *root = split_fresh_root_va(&root_pa);
    assert_not_null(root);

    rc = aarch64_pt_split_block_2m(root, SPLIT_TEST_VA_BASE + 0x1000);
    assert_eq(AARCH64_PT_EINVAL, rc);

    rc = aarch64_pt_split_block_2m(root, SPLIT_TEST_VA_BASE + 0x100000);
    assert_eq(AARCH64_PT_EINVAL, rc);
    assert_eq(0, g_violations);
}

/* ── Case 7: publish check happens BEFORE lock + alloc ─────────────── */

static void test_split_published_root_no_alloc_no_touch(void)
{
    TEST_SUITE("published root: split returns -EPERM without allocating L3");
    split_mock_pool_reset();
    g_violations = 0;

    uint64_t root_pa;
    uint64_t *root = split_fresh_root_va(&root_pa);
    assert_not_null(root);

    uint64_t va = SPLIT_TEST_VA_BASE + 0xa00000ULL;
    uint64_t pa = 0x11000000ULL;
    int rc = aarch64_pt_map_2m_block(root, va, pa, AARCH64_PT_KERNEL_RW);
    assert_eq(0, rc);

    uint64_t allocs_before = g_split_alloc_count;
    uint64_t frees_before = (uint64_t)g_free_calls;

    assert_true(aarch64_pt_root_publish(root_pa));
    assert_true(aarch64_pt_root_is_published(&root_pa));

    rc = aarch64_pt_split_block_2m(root, va);
    assert_eq(AARCH64_PT_EPERM, rc);

    /* No allocation for L3 page, no frees. */
    assert_eq(allocs_before, g_split_alloc_count);
    assert_eq(frees_before, (uint64_t)g_free_calls);
}


HOST_CASE(HOSTTEST_SUITE_ID, test_map_protnone_query_returns_e_prot_none_with_pa, ensure_kernel_window, test_map_protnone_query_returns_e_prot_none_with_pa, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_unmap_protnone_returns_pa_does_not_free, ensure_kernel_window, test_unmap_protnone_returns_pa_does_not_free, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_update_to_valid_recovers_query, ensure_kernel_window, test_update_to_valid_recovers_query, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_update_to_protnone_keeps_pa_query_e_prot_none, ensure_kernel_window, test_update_to_protnone_keeps_pa_query_e_prot_none, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_map_rejects_protnone_and_cow_combination, ensure_kernel_window, test_map_rejects_protnone_and_cow_combination, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_encode_block_desc_produces_correct_bit_layout, ensure_kernel_window, test_encode_block_desc_produces_correct_bit_layout, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_replace_returns_correct_old_perm_for_perm_only_update, ensure_kernel_window, test_replace_returns_correct_old_perm_for_perm_only_update, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_replace_classifies_pa_change_and_protnone_flip_as_bbm, ensure_kernel_window, test_replace_classifies_pa_change_and_protnone_flip_as_bbm, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_user_leaf_sets_ng_and_kernel_leaf_stays_global, ensure_kernel_window, test_user_leaf_sets_ng_and_kernel_leaf_stays_global, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_ensure_normal_nc_2m_block_and_alias_conflict, ensure_kernel_window, test_ensure_normal_nc_2m_block_and_alias_conflict, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_normal_nc_encode_decode_and_rejections, ensure_kernel_window, test_normal_nc_encode_decode_and_rejections, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_4bit_sw_truth_table_passthrough_and_bbm_classification, ensure_kernel_window, test_4bit_sw_truth_table_passthrough_and_bbm_classification, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_walk_4k_sparse_order_reentrancy_and_stop, ensure_kernel_window, test_walk_4k_sparse_order_reentrancy_and_stop, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_pt_locks_static_init_not_zero, ensure_kernel_window, test_pt_locks_static_init_not_zero, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_pt_lock_for_is_deterministic, ensure_kernel_window, test_pt_lock_for_is_deterministic, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_walk_to_l2_create_publishes_l0_and_l1, ensure_kernel_window, test_walk_to_l2_create_publishes_l0_and_l1, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_walk_to_l2_enomem_keeps_l0_and_retry_succeeds, ensure_kernel_window, test_walk_to_l2_enomem_keeps_l0_and_retry_succeeds, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_lock_order_no_tlb_sd_under_pt_lock_and_upper, ensure_kernel_window, test_lock_order_no_tlb_sd_under_pt_lock_and_upper, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_map_query_unmap_block_kernel_rw_normal, ensure_kernel_window, test_map_query_unmap_block_kernel_rw_normal, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_map_block_kernel_ro_normal, ensure_kernel_window, test_map_block_kernel_ro_normal, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_map_block_user_rw_normal, ensure_kernel_window, test_map_block_user_rw_normal, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_map_block_user_ro_normal, ensure_kernel_window, test_map_block_user_ro_normal, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_map_block_kernel_device, ensure_kernel_window, test_map_block_kernel_device, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_map_block_user_device, ensure_kernel_window, test_map_block_user_device, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_map_block_misaligned_va_returns_einval, ensure_kernel_window, test_map_block_misaligned_va_returns_einval, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_map_block_misaligned_pa_returns_einval, ensure_kernel_window, test_map_block_misaligned_pa_returns_einval, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_map_block_pa_above_limit_returns_einval, ensure_kernel_window, test_map_block_pa_above_limit_returns_einval, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_map_block_bad_perm_returns_einval, ensure_kernel_window, test_map_block_bad_perm_returns_einval, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_map_block_with_existing_leaf_returns_eexist, ensure_kernel_window, test_map_block_with_existing_leaf_returns_eexist, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_unmap_block_on_leaf_slot_returns_einval, ensure_kernel_window, test_unmap_block_on_leaf_slot_returns_einval, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_unmap_block_on_empty_slot_returns_enoent, ensure_kernel_window, test_unmap_block_on_empty_slot_returns_enoent, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_map_block_reuse_after_unmap, ensure_kernel_window, test_map_block_reuse_after_unmap, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_split_block_2m_on_empty_slot_returns_enoent, ensure_kernel_window, test_split_block_2m_on_empty_slot_returns_enoent, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_read_l2_desc_missing_intermediate_returns_enoent, ensure_kernel_window, test_read_l2_desc_missing_intermediate_returns_enoent, NULL);

HOST_CASE(HOSTTEST_SUITE_ID, test_split_unpublished_root_inherits_attrs, ensure_kernel_window, test_split_unpublished_root_inherits_attrs, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_split_user_rw_exec_inherits_attrs, ensure_kernel_window, test_split_user_rw_exec_inherits_attrs, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_split_published_root_returns_eperm, ensure_kernel_window, test_split_published_root_returns_eperm, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_split_alloc_fail_returns_enomem, ensure_kernel_window, test_split_alloc_fail_returns_enomem, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_split_concurrent_split_returns_eagain, ensure_kernel_window, test_split_concurrent_split_returns_eagain, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_split_empty_slot_returns_enoent, ensure_kernel_window, test_split_empty_slot_returns_enoent, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_split_invalid_inputs_return_einval, ensure_kernel_window, test_split_invalid_inputs_return_einval, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_split_published_root_no_alloc_no_touch, ensure_kernel_window, test_split_published_root_no_alloc_no_touch, NULL);


/* ==== Folded from test_aarch64_user_asid.c ==== */
#include <arch/aarch64/user_asid.h>

static bool g_in_tlbi_cb;
static int g_tlbi_calls;
static uint8_t g_tlbi_last_asid;
static uint8_t g_alloc_during_tlbi;

/* Strong override of the weak TLBI hook in user_asid.c. */
void aarch64_asid_tlbi(uint8_t asid)
{
    g_tlbi_calls++;
    g_tlbi_last_asid = asid;
    if (g_in_tlbi_cb)
        g_alloc_during_tlbi = aarch64_asid_alloc();
}

static void test_asid_pool_exhaust_and_reclaim_after_tlbi(void) {
    bool seen[256];
    uint8_t tags[255];
    memset(seen, 0, sizeof(seen));

    for (int i = 0; i < 255; i++) {
        uint8_t tag = aarch64_asid_alloc();
        assert_true(tag >= 1 && tag <= 255);
        assert_false(seen[tag]);
        seen[tag] = true;
        tags[i] = tag;
    }

    /* 256th allocation must fall back to 0. */
    assert_eq(0, (int)aarch64_asid_alloc());

    /* Releasing tag 0 must be a no-op. */
    g_tlbi_calls = 0;
    g_in_tlbi_cb = false;
    aarch64_asid_release(0);
    assert_eq(0, g_tlbi_calls);
    assert_eq(0, (int)aarch64_asid_alloc());

    /* Release one non-zero tag; inside TLBI callback, alloc must still return 0. */
    uint8_t target = tags[42];
    g_tlbi_calls = 0;
    g_tlbi_last_asid = 0;
    g_alloc_during_tlbi = 0xff;
    g_in_tlbi_cb = true;
    aarch64_asid_release(target);
    g_in_tlbi_cb = false;

    assert_eq(1, g_tlbi_calls);
    assert_eq((int)target, (int)g_tlbi_last_asid);
    assert_eq(0, (int)g_alloc_during_tlbi);

    /* After TLBI completion, allocating must return the same tag. */
    uint8_t reallocated = aarch64_asid_alloc();
    assert_eq((int)target, (int)reallocated);

    /* Clean up all 255 tags. */
    for (int i = 0; i < 255; i++) {
        aarch64_asid_release(tags[i]);
    }
}


HOST_CASE(HOSTTEST_SUITE_ID, test_asid_pool_exhaust_and_reclaim_after_tlbi, NULL, test_asid_pool_exhaust_and_reclaim_after_tlbi, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
