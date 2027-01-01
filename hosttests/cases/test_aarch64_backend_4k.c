/* @os01-test
 * id: test_aarch64_backend_4k
 * layer: host
 * subsystem: memory
 * timing: strict
 * tier: nightly
 * link: aarch64-backend-4k
 * scenarios: [memory.aarch64.backend_4k]
 */
/*
 * hosttests/cases/test_aarch64_backend_4k.c — aarch64 M3.3 Task 18
 * RED test: arch_vmm_* backend 12-legal + 4-reject combo matrix
 * (spec §4.2 / §4.4.4).
 *
 * The brief enumerates 12 legal VM_* combos across leaf (4 KiB) and
 * block (2 MiB) paths plus 4 reject combos (VM_NOCACHE without
 * VM_NO_EXEC).  This test drives the FULL arch_vmm_* API (the
 * semantic layer) — not the bare aarch64_pt_* primitives — so it
 * links the REAL kernel/arch/aarch64/memory/vmm_backend.c alongside
 * page_table.c.  Each combo:
 *
 *   - pre-conditions: kernel_map pinned to a fresh test root.
 *   - calls arch_vmm_map_4k_new (leaf combos 1-4, 9-10) or
 *     arch_vmm_map_2m (block combos 5-8, 11-12).
 *   - asserts the post-condition via arch_vmm_query_4k (semantic
 *     state) and aarch64_pt_read_l2_desc (raw descriptor bits for
 *     the block descriptor pin: V=1, bit1=0, OA, AP, SH, AttrIndx).
 *   - asserts the 4 reject combos return -EINVAL via either API.
 *
 * Link strategy mirrors the existing aarch64 page_table tests:
 *   - Real page_table.c + vmm_backend.c compile against host mocks.
 *   - aarch64_read_ttbr1 returns 0 (not active).
 *   - alloc_4k_page / free_4k_page are heap-backed pool.
 *   - vmm_gate_check is a no-op (pre-SMP gate is implicit on host).
 *
 * The kernel_map global is defined in vmm_backend.c; the test TU
 * assigns it directly (same pattern test_x86_vmm_backend.c uses for
 * its pinned pgdir).
 *
 * NOTE on software-bit round-trip (case 4 in the brief): the test
 * uses arch_vmm_query_4k (the semantic layer) to verify that
 * arch_vmm_update_4k flips PROTNONE → VALID and back.  This is
 * reasserted by the existing test_aarch64_pt_software_bits.c at the
 * primitive layer; here we cover the same round-trip via the
 * backend so a regression in vmm_backend.c's perm_to_vm / vm_to_sw
 * also surfaces.
 */

#include "test_framework.h"

#include <errno.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <setjmp.h>
#include <sys/mman.h>

#include <arch/mmu.h>
#include <arch/spinlock.h>
#include <arch/aarch64/page_table.h>
#include <arch/aarch64/vmm_backend.h>
#include <memory/vmm.h>
#include <memory/user_stack.h>
#include <arch/aarch64/user_vm_leaf.h>

#ifndef OS01_KERNEL_SRC
#error "Define OS01_KERNEL_SRC to the kernel source root (-DOS01_KERNEL_SRC=...)"
#endif

/* ── Mock PMM pool (host heap-backed, mmap'd into the kernel window) ──
 * Each test calls fresh_root_and_set_kernel_map() which allocates a
 * root page + sets kernel_map to its direct-map pointer.  16 slots
 * is enough for the 12-combo + reject matrices with a fresh root per
 * test (each combo map+unmap leaves the slot empty for reuse). */
#define MOCK_PA_BASE       0x10000ULL
#define MOCK_PA_STRIDE     0x1000ULL
#define MOCK_POOL_SIZE     16
static uint64_t g_pool_pa[MOCK_POOL_SIZE];
static uint64_t g_next_alloc_idx;
static int      g_free_calls;

static void mock_pool_reset(void)
{
    g_next_alloc_idx = 0;
    g_free_calls = 0;
    for (int i = 0; i < MOCK_POOL_SIZE; i++) g_pool_pa[i] = 0;
}

/* ── Mocks for the symbols page_table.c + vmm_backend.c reference ── */
uint64_t aarch64_read_ttbr1(void) { return 0; }

/* Production vmm_gate.c is too heavy for the host harness (pulls in
 * percpu_data[] + dtb_cpu_count()); stub it directly. */
void vmm_gate_check(void) { (void)0; }
/* page_table.c calls aarch64_pt_root_is_published() inside the new
 * split_block_2m path (Task 21).  These tests do NOT link the REAL
 * vmm_gate.c (it would pull in percpu_data[] / dtb_cpu_count() mocks
 * they do not need), so we stub it directly.  Returning false means
 * split always proceeds to the unpublished-root branch — same
 * behaviour the production code has on a freshly-allocated scratch
 * root.  Tests that need the published branch flip g_mock_root_published
 * (and must reset it before returning). */
static int g_mock_root_published;
bool aarch64_pt_root_is_published(const uint64_t *root)
{
    (void)root;
    return g_mock_root_published != 0;
}

/* The weak vmm_gate_violation() default in vmm_gate.c spins forever;
 * the host harness overrides it with a longjmp capture so a
 * violation fails the test instead of hanging. */
static int g_violation_count;
static const char *g_violation_reason;
static int g_catch_violation;
static jmp_buf g_violation_jmp;

void vmm_gate_violation(const char *reason)
{
    g_violation_count++;
    g_violation_reason = reason;
    if (g_catch_violation)
        longjmp(g_violation_jmp, 1);
}

/* --wrap=aarch64_pt_replace_4k fault injector for COW replace tests */
extern int __real_aarch64_pt_replace_4k(uint64_t *pgdir, uint64_t virt,
                                        uint64_t new_pa, uint32_t new_perm,
                                        uint64_t new_sw, uint64_t *prev_pa,
                                        uint32_t *prev_perm, uint64_t *prev_sw);
static int g_replace_prewrite_rc;
static int g_replace_tamper_postwrite;

int __wrap_aarch64_pt_replace_4k(uint64_t *pgdir, uint64_t virt,
                                 uint64_t new_pa, uint32_t new_perm,
                                 uint64_t new_sw, uint64_t *prev_pa,
                                 uint32_t *prev_perm, uint64_t *prev_sw)
{
    if (g_replace_prewrite_rc != 0)
        return g_replace_prewrite_rc;
    int rc = __real_aarch64_pt_replace_4k(pgdir, virt, new_pa, new_perm,
                                          new_sw, prev_pa, prev_perm, prev_sw);
    if (rc == AARCH64_PT_OK && g_replace_tamper_postwrite) {
        if (prev_perm)
            *prev_perm = AARCH64_PT_USER_RW;
    }
    return rc;
}

/* arch_vmm_init() calls aarch64_pt_root_publish() from vmm_gate.c;
 * we never invoke arch_vmm_init in this test (the test TU sets
 * kernel_map directly), but the symbol must resolve at link time. */
bool aarch64_pt_root_publish(uint64_t root_pa)
{
    (void)root_pa;
    return true;
}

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

/* ── Test helpers ────────────────────────────────────────────────
 * Each test allocates a fresh root from the mock pool, mmaps the
 * kernel-half window for direct-mapped access, then sets kernel_map
 * to the new root.  The test teardown restores kernel_map to NULL so
 * subsequent tests start clean. */
#define TEST_VA_BASE 0xffff800000200000ULL

static uint64_t *fresh_root_and_set_kernel_map(uint64_t *out_pa)
{
    uint64_t pa = alloc_4k_page();
    if (pa == 0) return NULL;
    uint64_t *va = (uint64_t *)(uintptr_t)(pa + ARCH_PAGE_OFFSET);
    memset(va, 0, MOCK_PA_STRIDE);
    kernel_map = va;
    if (out_pa) *out_pa = pa;
    return va;
}

/* Descriptor bit constants (mirror page_table.c's local copies). */
#define TEST_DESC_VALID UINT64_C(0x001)
#define TEST_DESC_TABLE UINT64_C(0x002)
#define TEST_DESC_AF    UINT64_C(0x400)
#define TEST_DESC_PXN   UINT64_C(0x20000000000000)
#define TEST_DESC_UXN   UINT64_C(0x40000000000000)
#define TEST_DESC_USER  UINT64_C(0x040)
#define TEST_DESC_RO    UINT64_C(0x080)
#define TEST_DESC_SH_IS UINT64_C(0x300)
#define TEST_DESC_SH_NS UINT64_C(0x000)
#define TEST_DESC_ATTR_NORMAL UINT64_C(0x004)
#define TEST_BLOCK_OA_MASK    UINT64_C(0xffffffe00000)

/* ── Tests ────────────────────────────────────────────────────────── */

/* Cases 1, 2, 3, 4: leaf Normal combinations (4 KiB path).
 *
 * Brief mapping:
 *   1: VM_KERNEL_RW       → arch_vmm_map_4k_new → leaf Normal K RW
 *   2: VM_KERNEL_RO       → leaf Normal K RO
 *   3: VM_USER_RW         → leaf Normal U RW
 *   4: VM_USER_RO         → leaf Normal U RO
 *
 * Each combo: map → query back with VM_PRESENT and the expected
 * access bits → -EEXIST on a duplicate map (existing slot is
 * occupied, including the VM_PRESENT bit) → cleanup with unmap_4k.
 */
TEST_FUNC(test_backend_4k_kernel_rw_normal)
{
    /* Combo 1 — VM_KERNEL_RW. */
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_and_set_kernel_map(&root_pa);
    assert_not_null(root);

    uint64_t pa = 0x5000ULL;
    int rc = arch_vmm_map_4k_new(root, pa, TEST_VA_BASE, VM_KERNEL_RW);
    assert_eq(0, rc);

    uint64_t qpa = 0;
    uint32_t qvm = 0;
    rc = arch_vmm_query_4k(root, TEST_VA_BASE, &qpa, &qvm);
    assert_eq(0, rc);
    assert_eq(pa, qpa);
    assert_true((qvm & VM_PRESENT) != 0);
    assert_true((qvm & VM_WRITE)   != 0);
    assert_true((qvm & VM_USER)    == 0);
    assert_true((qvm & VM_NO_EXEC) == 0);   /* RW without NO_EXEC → executable */

    /* Duplicate map → -EEXIST (any occupied slot, per Task 16 contract).
     * The backend normalizes AARCH64_PT_EEXIST → Linux -EEXIST per
     * spec §4.2 (Task 19 Fix round 1). */
    rc = arch_vmm_map_4k_new(root, pa + 0x1000, TEST_VA_BASE, VM_KERNEL_RW);
    assert_eq(-EEXIST, rc);

    /* Unmap and re-query → -ENOENT (Linux sentinel per spec §4.3;
     * backend normalizes AARCH64_PT_ENOENT → -ENOENT). */
    rc = arch_vmm_unmap_4k(root, TEST_VA_BASE, NULL, NULL);
    assert_eq(0, rc);
    rc = arch_vmm_query_4k(root, TEST_VA_BASE, &qpa, &qvm);
    assert_eq(-ENOENT, rc);
}

TEST_FUNC(test_backend_4k_kernel_ro_normal)
{
    /* Combo 2 — VM_KERNEL_RO. */
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_and_set_kernel_map(&root_pa);
    assert_not_null(root);

    int rc = arch_vmm_map_4k_new(root, 0x6000ULL, TEST_VA_BASE, VM_KERNEL_RO);
    assert_eq(0, rc);

    uint64_t qpa = 0;
    uint32_t qvm = 0;
    rc = arch_vmm_query_4k(root, TEST_VA_BASE, &qpa, &qvm);
    assert_eq(0, rc);
    assert_true((qvm & VM_PRESENT) != 0);
    assert_true((qvm & VM_WRITE)   == 0);   /* RO */
    assert_true((qvm & VM_USER)    == 0);
}

TEST_FUNC(test_backend_4k_user_rw_normal)
{
    /* Combo 3 — VM_USER_RW. */
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_and_set_kernel_map(&root_pa);
    assert_not_null(root);

    int rc = arch_vmm_map_4k_new(root, 0x7000ULL, TEST_VA_BASE, VM_USER_RW);
    assert_eq(0, rc);

    uint32_t qvm = 0;
    rc = arch_vmm_query_4k(root, TEST_VA_BASE, NULL, &qvm);
    assert_eq(0, rc);
    assert_true((qvm & VM_PRESENT) != 0);
    assert_true((qvm & VM_WRITE)   != 0);
    assert_true((qvm & VM_USER)    != 0);
}

TEST_FUNC(test_backend_4k_user_ro_normal)
{
    /* Combo 4 — VM_USER_RO. */
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_and_set_kernel_map(&root_pa);
    assert_not_null(root);

    int rc = arch_vmm_map_4k_new(root, 0x8000ULL, TEST_VA_BASE, VM_USER_RO);
    assert_eq(0, rc);

    uint32_t qvm = 0;
    rc = arch_vmm_query_4k(root, TEST_VA_BASE, NULL, &qvm);
    assert_eq(0, rc);
    assert_true((qvm & VM_PRESENT) != 0);
    assert_true((qvm & VM_WRITE)   == 0);
    assert_true((qvm & VM_USER)    != 0);
}

/* Cases 9, 10: leaf Device combinations (4 KiB path). */
TEST_FUNC(test_backend_4k_kernel_device)
{
    /* Combo 9 — VM_DEVICE (K RW device). */
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_and_set_kernel_map(&root_pa);
    assert_not_null(root);

    int rc = arch_vmm_map_4k_new(root, 0x9000ULL, TEST_VA_BASE, VM_DEVICE);
    assert_eq(0, rc);

    uint32_t qvm = 0;
    rc = arch_vmm_query_4k(root, TEST_VA_BASE, NULL, &qvm);
    assert_eq(0, rc);
    assert_true((qvm & VM_PRESENT)  != 0);
    assert_true((qvm & VM_WRITE)    != 0);
    assert_true((qvm & VM_USER)     == 0);
    assert_true((qvm & VM_NOCACHE)  != 0);
    assert_true((qvm & VM_NO_EXEC)  != 0);   /* Device always NX */
}

TEST_FUNC(test_backend_4k_user_device)
{
    /* Combo 10 — VM_DEVICE | VM_USER. */
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_and_set_kernel_map(&root_pa);
    assert_not_null(root);

    int rc = arch_vmm_map_4k_new(root, 0xa000ULL, TEST_VA_BASE,
                                 VM_DEVICE | VM_USER);
    assert_eq(0, rc);

    uint32_t qvm = 0;
    rc = arch_vmm_query_4k(root, TEST_VA_BASE, NULL, &qvm);
    assert_eq(0, rc);
    assert_true((qvm & VM_PRESENT)  != 0);
    assert_true((qvm & VM_USER)     != 0);
    assert_true((qvm & VM_NOCACHE)  != 0);
    assert_true((qvm & VM_NO_EXEC)  != 0);
}

/* Cases 5-8, 11-12: block combinations (2 MiB path).  Each calls
 * arch_vmm_map_2m (the backend equivalent of `map_2m_block`), then
 * aarch64_pt_read_l2_desc to verify the descriptor is a block. */
TEST_FUNC(test_backend_2m_kernel_rw_normal)
{
    /* Combo 5 — VM_KERNEL_RW | VM_HUGE. */
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_and_set_kernel_map(&root_pa);
    assert_not_null(root);

    uint64_t pa = 0x400000ULL;
    int rc = arch_vmm_map_2m(root, pa, TEST_VA_BASE,
                             VM_KERNEL_RW | VM_HUGE);
    assert_eq(0, rc);

    uint64_t desc = 0;
    rc = aarch64_pt_read_l2_desc(root, TEST_VA_BASE, &desc);
    assert_eq(0, rc);
    assert_true((desc & TEST_DESC_VALID) != 0);
    assert_true((desc & TEST_DESC_TABLE) == 0);  /* block */
    assert_eq(pa, desc & TEST_BLOCK_OA_MASK);
    /* VM_KERNEL_RW (no VM_NO_EXEC) → EXEC bit set in perm → kernel
     * may execute → PXN cleared (UXN stays set; irrelevant for
     * kernel CS but the bit is still asserted). */
    assert_true((desc & TEST_DESC_PXN) == 0);
    assert_true((desc & TEST_DESC_UXN) != 0);
    assert_eq(TEST_DESC_SH_IS, desc & TEST_DESC_SH_IS);
    assert_eq(TEST_DESC_ATTR_NORMAL, desc & TEST_DESC_ATTR_NORMAL);

    /* Cleanup. */
    uint64_t got_pa = 0;
    rc = arch_vmm_unmap_2m(root, TEST_VA_BASE, &got_pa);
    assert_eq(0, rc);
    assert_eq(pa, got_pa);
}

TEST_FUNC(test_backend_2m_kernel_ro_normal)
{
    /* Combo 6 — VM_KERNEL_RO | VM_HUGE. */
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_and_set_kernel_map(&root_pa);
    assert_not_null(root);

    int rc = arch_vmm_map_2m(root, 0x600000ULL, TEST_VA_BASE,
                             VM_KERNEL_RO | VM_HUGE);
    assert_eq(0, rc);

    uint64_t desc = 0;
    rc = aarch64_pt_read_l2_desc(root, TEST_VA_BASE, &desc);
    assert_eq(0, rc);
    assert_true((desc & TEST_DESC_TABLE) == 0);
    bool is_user = (desc & TEST_DESC_USER) != 0;
    bool is_ro   = (desc & TEST_DESC_RO)   != 0;
    assert_false(is_user);
    assert_true(is_ro);

    rc = arch_vmm_unmap_2m(root, TEST_VA_BASE, NULL);
    assert_eq(0, rc);
}

TEST_FUNC(test_backend_2m_user_rw_normal)
{
    /* Combo 7 — VM_USER_RW | VM_HUGE. */
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_and_set_kernel_map(&root_pa);
    assert_not_null(root);

    int rc = arch_vmm_map_2m(root, 0x800000ULL, TEST_VA_BASE,
                             VM_USER_RW | VM_HUGE);
    assert_eq(0, rc);

    uint64_t desc = 0;
    rc = aarch64_pt_read_l2_desc(root, TEST_VA_BASE, &desc);
    assert_eq(0, rc);
    assert_true((desc & TEST_DESC_TABLE) == 0);
    bool is_user = (desc & TEST_DESC_USER) != 0;
    assert_true(is_user);
    assert_true((desc & TEST_DESC_PXN) != 0);   /* K never executes user */
    assert_true((desc & TEST_DESC_UXN) == 0);   /* EL0 may execute */

    rc = arch_vmm_unmap_2m(root, TEST_VA_BASE, NULL);
    assert_eq(0, rc);
}

TEST_FUNC(test_backend_2m_user_ro_normal)
{
    /* Combo 8 — VM_USER_RO | VM_HUGE. */
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_and_set_kernel_map(&root_pa);
    assert_not_null(root);

    int rc = arch_vmm_map_2m(root, 0xa00000ULL, TEST_VA_BASE,
                             VM_USER_RO | VM_HUGE);
    assert_eq(0, rc);

    uint64_t desc = 0;
    rc = aarch64_pt_read_l2_desc(root, TEST_VA_BASE, &desc);
    assert_eq(0, rc);
    bool is_user = (desc & TEST_DESC_USER) != 0;
    bool is_ro   = (desc & TEST_DESC_RO)   != 0;
    assert_true(is_user);
    assert_true(is_ro);

    rc = arch_vmm_unmap_2m(root, TEST_VA_BASE, NULL);
    assert_eq(0, rc);
}

TEST_FUNC(test_backend_2m_kernel_device)
{
    /* Combo 11 — VM_DEVICE | VM_HUGE. */
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_and_set_kernel_map(&root_pa);
    assert_not_null(root);

    uint64_t pa = 0x10000000ULL;       /* device window */
    int rc = arch_vmm_map_2m(root, pa, TEST_VA_BASE,
                             VM_DEVICE | VM_HUGE);
    assert_eq(0, rc);

    uint64_t desc = 0;
    rc = aarch64_pt_read_l2_desc(root, TEST_VA_BASE, &desc);
    assert_eq(0, rc);
    assert_true((desc & TEST_DESC_TABLE) == 0);
    assert_true((desc & TEST_DESC_PXN) != 0);
    assert_true((desc & TEST_DESC_UXN) != 0);
    assert_eq(TEST_DESC_SH_NS, desc & TEST_DESC_SH_IS);
    assert_eq(0, desc & TEST_DESC_ATTR_NORMAL);  /* Device AttrIdx = 0 */

    uint64_t got_pa = 0;
    rc = arch_vmm_unmap_2m(root, TEST_VA_BASE, &got_pa);
    assert_eq(0, rc);
    assert_eq(pa, got_pa);
}

TEST_FUNC(test_backend_2m_user_device)
{
    /* Combo 12 — VM_DEVICE | VM_USER | VM_HUGE. */
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_and_set_kernel_map(&root_pa);
    assert_not_null(root);

    int rc = arch_vmm_map_2m(root, 0x11000000ULL, TEST_VA_BASE,
                             VM_DEVICE | VM_USER | VM_HUGE);
    assert_eq(0, rc);

    uint64_t desc = 0;
    rc = aarch64_pt_read_l2_desc(root, TEST_VA_BASE, &desc);
    assert_eq(0, rc);
    bool is_user = (desc & TEST_DESC_USER) != 0;
    assert_true(is_user);
    assert_true((desc & TEST_DESC_PXN) != 0);
    assert_true((desc & TEST_DESC_UXN) != 0);

    rc = arch_vmm_unmap_2m(root, TEST_VA_BASE, NULL);
    assert_eq(0, rc);
}

/* Cases R1-R4: reject combos (NOCACHE without NO_EXEC → -EINVAL
 * via either API). */
TEST_FUNC(test_backend_rejects_nocache_without_noexec_leaf)
{
    /* R1: K RW missing NO_EXEC — use leaf API. */
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_and_set_kernel_map(&root_pa);
    assert_not_null(root);

    int rc = arch_vmm_map_4k_new(root, 0x5000ULL, TEST_VA_BASE,
                                 VM_PRESENT | VM_WRITE | VM_NOCACHE);
    assert_eq(-EINVAL, rc);
}

TEST_FUNC(test_backend_rejects_nocache_without_noexec_block)
{
    /* R1 again, but via the block API.  Same EINVAL. */
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_and_set_kernel_map(&root_pa);
    assert_not_null(root);

    int rc = arch_vmm_map_2m(root, 0x400000ULL, TEST_VA_BASE,
                             VM_PRESENT | VM_WRITE | VM_NOCACHE | VM_HUGE);
    assert_eq(-EINVAL, rc);
}

TEST_FUNC(test_backend_rejects_all_four_reject_combos)
{
    /* R1-R4 (VM_NOCACHE & ~VM_NO_EXEC across RO/RW × USER/KERNEL)
     * via the leaf path.  Block-path equivalents already covered
     * by the previous test + the combo matrix. */
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_and_set_kernel_map(&root_pa);
    assert_not_null(root);

    /* R1: K RW NOCACHE missing NO_EXEC. */
    int rc = arch_vmm_map_4k_new(root, 0x5000ULL, TEST_VA_BASE,
                                 VM_PRESENT | VM_WRITE | VM_NOCACHE);
    assert_eq(-EINVAL, rc);

    /* R2: K RO NOCACHE missing NO_EXEC. */
    rc = arch_vmm_map_4k_new(root, 0x6000ULL, TEST_VA_BASE,
                             VM_PRESENT | VM_NOCACHE);
    assert_eq(-EINVAL, rc);

    /* R3: U RW NOCACHE missing NO_EXEC. */
    rc = arch_vmm_map_4k_new(root, 0x7000ULL, TEST_VA_BASE,
                             VM_PRESENT | VM_WRITE | VM_USER | VM_NOCACHE);
    assert_eq(-EINVAL, rc);

    /* R4: U RO NOCACHE missing NO_EXEC. */
    rc = arch_vmm_map_4k_new(root, 0x8000ULL, TEST_VA_BASE,
                             VM_PRESENT | VM_USER | VM_NOCACHE);
    assert_eq(-EINVAL, rc);
}

/* Case: software-bit round-trip via the backend.  Map with
 * VM_PROTNONE (PRESENT must be clear — PROTNONE without PRESENT is
 * the only legal "invalid but holds PA" state per spec §4.2) →
 * query returns -EPROT_NONE with the stashed PA in phys_out.  Then
 * update_4k back to a plain VALID mapping → query returns 0. */
TEST_FUNC(test_backend_software_bit_roundtrip)
{
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_and_set_kernel_map(&root_pa);
    assert_not_null(root);

    uint64_t pa = 0xb000ULL;
    int rc = arch_vmm_map_4k_new(root, pa, TEST_VA_BASE, VM_PROTNONE);
    assert_eq(0, rc);

    uint64_t qpa = 0;
    uint32_t qvm = 0;
    rc = arch_vmm_query_4k(root, TEST_VA_BASE, &qpa, &qvm);
    assert_eq(AARCH64_PT_EPROT_NONE, rc);
    assert_eq(pa, qpa);
    assert_true((qvm & VM_PROTNONE) != 0);
    assert_true((qvm & VM_PRESENT)  == 0);

    /* Update back to a normal VALID KERNEL_RW leaf (PROTNONE cleared,
     * PA preserved). */
    rc = arch_vmm_update_4k(root, pa, TEST_VA_BASE, VM_KERNEL_RW,
                            NULL, NULL);
    assert_eq(0, rc);

    rc = arch_vmm_query_4k(root, TEST_VA_BASE, &qpa, &qvm);
    assert_eq(0, rc);
    assert_eq(pa, qpa);
    assert_true((qvm & VM_PRESENT)  != 0);
    assert_true((qvm & VM_PROTNONE) == 0);
}

/* Case: backend dispatch sanity — map_4k_new with VM_HUGE → -EINVAL
 * (Huge is the block API's signal; leaf API rejects it).  Mirrors
 * the leaf-vs-block split the brief calls out. */
TEST_FUNC(test_backend_4k_api_rejects_huge_flag)
{
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_and_set_kernel_map(&root_pa);
    assert_not_null(root);

    int rc = arch_vmm_map_4k_new(root, 0x5000ULL, TEST_VA_BASE,
                                 VM_KERNEL_RW | VM_HUGE);
    assert_eq(-EINVAL, rc);
}

/* Case: backend dispatch sanity — map_2m without VM_HUGE → -EINVAL
 * (Block API requires HUGE to be set; without it the path is the
 * leaf API's territory). */
TEST_FUNC(test_backend_2m_api_rejects_missing_huge_flag)
{
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_and_set_kernel_map(&root_pa);
    assert_not_null(root);

    int rc = arch_vmm_map_2m(root, 0x400000ULL, TEST_VA_BASE, VM_KERNEL_RW);
    assert_eq(-EINVAL, rc);
}

/* ── Backend errno contract (Linux errno at the arch_vmm_* boundary) ──
 *
 * The AARCH64_PT_* enum uses sequential negative numbers (-1, -2, ...)
 * that collide with DIFFERENT Linux errno values (AARCH64_PT_EINVAL=-1
 * collides with Linux -EPERM; AARCH64_PT_ENOMEM=-4 collides with
 * -EINTR).  The backend owns the normalization — every arch_vmm_*
 * error exit must be a Linux errno so callers can compare against
 * -EINVAL / -EPERM / -ENOMEM / ... directly.  These tests pin the
 * split/unmap paths whose raw AARCH64_PT_* values used to leak. */

/* 2M-aligned but non-canonical VA (bit 48 set, upper bits not
 * sign-extended) passes the backend's alignment check and hits the
 * page-table layer's canonical check → must surface as Linux -EINVAL
 * (-22), not the raw AARCH64_PT_EINVAL (-1, which callers would read
 * as -EPERM). */
TEST_FUNC(test_backend_split_noncanonical_va_linux_einval)
{
    mock_pool_reset();
    g_mock_root_published = 0;
    uint64_t root_pa;
    uint64_t *root = fresh_root_and_set_kernel_map(&root_pa);
    assert_not_null(root);

    int rc = arch_vmm_split_2m_to_4k(root, UINT64_C(0x0001000000000000));
    assert_eq(-EINVAL, rc);
}

/* Split on a published root must surface as Linux -EPERM (-1), not
 * the raw AARCH64_PT_EPERM (-6 = Linux -ENXIO). */
TEST_FUNC(test_backend_split_published_root_linux_eperm)
{
    mock_pool_reset();
    g_mock_root_published = 1;
    uint64_t root_pa;
    uint64_t *root = fresh_root_and_set_kernel_map(&root_pa);
    assert_not_null(root);

    int rc = arch_vmm_split_2m_to_4k(root, TEST_VA_BASE);
    g_mock_root_published = 0;
    assert_eq(-EPERM, rc);
}

/* Split with an exhausted PMM pool must surface as Linux -ENOMEM
 * (-12), not the raw AARCH64_PT_ENOMEM (-4 = Linux -EINTR). */
TEST_FUNC(test_backend_split_alloc_fail_linux_enomem)
{
    mock_pool_reset();
    g_mock_root_published = 0;
    uint64_t root_pa;
    uint64_t *root = fresh_root_and_set_kernel_map(&root_pa);
    assert_not_null(root);

    /* Set up a splittable block first (consumes root + L1/L2 table
     * slots), then drain the pool so split's L3 allocation fails. */
    assert_eq(0, arch_vmm_map_2m(root, 0x400000ULL, TEST_VA_BASE,
                                 VM_KERNEL_RW | VM_HUGE));
    g_next_alloc_idx = MOCK_POOL_SIZE;

    int rc = arch_vmm_split_2m_to_4k(root, TEST_VA_BASE);
    assert_eq(-ENOMEM, rc);
}

/* Empty-slot unmap at the block path must be Linux -ENOENT (-2), not
 * the raw AARCH64_PT_ENOENT (-3 = Linux -ESRCH).  Green since Task 19
 * Fix round 1; pinned here so the normalization refactor cannot drop
 * the 2m path. */
TEST_FUNC(test_backend_unmap_2m_empty_slot_linux_enoent)
{
    mock_pool_reset();
    uint64_t root_pa;
    uint64_t *root = fresh_root_and_set_kernel_map(&root_pa);
    assert_not_null(root);

    uint64_t got_pa = 0xdeadbeefULL;
    int rc = arch_vmm_unmap_2m(root, TEST_VA_BASE, &got_pa);
    assert_eq(-ENOENT, rc);
}

/* ── M4 user-root branch (managed root via stub ownership) ─────────
 *
 * The backend's user-root path (aarch64_user_mm_owns_root) is driven
 * with a stub-designated managed root: the four 4 KiB entries must
 * accept it in place of kernel_map and enforce the user VA window,
 * the allocated-PA check and the update-PA-match contract.  The full
 * permission/busy/SVC matrix lives in the QEMU acceptance case
 * (test_aarch64_user_mm, plan Task 3); here we pin the host-linkable
 * core: empty-slot update → -ENOENT, different-PA update → -EINVAL
 * (leaf preserved), and the query still returning the original PA
 * and permissions. */

/* Stub-side helpers (defined in mock/vmm_gate_test_stubs.c). */
void vmm_test_user_mm_set_owned_root(uint64_t *root);
void vmm_test_user_mm_reset_counts(void);
unsigned vmm_test_user_mm_owns_root_calls(void);
unsigned vmm_test_user_mm_root_busy_calls(void);
void vmm_test_user_mm_set_busy(int busy);
bool pmm_4k_page_allocated(uint64_t pa);   /* mock/vmm_gate_test_stubs.c */
void vmm_test_pmm_reset(void);
void vmm_test_pmm_mark(uint64_t pa);
void vmm_test_pmm_unmark(uint64_t pa);

/* Host stubs for the production AArch64 leaf adapter's failure path.
 * arch_user_vm_invariant() is never reached by these tests. */
int g_log_level = 3;   /* LOG_ERR */
void _log_err_impl(const char *fmt, ...) { (void)fmt; }

/* User VAs live in the production window [AARCH64_USER_MIN,
 * AARCH64_USER_LIMIT); the pt walk only indexes descriptors, so the
 * value needs no host mapping. */
#define TEST_USER_VA UINT64_C(0x00400000)

static uint64_t *fresh_managed_user_root(void)
{
    /* The pool reuses slot 0 across tests, so a fresh root would land
     * on the same VA a previous test left in kernel_map and the
     * preflight would take the kernel branch.  A user-root test must
     * run with kernel_map disjoint: park it at NULL (every kernel_map
     * test sets its own root at start, and main() resets it). */
    kernel_map = NULL;
    uint64_t pa = alloc_4k_page();
    if (pa == 0) return NULL;
    uint64_t *va = (uint64_t *)(uintptr_t)(pa + ARCH_PAGE_OFFSET);
    memset(va, 0, MOCK_PA_STRIDE);
    vmm_test_user_mm_set_owned_root(va);
    return va;
}

TEST_FUNC(test_backend_user_root_update_and_query_contract)
{
    mock_pool_reset();
    vmm_test_pmm_reset();

    uint64_t *root = fresh_managed_user_root();
    assert_not_null(root);

    uint64_t pa = 0x5000ULL;
    vmm_test_pmm_mark(pa);

    /* Map user RW/NX at a user VA through the managed root. */
    int rc = arch_vmm_map_4k_new(root, pa, TEST_USER_VA,
                                 VM_USER_RW | VM_NO_EXEC);
    assert_eq(0, rc);

    /* Query returns the original PA and semantic permissions. */
    uint64_t qpa = 0;
    uint32_t qvm = 0;
    rc = arch_vmm_query_4k(root, TEST_USER_VA, &qpa, &qvm);
    assert_eq(0, rc);
    assert_eq(pa, qpa);
    assert_true((qvm & VM_PRESENT) != 0);
    assert_true((qvm & VM_USER)    != 0);
    assert_true((qvm & VM_WRITE)   != 0);
    assert_true((qvm & VM_NO_EXEC) != 0);

    /* Update with a DIFFERENT PA → -EINVAL, original leaf preserved. */
    uint64_t other_pa = 0x7000ULL;
    vmm_test_pmm_mark(other_pa);
    rc = arch_vmm_update_4k(root, other_pa, TEST_USER_VA,
                            VM_USER_RO | VM_NO_EXEC, NULL, NULL);
    assert_eq(-EINVAL, rc);
    rc = arch_vmm_query_4k(root, TEST_USER_VA, &qpa, &qvm);
    assert_eq(0, rc);
    assert_eq(pa, qpa);
    assert_true((qvm & VM_WRITE) != 0);   /* still the RW leaf */

    /* Update of an empty slot → -ENOENT. */
    rc = arch_vmm_update_4k(root, other_pa, TEST_USER_VA + 0x1000,
                            VM_USER_RO | VM_NO_EXEC, NULL, NULL);
    assert_eq(-ENOENT, rc);

    /* Teardown: drop the managed root so later tests start clean. */
    vmm_test_user_mm_set_owned_root(NULL);
    vmm_test_pmm_reset();
}

TEST_FUNC(test_backend_user_root_rejects_kernel_va_and_bare_rw)
{
    mock_pool_reset();
    vmm_test_pmm_reset();

    uint64_t *root = fresh_managed_user_root();
    assert_not_null(root);

    uint64_t pa = 0x9000ULL;
    vmm_test_pmm_mark(pa);

    /* Kernel-half VA (above the user window) → -EINVAL. */
    int rc = arch_vmm_map_4k_new(root, pa, TEST_VA_BASE,
                                 VM_USER_RW | VM_NO_EXEC);
    assert_eq(-EINVAL, rc);

    /* Bare VM_USER_RW (would request RWX) → -EINVAL. */
    rc = arch_vmm_map_4k_new(root, pa, TEST_USER_VA, VM_USER_RW);
    assert_eq(-EINVAL, rc);

    /* Unallocated PA → -EINVAL. */
    rc = arch_vmm_map_4k_new(root, 0xb000ULL, TEST_USER_VA,
                             VM_USER_RW | VM_NO_EXEC);
    assert_eq(-EINVAL, rc);

    vmm_test_user_mm_set_owned_root(NULL);
    vmm_test_pmm_reset();
}

/* ── M4 Task 1: user-root PROT_NONE (VM_PROTNONE) semantics ────────
 *
 * The anonymous-policy layer keeps a resident page through PROT_NONE
 * by stashing the PA.  The managed user-root branch therefore has to
 * accept an exact VM_PROTNONE update (and only an update — map_new
 * keeps the old permission table), report the stashed leaf as exactly
 * VM_PROTNONE, preserve the PA on unmap, and refuse every write while
 * the root is published/installed. */
TEST_FUNC(test_backend_user_root_rw_to_none_to_rw)
{
    mock_pool_reset();
    vmm_test_pmm_reset();

    uint64_t *root = fresh_managed_user_root();
    assert_not_null(root);

    uint64_t pa = 0x5000ULL;
    vmm_test_pmm_mark(pa);

    int rc = arch_vmm_map_4k_new(root, pa, TEST_USER_VA,
                                 VM_USER_RW | VM_NO_EXEC);
    assert_eq(0, rc);

    /* First user NONE update: the pre-M4 backend rejected it -EINVAL. */
    uint64_t old_pa = 0;
    uint32_t old_vm = 0;
    rc = arch_vmm_update_4k(root, pa, TEST_USER_VA, VM_PROTNONE,
                            &old_pa, &old_vm);
    assert_eq(0, rc);
    assert_eq(pa, old_pa);
    assert_eq((uint32_t)(VM_USER_RW | VM_NO_EXEC), old_vm);

    /* Query reports the exact stash state and keeps the PA. */
    uint64_t qpa = 0;
    uint32_t qvm = 0;
    rc = arch_vmm_query_4k(root, TEST_USER_VA, &qpa, &qvm);
    assert_eq(AARCH64_PT_EPROT_NONE, rc);
    assert_eq(pa, qpa);
    assert_eq((uint32_t)VM_PROTNONE, qvm);

    /* Restoring must report the PRIOR state as exactly VM_PROTNONE. */
    old_pa = 0xdeadULL;
    old_vm = 0xdeadU;
    rc = arch_vmm_update_4k(root, pa, TEST_USER_VA,
                            VM_USER_RW | VM_NO_EXEC, &old_pa, &old_vm);
    assert_eq(0, rc);
    assert_eq(pa, old_pa);
    assert_eq((uint32_t)VM_PROTNONE, old_vm);

    rc = arch_vmm_query_4k(root, TEST_USER_VA, &qpa, &qvm);
    assert_eq(0, rc);
    assert_eq(pa, qpa);
    assert_true((qvm & VM_PRESENT)  != 0);
    assert_true((qvm & VM_PROTNONE) == 0);
    assert_true((qvm & VM_WRITE)    != 0);
    assert_true((qvm & VM_USER)     != 0);

    vmm_test_user_mm_set_owned_root(NULL);
    vmm_test_pmm_reset();
}

TEST_FUNC(test_backend_user_root_none_unmap_returns_pa)
{
    mock_pool_reset();
    vmm_test_pmm_reset();

    uint64_t *root = fresh_managed_user_root();
    assert_not_null(root);

    uint64_t pa = 0x6000ULL;
    vmm_test_pmm_mark(pa);

    assert_eq(0, arch_vmm_map_4k_new(root, pa, TEST_USER_VA,
                                     VM_USER_RO | VM_NO_EXEC));
    assert_eq(0, arch_vmm_update_4k(root, pa, TEST_USER_VA, VM_PROTNONE,
                                    NULL, NULL));

    /* Direct unmap of a stashed leaf: M3 sentinel + PA + exact state. */
    uint64_t out_pa = 0;
    uint32_t out_vm = 0;
    int rc = arch_vmm_unmap_4k(root, TEST_USER_VA, &out_pa, &out_vm);
    assert_eq(AARCH64_PT_EPROT_NONE, rc);
    assert_eq(pa, out_pa);
    assert_eq((uint32_t)VM_PROTNONE, out_vm);

    rc = arch_vmm_query_4k(root, TEST_USER_VA, NULL, NULL);
    assert_eq(-ENOENT, rc);

    vmm_test_user_mm_set_owned_root(NULL);
    vmm_test_pmm_reset();
}

TEST_FUNC(test_backend_user_root_map_new_rejects_none)
{
    mock_pool_reset();
    vmm_test_pmm_reset();

    uint64_t *root = fresh_managed_user_root();
    assert_not_null(root);

    uint64_t pa = 0x7000ULL;
    vmm_test_pmm_mark(pa);

    /* map_new keeps the old permission table: NONE is update-only. */
    int rc = arch_vmm_map_4k_new(root, pa, TEST_USER_VA, VM_PROTNONE);
    assert_eq(-EINVAL, rc);

    vmm_test_user_mm_set_owned_root(NULL);
    vmm_test_pmm_reset();
}

TEST_FUNC(test_backend_user_root_busy_rejects_writes)
{
    mock_pool_reset();
    vmm_test_pmm_reset();

    uint64_t *root = fresh_managed_user_root();
    assert_not_null(root);

    uint64_t pa = 0x8000ULL;
    uint64_t pa2 = 0x9000ULL;
    vmm_test_pmm_mark(pa);
    vmm_test_pmm_mark(pa2);

    assert_eq(0, arch_vmm_map_4k_new(root, pa, TEST_USER_VA,
                                     VM_USER_RW | VM_NO_EXEC));

    vmm_test_user_mm_set_busy(1);

    /* map / update / unmap are writes: published or installed root is
     * -EBUSY and the existing leaf stays untouched. */
    assert_eq(-EBUSY, arch_vmm_map_4k_new(root, pa2, TEST_USER_VA + 0x1000,
                                          VM_USER_RW | VM_NO_EXEC));
    assert_eq(-EBUSY, arch_vmm_update_4k(root, pa, TEST_USER_VA, VM_PROTNONE,
                                         NULL, NULL));
    assert_eq(-EBUSY, arch_vmm_unmap_4k(root, TEST_USER_VA, NULL, NULL));

    /* Busy gate wins over the VA check: a published user root with an
     * unaligned VA and non-NULL sentinel outputs must return -EBUSY
     * and leave BOTH outputs untouched (root admission precedes the
     * VA check in the public entry). */
    uint64_t busy_pa = 0xDEADBEEFDEADBEEFULL;
    uint32_t busy_vm = 0xDEADBEEFu;
    assert_eq(-EBUSY, arch_vmm_unmap_4k(root, TEST_USER_VA + 1,
                                        &busy_pa, &busy_vm));
    assert_eq((uint64_t)0xDEADBEEFDEADBEEFULL, busy_pa);
    assert_eq((uint32_t)0xDEADBEEFu, busy_vm);

    /* Query is read-only and remains available. */
    uint64_t qpa = 0;
    uint32_t qvm = 0;
    int rc = arch_vmm_query_4k(root, TEST_USER_VA, &qpa, &qvm);
    assert_eq(0, rc);
    assert_eq(pa, qpa);
    assert_true((qvm & VM_PRESENT) != 0);

    vmm_test_user_mm_set_busy(0);
    vmm_test_user_mm_set_owned_root(NULL);
    vmm_test_pmm_reset();
}

TEST_FUNC(test_backend_detached_root_invalid_va_and_absent)
{
    mock_pool_reset();
    vmm_test_pmm_reset();

    /* A detached managed user root: admission passes, the VA check and
     * the primitive decide.  Both outputs stay sentinel-valued on
     * every rejection (the exporter never writes on an error). */
    uint64_t *root = fresh_managed_user_root();
    assert_not_null(root);

    /* Unaligned VA → -EINVAL before the primitive; outputs untouched. */
    uint64_t s_pa = 0xA110A110A110A110ULL;
    uint32_t s_vm = 0xA110A110u;
    assert_eq(-EINVAL, arch_vmm_query_4k(root, TEST_USER_VA + 1,
                                         &s_pa, &s_vm));
    assert_eq((uint64_t)0xA110A110A110A110ULL, s_pa);
    assert_eq((uint32_t)0xA110A110u, s_vm);
    s_pa = 0xA110A110A110A110ULL; s_vm = 0xA110A110u;
    assert_eq(-EINVAL, arch_vmm_unmap_4k(root, TEST_USER_VA + 1,
                                         &s_pa, &s_vm));
    assert_eq((uint64_t)0xA110A110A110A110ULL, s_pa);
    assert_eq((uint32_t)0xA110A110u, s_vm);

    /* Valid but absent VA → -ENOENT from the primitive; outputs
     * untouched (no PA is fabricated for an absent leaf). */
    s_pa = 0xA110A110A110A110ULL; s_vm = 0xA110A110u;
    assert_eq(-ENOENT, arch_vmm_query_4k(root, TEST_USER_VA, &s_pa, &s_vm));
    assert_eq((uint64_t)0xA110A110A110A110ULL, s_pa);
    assert_eq((uint32_t)0xA110A110u, s_vm);
    s_pa = 0xA110A110A110A110ULL; s_vm = 0xA110A110u;
    assert_eq(-ENOENT, arch_vmm_unmap_4k(root, TEST_USER_VA, &s_pa, &s_vm));
    assert_eq((uint64_t)0xA110A110A110A110ULL, s_pa);
    assert_eq((uint32_t)0xA110A110u, s_vm);

    vmm_test_user_mm_set_owned_root(NULL);
    vmm_test_pmm_reset();
}

/* ── M4 Task 1: leaf adapter tri-state normalization ──────────────
 *
 * arch_user_vm_{query,remove} map the backend's {0, -ENOENT,
 * AARCH64_PT_EPROT_NONE} onto {PRESENT, ABSENT, STASHED}.  Remove must
 * keep the PA it just removed, including for a stashed leaf. */
TEST_FUNC(test_user_vm_leaf_adapter_states)
{
    mock_pool_reset();
    vmm_test_pmm_reset();

    uint64_t *root = fresh_managed_user_root();
    assert_not_null(root);

    uint64_t pa = 0xa000ULL;
    vmm_test_pmm_mark(pa);

    struct user_vm_leaf leaf;
    memset(&leaf, 0xAA, sizeof(leaf));

    int rc = arch_user_vm_query(root, TEST_USER_VA, &leaf);
    assert_eq(0, rc);
    assert_eq(USER_VM_ABSENT, leaf.state);
    assert_eq(0, leaf.pa);

    assert_eq(0, arch_vmm_map_4k_new(root, pa, TEST_USER_VA,
                                     VM_USER_RW | VM_NO_EXEC));

    rc = arch_user_vm_query(root, TEST_USER_VA, &leaf);
    assert_eq(0, rc);
    assert_eq(USER_VM_PRESENT, leaf.state);
    assert_eq(pa, leaf.pa);
    assert_eq((uint32_t)(VM_USER_RW | VM_NO_EXEC), leaf.flags);

    assert_eq(0, arch_vmm_update_4k(root, pa, TEST_USER_VA, VM_PROTNONE,
                                    NULL, NULL));

    rc = arch_user_vm_query(root, TEST_USER_VA, &leaf);
    assert_eq(0, rc);
    assert_eq(USER_VM_STASHED, leaf.state);
    assert_eq(pa, leaf.pa);
    assert_eq((uint32_t)VM_PROTNONE, leaf.flags);

    /* Removing a stashed leaf is "removed and PA valid". */
    memset(&leaf, 0xAA, sizeof(leaf));
    rc = arch_user_vm_remove(root, TEST_USER_VA, &leaf);
    assert_eq(0, rc);
    assert_eq(USER_VM_STASHED, leaf.state);
    assert_eq(pa, leaf.pa);
    assert_eq((uint32_t)VM_PROTNONE, leaf.flags);

    rc = arch_user_vm_query(root, TEST_USER_VA, &leaf);
    assert_eq(0, rc);
    assert_eq(USER_VM_ABSENT, leaf.state);

    /* Removing a present leaf reports PRESENT and the PA. */
    assert_eq(0, arch_vmm_map_4k_new(root, pa, TEST_USER_VA,
                                     VM_USER_RO | VM_NO_EXEC));
    memset(&leaf, 0xAA, sizeof(leaf));
    rc = arch_user_vm_remove(root, TEST_USER_VA, &leaf);
    assert_eq(0, rc);
    assert_eq(USER_VM_PRESENT, leaf.state);
    assert_eq(pa, leaf.pa);

    /* Other failures pass through unchanged. */
    rc = arch_user_vm_query(root, TEST_VA_BASE, &leaf);
    assert_eq(-EINVAL, rc);

    vmm_test_user_mm_set_owned_root(NULL);
    vmm_test_pmm_reset();
}

/* ── M4 Task 1: checked COW replacement (aarch64_user_vm_replace_cow) ──
 *
 * The entry is the only way to change a user leaf's PA: it requires a
 * managed, detached user root, a present RO/NX leaf of the expected
 * PA and a different allocated RW/NX target.  A successful PA change
 * must take the existing M3 break-before-make branch, and the old PA
 * stays owned by the caller. */

static int g_bbm_count;
void aarch64_pt_test_note_bbm_replace(void) { g_bbm_count++; }

TEST_FUNC(test_user_vm_replace_cow_contract)
{
    mock_pool_reset();
    vmm_test_pmm_reset();
    g_bbm_count = 0;

    uint64_t *root = fresh_managed_user_root();
    assert_not_null(root);

    uint64_t old_pa = 0x5000ULL;
    uint64_t new_pa = 0x7000ULL;
    vmm_test_pmm_mark(old_pa);
    vmm_test_pmm_mark(new_pa);

    assert_eq(0, arch_vmm_map_4k_new(root, old_pa, TEST_USER_VA,
                                     VM_USER_RO | VM_NO_EXEC | VM_SHARED_REF | VM_COW));

    /* kernel_map never takes the managed-user-root branch. */
    kernel_map = (ptbl_t)root;
    assert_eq(-EINVAL, aarch64_user_vm_replace_cow(root, TEST_USER_VA,
                                                   old_pa, new_pa));
    kernel_map = NULL;

    /* A busy (published/installed) root refuses the write. */
    vmm_test_user_mm_set_busy(1);
    assert_eq(-EBUSY, aarch64_user_vm_replace_cow(root, TEST_USER_VA,
                                                  old_pa, new_pa));
    vmm_test_user_mm_set_busy(0);

    /* Argument and old-leaf mismatches. */
    assert_eq(-EINVAL, aarch64_user_vm_replace_cow(root, TEST_USER_VA + 1,
                                                   old_pa, new_pa));
    assert_eq(-EINVAL, aarch64_user_vm_replace_cow(root, TEST_USER_VA,
                                                   new_pa, old_pa));
    assert_eq(-EINVAL, aarch64_user_vm_replace_cow(root, TEST_USER_VA,
                                                   old_pa, old_pa));
    assert_eq(-EINVAL, aarch64_user_vm_replace_cow(root, TEST_USER_VA,
                                                   old_pa, 0xb000ULL));

    /* A writable old leaf is not a COW source. */
    vmm_test_pmm_mark(0x6000ULL);
    assert_eq(0, arch_vmm_map_4k_new(root, 0x6000ULL, TEST_USER_VA + 0x1000,
                                     VM_USER_RW | VM_NO_EXEC));
    assert_eq(-EINVAL, aarch64_user_vm_replace_cow(root, TEST_USER_VA + 0x1000,
                                                   0x6000ULL, new_pa));

    /* A stashed old leaf is not a COW source either. */
    assert_eq(0, arch_vmm_map_4k_new(root, old_pa, TEST_USER_VA + 0x2000,
                                     VM_USER_RO | VM_NO_EXEC));
    assert_eq(0, arch_vmm_update_4k(root, old_pa, TEST_USER_VA + 0x2000,
                                    VM_PROTNONE, NULL, NULL));
    assert_eq(-EINVAL, aarch64_user_vm_replace_cow(root, TEST_USER_VA + 0x2000,
                                                   old_pa, new_pa));

    /* Success: PA changes, permissions become RW/NX, and the M3 module
     * took the break-before-make branch.  (The PROTNONE stash above is
     * itself a row-4 BBM, so measure the delta from here.) */
    g_bbm_count = 0;
    assert_eq(0, aarch64_user_vm_replace_cow(root, TEST_USER_VA,
                                             old_pa, new_pa));
    assert_eq(1, g_bbm_count);

    uint64_t qpa = 0;
    uint32_t qvm = 0;
    assert_eq(0, arch_vmm_query_4k(root, TEST_USER_VA, &qpa, &qvm));
    assert_eq(new_pa, qpa);
    assert_true((qvm & VM_PRESENT) != 0);
    assert_true((qvm & VM_USER)    != 0);
    assert_true((qvm & VM_WRITE)   != 0);
    assert_true((qvm & VM_NO_EXEC) != 0);

    /* Replacement never releases the old PA: both frames are still
     * allocated in the fixture's PMM. */
    assert_true(pmm_4k_page_allocated(old_pa));
    assert_true(pmm_4k_page_allocated(new_pa));

    vmm_test_user_mm_set_owned_root(NULL);
    vmm_test_pmm_reset();
}

TEST_FUNC(test_cow_replace_prewrite_failure)
{
    mock_pool_reset();
    vmm_test_pmm_reset();
    g_violation_count = 0;
    g_free_calls = 0;
    g_replace_prewrite_rc = 0;
    g_replace_tamper_postwrite = 0;

    uint64_t *root = fresh_managed_user_root();
    assert_not_null(root);

    uint64_t old_pa = 0x5000ULL;
    uint64_t new_pa = 0x7000ULL;
    vmm_test_pmm_mark(old_pa);
    vmm_test_pmm_mark(new_pa);
    assert_eq(0, arch_vmm_map_4k_new(root, old_pa, TEST_USER_VA,
                                     VM_USER_RO | VM_NO_EXEC | VM_SHARED_REF | VM_COW));

    g_replace_prewrite_rc = AARCH64_PT_ENOMEM;
    int rc = aarch64_user_vm_replace_cow(root, TEST_USER_VA, old_pa, new_pa);
    g_replace_prewrite_rc = 0;

    assert_eq(-ENOMEM, rc);
    assert_eq(0, g_violation_count);
    assert_eq(0, g_free_calls);
    uint64_t qpa = 0;
    uint32_t qvm = 0;
    assert_eq(0, arch_vmm_query_4k(root, TEST_USER_VA, &qpa, &qvm));
    assert_eq(old_pa, qpa);
    assert_eq((uint32_t)(VM_USER_RO | VM_NO_EXEC | VM_SHARED_REF | VM_COW), qvm);

    vmm_test_pmm_reset();
}

TEST_FUNC(test_cow_replace_postwrite_mismatch)
{
    mock_pool_reset();
    vmm_test_pmm_reset();
    g_violation_count = 0;
    g_free_calls = 0;
    g_replace_prewrite_rc = 0;
    g_replace_tamper_postwrite = 0;

    uint64_t *root = fresh_managed_user_root();
    assert_not_null(root);

    uint64_t old_pa = 0x5000ULL;
    uint64_t new_pa = 0x7000ULL;
    vmm_test_pmm_mark(old_pa);
    vmm_test_pmm_mark(new_pa);
    assert_eq(0, arch_vmm_map_4k_new(root, old_pa, TEST_USER_VA,
                                     VM_USER_RO | VM_NO_EXEC | VM_SHARED_REF | VM_COW));

    g_replace_tamper_postwrite = 1;
    g_catch_violation = 1;
    int returned_normally = 0;
    if (setjmp(g_violation_jmp) == 0) {
        (void)aarch64_user_vm_replace_cow(root, TEST_USER_VA, old_pa, new_pa);
        returned_normally = 1;
    }
    g_catch_violation = 0;
    g_replace_tamper_postwrite = 0;

    assert_eq(0, returned_normally);
    assert_eq(1, g_violation_count);
    assert_eq(0, g_free_calls);

    vmm_test_pmm_reset();
}

/* ── Bounded writer across an L2 boundary (User VM 3 Task 3) ────
 *
 * The highest aarch64 ASLR stack base puts the 2 MiB product stack
 * across two L2 entries, so the two boundary pages live in two
 * different L3 tables.  Install one page on each side with scattered
 * (non-adjacent) PAs and drive the REAL shared writer across the
 * boundary: the bytes must land in the two real slots at the right
 * offsets and nothing else in either page may change. */

struct writer_ctx {
    uint64_t *root;
    uint64_t base;
    uint64_t end;
    int lookups;
};

static int writer_lookup(void *ctx, uint64_t page_va, uint64_t *pa_out)
{
    struct writer_ctx *c = (struct writer_ctx *)ctx;
    uint64_t pa = 0;
    uint32_t vm = 0;
    if (page_va < c->base || page_va >= c->end)
        return -EFAULT;
    if (arch_vmm_query_4k(c->root, page_va, &pa, &vm) != 0)
        return -EFAULT;
    if (vm != (uint32_t)(VM_USER_RW | VM_NO_EXEC))
        return -EFAULT;
    c->lookups++;
    *pa_out = pa;
    return 0;
}

#define DIRECT_MAP(pa) ((uint8_t *)(uintptr_t)((pa) + ARCH_PAGE_OFFSET))

TEST_FUNC(test_user_stack_writer_across_l2_boundary)
{
    mock_pool_reset();
    vmm_test_pmm_reset();

    uint64_t *root = fresh_managed_user_root();
    assert_not_null(root);

    /* Two adjacent 4 KiB pages straddling an L2 (2 MiB) boundary. */
    uint64_t boundary = UINT64_C(0x00600000);
    uint64_t lo_va = boundary - 0x1000;
    uint64_t hi_va = boundary;
    /* The low page closes L2 entry 2, the high page opens entry 3:
     * two different L3 tables. */
    assert_eq((boundary >> 21) - 1, lo_va >> 21);
    assert_eq(boundary >> 21, hi_va >> 21);

    uint64_t lo_pa = 0x5000ULL;
    uint64_t hi_pa = 0x9000ULL;   /* scattered: never physically adjacent */
    vmm_test_pmm_mark(lo_pa);
    vmm_test_pmm_mark(hi_pa);

    assert_eq(0, arch_vmm_map_4k_new(root, lo_pa, lo_va,
                                     VM_USER_RW | VM_NO_EXEC));
    assert_eq(0, arch_vmm_map_4k_new(root, hi_pa, hi_va,
                                     VM_USER_RW | VM_NO_EXEC));

    /* Poison both pages so a stray write is visible. */
    memset(DIRECT_MAP(lo_pa), 0xA5, 0x1000);
    memset(DIRECT_MAP(hi_pa), 0xA5, 0x1000);

    /* The two real slots, read back from the page tables. */
    uint64_t qlo = 0, qhi = 0;
    uint32_t qvm = 0;
    assert_eq(0, arch_vmm_query_4k(root, lo_va, &qlo, &qvm));
    assert_eq(lo_pa, qlo);
    assert_eq((uint32_t)(VM_USER_RW | VM_NO_EXEC), qvm);
    assert_eq(0, arch_vmm_query_4k(root, hi_va, &qhi, &qvm));
    assert_eq(hi_pa, qhi);
    assert_true(qlo + 0x1000 != qhi);

    struct writer_ctx ctx = { root, lo_va, hi_va + 0x1000, 0 };
    uint8_t payload[24];
    for (unsigned i = 0; i < sizeof(payload); i++)
        payload[i] = (uint8_t)(0x10 + i);

    /* 8 bytes in the low page, 16 in the high page. */
    uint64_t dst = hi_va - 8;
    assert_eq(0, user_stack_write(ctx.base, ctx.end, dst, payload,
                                  sizeof(payload), writer_lookup, &ctx));
    assert_eq(2, ctx.lookups);

    const uint8_t *lo = DIRECT_MAP(lo_pa);
    const uint8_t *hi = DIRECT_MAP(hi_pa);
    assert_mem_eq(payload, lo + 0x1000 - 8, 8);
    assert_mem_eq(payload + 8, hi, 16);
    for (unsigned i = 0; i < 0x1000 - 8; i++)
        assert_eq(0xA5, lo[i]);
    for (unsigned i = 16; i < 0x1000; i++)
        assert_eq(0xA5, hi[i]);

    /* A page the root does not own refuses the write. */
    uint64_t absent = hi_va + 0x1000;
    assert_eq(-EFAULT, user_stack_write(ctx.base, absent + 0x1000, absent,
                                        payload, 8, writer_lookup, &ctx));

    vmm_test_user_mm_set_owned_root(NULL);
    vmm_test_pmm_reset();
}


struct b4k_walk_rec {
    uint64_t va;
    uint64_t pa;
    uint32_t vm;
    bool     stashed;
};

struct b4k_walk_buf {
    struct b4k_walk_rec items[8];
    int                 count;
};

static int b4k_walk_cb(uint64_t va, uint64_t pa, uint32_t vm_flags,
                       bool stashed, void *ctx)
{
    struct b4k_walk_buf *b = (struct b4k_walk_buf *)ctx;
    if (b->count < 8) {
        b->items[b->count].va = va;
        b->items[b->count].pa = pa;
        b->items[b->count].vm = vm_flags;
        b->items[b->count].stashed = stashed;
    }
    b->count++;
    return 0;
}

TEST_FUNC(test_backend_walk_4k_gates_and_4bit_protnone_roundtrip)
{
    mock_pool_reset();
    vmm_test_pmm_reset();

    uint64_t *root = fresh_managed_user_root();
    assert_not_null(root);

    uint64_t pa0 = 0x5000ULL, pa1 = 0x6000ULL, pa2 = 0x7000ULL;
    vmm_test_pmm_mark(pa0);
    vmm_test_pmm_mark(pa1);
    vmm_test_pmm_mark(pa2);

    assert_eq(0, arch_vmm_map_4k_new(root, pa0, TEST_USER_VA,
                                     VM_USER_RO | VM_NO_EXEC | VM_SHARED_REF | VM_COW));
    assert_eq(0, arch_vmm_map_4k_new(root, pa1, TEST_USER_VA + 0x1000,
                                     VM_USER_RO | VM_NO_EXEC | VM_SHARED_REF));
    assert_eq(0, arch_vmm_update_4k(root, pa1, TEST_USER_VA + 0x1000,
                                    VM_PROTNONE | VM_SHARED_REF, NULL, NULL));
    assert_eq(0, arch_vmm_map_4k_new(root, pa2, TEST_USER_VA + 0x2000,
                                     VM_USER_RW | VM_NO_EXEC | VM_BACKING));
    assert_eq(0, arch_vmm_update_4k(root, pa2, TEST_USER_VA + 0x2000,
                                    VM_PROTNONE | VM_BACKING, NULL, NULL));

    /* Gate checks: kernel_map rejected, busy root rejected, out-of-window rejected. */
    struct b4k_walk_buf buf;
    memset(&buf, 0, sizeof(buf));
    kernel_map = (ptbl_t)root;
    assert_eq(-EINVAL, arch_vmm_walk_4k(root, TEST_USER_VA, TEST_USER_VA + 0x4000,
                                        b4k_walk_cb, &buf));
    kernel_map = NULL;

    vmm_test_user_mm_set_busy(1);
    assert_eq(-EBUSY, arch_vmm_walk_4k(root, TEST_USER_VA, TEST_USER_VA + 0x4000,
                                       b4k_walk_cb, &buf));
    vmm_test_user_mm_set_busy(0);

    assert_eq(-EINVAL, arch_vmm_walk_4k(root, 0, TEST_USER_VA + 0x4000,
                                        b4k_walk_cb, &buf));
    assert_eq(-EINVAL, arch_vmm_walk_4k(root, TEST_USER_VA, TEST_USER_VA + 0x4000,
                                        NULL, &buf));

    /* Walk succeeds and preserves full 4-bit software flags on both present and stashed leaves. */
    assert_eq(0, arch_vmm_walk_4k(root, TEST_USER_VA, TEST_USER_VA + 0x4000,
                                  b4k_walk_cb, &buf));
    assert_eq(3, buf.count);
    assert_eq(TEST_USER_VA, buf.items[0].va);
    assert_eq((uint32_t)(VM_USER_RO | VM_NO_EXEC | VM_SHARED_REF | VM_COW), buf.items[0].vm);
    assert_true(!buf.items[0].stashed);
    assert_eq(TEST_USER_VA + 0x1000, buf.items[1].va);
    assert_eq((uint32_t)(VM_PROTNONE | VM_SHARED_REF), buf.items[1].vm);
    assert_true(buf.items[1].stashed);
    assert_eq(TEST_USER_VA + 0x2000, buf.items[2].va);
    assert_eq((uint32_t)(VM_PROTNONE | VM_BACKING), buf.items[2].vm);
    assert_true(buf.items[2].stashed);

    /* Query & restore preserve VM_SHARED_REF / VM_BACKING through old_vm_out. */
    uint64_t old_pa = 0;
    uint32_t old_vm = 0;
    assert_eq(0, arch_vmm_update_4k(root, pa1, TEST_USER_VA + 0x1000,
                                    VM_USER_RO | VM_SHARED_REF, &old_pa, &old_vm));
    assert_eq(pa1, old_pa);
    assert_eq((uint32_t)(VM_PROTNONE | VM_SHARED_REF), old_vm);

    assert_eq(0, arch_vmm_update_4k(root, pa2, TEST_USER_VA + 0x2000,
                                    VM_USER_RO | VM_NO_EXEC | VM_BACKING, &old_pa, &old_vm));
    assert_eq(pa2, old_pa);
    assert_eq((uint32_t)(VM_PROTNONE | VM_BACKING), old_vm);

    vmm_test_user_mm_set_owned_root(NULL);
    vmm_test_pmm_reset();
}

HOST_CASE(aarch64_backend_4k, test_backend_4k_kernel_rw_normal, NULL, test_backend_4k_kernel_rw_normal, NULL);
HOST_CASE(aarch64_backend_4k, test_backend_4k_kernel_ro_normal, NULL, test_backend_4k_kernel_ro_normal, NULL);
HOST_CASE(aarch64_backend_4k, test_backend_4k_user_rw_normal, NULL, test_backend_4k_user_rw_normal, NULL);
HOST_CASE(aarch64_backend_4k, test_backend_4k_user_ro_normal, NULL, test_backend_4k_user_ro_normal, NULL);
HOST_CASE(aarch64_backend_4k, test_backend_4k_kernel_device, NULL, test_backend_4k_kernel_device, NULL);
HOST_CASE(aarch64_backend_4k, test_backend_4k_user_device, NULL, test_backend_4k_user_device, NULL);
HOST_CASE(aarch64_backend_4k, test_backend_2m_kernel_rw_normal, NULL, test_backend_2m_kernel_rw_normal, NULL);
HOST_CASE(aarch64_backend_4k, test_backend_2m_kernel_ro_normal, NULL, test_backend_2m_kernel_ro_normal, NULL);
HOST_CASE(aarch64_backend_4k, test_backend_2m_user_rw_normal, NULL, test_backend_2m_user_rw_normal, NULL);
HOST_CASE(aarch64_backend_4k, test_backend_2m_user_ro_normal, NULL, test_backend_2m_user_ro_normal, NULL);
HOST_CASE(aarch64_backend_4k, test_backend_2m_kernel_device, NULL, test_backend_2m_kernel_device, NULL);
HOST_CASE(aarch64_backend_4k, test_backend_2m_user_device, NULL, test_backend_2m_user_device, NULL);
HOST_CASE(aarch64_backend_4k, test_backend_rejects_nocache_without_noexec_leaf, NULL, test_backend_rejects_nocache_without_noexec_leaf, NULL);
HOST_CASE(aarch64_backend_4k, test_backend_rejects_nocache_without_noexec_block, NULL, test_backend_rejects_nocache_without_noexec_block, NULL);
HOST_CASE(aarch64_backend_4k, test_backend_rejects_all_four_reject_combos, NULL, test_backend_rejects_all_four_reject_combos, NULL);
HOST_CASE(aarch64_backend_4k, test_backend_software_bit_roundtrip, NULL, test_backend_software_bit_roundtrip, NULL);
HOST_CASE(aarch64_backend_4k, test_backend_4k_api_rejects_huge_flag, NULL, test_backend_4k_api_rejects_huge_flag, NULL);
HOST_CASE(aarch64_backend_4k, test_backend_2m_api_rejects_missing_huge_flag, NULL, test_backend_2m_api_rejects_missing_huge_flag, NULL);
HOST_CASE(aarch64_backend_4k, test_backend_split_noncanonical_va_linux_einval, NULL, test_backend_split_noncanonical_va_linux_einval, NULL);
HOST_CASE(aarch64_backend_4k, test_backend_split_published_root_linux_eperm, NULL, test_backend_split_published_root_linux_eperm, NULL);
HOST_CASE(aarch64_backend_4k, test_backend_split_alloc_fail_linux_enomem, NULL, test_backend_split_alloc_fail_linux_enomem, NULL);
HOST_CASE(aarch64_backend_4k, test_backend_unmap_2m_empty_slot_linux_enoent, NULL, test_backend_unmap_2m_empty_slot_linux_enoent, NULL);
HOST_CASE(aarch64_backend_4k, test_backend_user_root_update_and_query_contract, NULL, test_backend_user_root_update_and_query_contract, NULL);
HOST_CASE(aarch64_backend_4k, test_backend_user_root_rejects_kernel_va_and_bare_rw, NULL, test_backend_user_root_rejects_kernel_va_and_bare_rw, NULL);
HOST_CASE(aarch64_backend_4k, test_backend_user_root_rw_to_none_to_rw, NULL, test_backend_user_root_rw_to_none_to_rw, NULL);
HOST_CASE(aarch64_backend_4k, test_backend_user_root_none_unmap_returns_pa, NULL, test_backend_user_root_none_unmap_returns_pa, NULL);
HOST_CASE(aarch64_backend_4k, test_backend_detached_root_invalid_va_and_absent, NULL, test_backend_detached_root_invalid_va_and_absent, NULL);
HOST_CASE(aarch64_backend_4k, test_backend_user_root_map_new_rejects_none, NULL, test_backend_user_root_map_new_rejects_none, NULL);
HOST_CASE(aarch64_backend_4k, test_backend_user_root_busy_rejects_writes, NULL, test_backend_user_root_busy_rejects_writes, NULL);
HOST_CASE(aarch64_backend_4k, test_user_vm_leaf_adapter_states, NULL, test_user_vm_leaf_adapter_states, NULL);
HOST_CASE(aarch64_backend_4k, test_user_vm_replace_cow_contract, NULL, test_user_vm_replace_cow_contract, NULL);
HOST_CASE(aarch64_backend_4k, test_backend_walk_4k_gates_and_4bit_protnone_roundtrip, NULL, test_backend_walk_4k_gates_and_4bit_protnone_roundtrip, NULL);
HOST_CASE(aarch64_backend_4k, test_cow_replace_prewrite_failure, NULL, test_cow_replace_prewrite_failure, NULL);
HOST_CASE(aarch64_backend_4k, test_cow_replace_postwrite_mismatch, NULL, test_cow_replace_postwrite_mismatch, NULL);
TEST_FUNC(test_backend_user_batch_admission_and_ops)
{
    mock_pool_reset();
    vmm_test_pmm_reset();

    uint64_t *root = fresh_managed_user_root();
    assert_not_null(root);

    /* Reject NULL out handle. */
    assert_eq(-EINVAL, arch_vmm_user_batch_begin(root, true, NULL));

    /* Reject kernel_map root (batch is strictly for detached user roots). */
    struct aarch64_vmm_user_batch bad = { .pgdir = root, .write = true, .valid = true };
    kernel_map = (ptbl_t)root;
    assert_eq(-EINVAL, arch_vmm_user_batch_begin(root, true, &bad));
    assert_false(bad.valid);
    kernel_map = NULL;

    /* Reject unknown / unowned root. */
    uint64_t fake_root = 0;
    assert_eq(-EINVAL, arch_vmm_user_batch_begin(&fake_root, true, &bad));
    assert_false(bad.valid);

    /* Reject busy / published root on write admission. */
    vmm_test_user_mm_set_busy(1);
    assert_eq(-EBUSY, arch_vmm_user_batch_begin(root, true, &bad));
    assert_false(bad.valid);
    vmm_test_user_mm_set_busy(0);

    /* Reject invalid or read-only batch handles on write ops. */
    struct aarch64_vmm_user_batch ro_batch;
    assert_eq(0, arch_vmm_user_batch_begin(root, false, &ro_batch));
    assert_true(ro_batch.valid);
    assert_eq(-EINVAL, arch_vmm_user_batch_map_4k(&bad, 0x5000ULL, TEST_USER_VA, VM_USER_RW | VM_NO_EXEC));
    assert_eq(-EINVAL, arch_vmm_user_batch_map_4k(&ro_batch, 0x5000ULL, TEST_USER_VA, VM_USER_RW | VM_NO_EXEC));
    assert_eq(-EINVAL, arch_vmm_user_batch_update_4k(&ro_batch, 0x5000ULL, TEST_USER_VA, VM_USER_RO | VM_NO_EXEC, NULL, NULL));
    assert_eq(-EINVAL, arch_vmm_user_batch_unmap_4k(&ro_batch, TEST_USER_VA, NULL, NULL));

    /* O(1) admission across 8 map + 8 update (incl. PROTNONE) + 8 unmap ops. */
    vmm_test_user_mm_reset_counts();
    struct aarch64_vmm_user_batch batch;
    assert_eq(0, arch_vmm_user_batch_begin(root, true, &batch));
    assert_true(batch.valid);
    assert_eq(1u, vmm_test_user_mm_owns_root_calls());
    assert_eq(1u, vmm_test_user_mm_root_busy_calls());

    for (unsigned i = 0; i < 8u; i++) {
        uint64_t pa = 0x10000ULL + (uint64_t)i * 0x1000ULL;
        uint64_t va = TEST_USER_VA + (uint64_t)i * 0x1000ULL;
        vmm_test_pmm_mark(pa);
        assert_eq(0, arch_vmm_user_batch_map_4k(&batch, pa, va,
                                                VM_USER_RW | VM_NO_EXEC));
    }
    for (unsigned i = 0; i < 8u; i++) {
        uint64_t pa = 0x10000ULL + (uint64_t)i * 0x1000ULL;
        uint64_t va = TEST_USER_VA + (uint64_t)i * 0x1000ULL;
        uint64_t old_pa = 0;
        uint32_t old_vm = 0;
        uint32_t next_vm = (i & 1u) ? (VM_PROTNONE | VM_SHARED_REF)
                                    : (VM_USER_RO | VM_NO_EXEC | VM_SHARED_REF | VM_COW);
        assert_eq(0, arch_vmm_user_batch_update_4k(&batch, pa, va, next_vm,
                                                   &old_pa, &old_vm));
        assert_eq(pa, old_pa);
        assert_eq((uint32_t)(VM_USER_RW | VM_NO_EXEC), old_vm);
    }
    for (unsigned i = 0; i < 8u; i++) {
        uint64_t pa = 0x10000ULL + (uint64_t)i * 0x1000ULL;
        uint64_t va = TEST_USER_VA + (uint64_t)i * 0x1000ULL;
        uint64_t got_pa = 0;
        uint32_t got_vm = 0;
        int rc = arch_vmm_user_batch_unmap_4k(&batch, va, &got_pa, &got_vm);
        assert_eq(pa, got_pa);
        if (i & 1u) {
            assert_eq(AARCH64_PT_EPROT_NONE, rc);
            assert_eq((uint32_t)(VM_PROTNONE | VM_SHARED_REF), got_vm);
        } else {
            assert_eq(0, rc);
            assert_eq((uint32_t)(VM_USER_RO | VM_NO_EXEC | VM_SHARED_REF | VM_COW), got_vm);
        }
    }

    /* All 24 bulk leaf ops still only triggered 1 owns_root + 1 root_busy check. */
    assert_eq(1u, vmm_test_user_mm_owns_root_calls());
    assert_eq(1u, vmm_test_user_mm_root_busy_calls());

    vmm_test_user_mm_set_owned_root(NULL);
    vmm_test_pmm_reset();
}

HOST_CASE(aarch64_backend_4k, test_user_stack_writer_across_l2_boundary, NULL, test_user_stack_writer_across_l2_boundary, NULL);
HOST_CASE(aarch64_backend_4k, test_backend_user_batch_admission_and_ops, NULL, test_backend_user_batch_admission_and_ops, NULL);

__attribute__((constructor))
static void aarch64_backend_4k_host_init(void)
{
    void *base = mmap((void *)(uintptr_t)ARCH_PAGE_OFFSET,
                      0x200000ULL,
                      PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED,
                      -1, 0);
    if (base == MAP_FAILED) abort();
    memset(base, 0, 0x200000ULL);
    kernel_map = NULL;
}

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
