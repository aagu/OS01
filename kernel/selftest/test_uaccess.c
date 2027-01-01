// kernel/selftest/test_uaccess.c — kernel selftest for the uaccess primitives
// (Tasks 1-2).  This is the make-or-break gate BEFORE any syscall-site
// wiring: it must deterministically prove (a) the cross-level walker,
// (b) the _ft longjmp fault-recovery path, (c) cross-page correctness
// with non-contiguous physical pages, (d) the _ft_res cleanup callback,
// and (e) the real guest #PF longjmp through the common intr dispatch
// chain with full recovery-state restoration (intr-dispatch phase 1).
//
// Boot context (init_task, current->mm == &init_mm): init_mm.pgdir is
// NOT set (task.h:232 only initializes .lock) — syscall_check_user_range
// returns false (fail-closed) here.  copy_*_ft is parameterized by the
// live CR3 (arch_get_page_table) and current->addr_limit; we override
// addr_limit temporarily to the user value around each longjmp call.
//
// The page-table manipulation at 0x600000/0x601000 (live CR3) uses
// hierarchy-probing helpers (ensure_pt/restore_pt) so it works whether
// the region is unmapped or a 2MB huge PDE — restore is LIFO and runs
// on EVERY exit path including before any failing assert.
//
// Registered in selftest_run_all() under the OS01_SELFTEST gate.

#include <core/selftest.h>
#include <memory/uaccess.h>
#include <memory/memory.h>
#include <memory/vmm.h>
#include <arch/x86_64/pte.h>   // PAGE_* x86 hardware PTE bits (Task 14 split)
#include <memory/pmm.h>
#include <sched/task.h>
#include <core/printk.h>
#include <arch/mmu.h>
#include <errno.h>
#include <string.h>
#include <stdint.h>
#include <arch/x86_64/mmu.h>
#include <arch/x86_64/uaccess.h>
#include <arch/x86_64/vma.h>
#include <fs/vfs.h>
#include <log/log.h>
#include <memory/shared_backing.h>

// Page-flag alias (kernel header uses PAGE_USER; the brief uses PAGE_USER).
#ifndef PAGE_USER
#define PAGE_USER PAGE_USER
#endif

// ── Test helpers ─────────────────────────────────────────────
//
// SELFTEST_ASSERT(cond): prints a short reason on failure (so a boot-
// hang points at the right line) and returns -1 from the enclosing
// test fn.  Matches the pattern used in test_pgrp_signal.c.
#define SELFTEST_ASSERT(cond)                                              \
    do {                                                                    \
        if (!(cond)) {                                                      \
            serial_printk("[selftest] uaccess: FAIL @ %s:%d: %s\n",         \
                __FILE__, __LINE__, #cond);                                 \
            return -1;                                                      \
        }                                                                   \
    } while (0)

#define SELFTEST_FAIL_AT(fmt, ...)                                         \
    do {                                                                    \
        serial_printk("[selftest] uaccess: FAIL @ %s:%d: " fmt "\n",       \
            __FILE__, __LINE__, ##__VA_ARGS__);                             \
        return -1;                                                          \
    } while (0)

// ── Synthetic pgd builder (walker-only — copy_*_ft goes via CR3) ─
//
// g_pgd is a fully-synthetic 4-level table wired with the rows the
// walker test asserts against.  At any given moment g_pgd[0] points
// at one of several "chains" — each row of the spec's walker table
// installs the appropriate chain (then leaves it in place for the
// duration of its test).  All rows use VA 0x400000 (or 0x800000 for
// the 2MB test) so the per-row swap is the only variable.
//
//   chain_rw   4KB user+RW              (read+write OK)
//   chain_2m   2MB huge user+RW
//   chain_uss0 4KB leaf U/S=1, upper U/S=0   (walker must reject)
//   chain_rw0  4KB leaf RW=1, upper RW=0    (read OK, write rejected)
//   chain_ro   4KB user+RO                  (read OK, write rejected)
//
// 0x500000 has no mapping (no chain sets l2=2) — used for the
// unmapped-VA test.

// Bind the live test page tables to a temporary mm so user-copy validation
// exercises the same address-space contract as a real syscall.
static ssize_t uaccess_probe(void *dst, const void *src, size_t n,
                      void (*on_fault)(void *), void *arg)
{
    mm_t probe = {0};
    probe.pgdir = arch_get_page_table();
    list_init(&probe.vma_list);
    spin_init(&probe.lock);
    mm_t *saved = current->mm;
    current->mm = &probe;
    ssize_t rc = copy_to_user_ft_res(dst, src, n, on_fault, arg);
    current->mm = saved;
    return rc;
}

static uint64_t *g_pgd;
static struct Page *g_pgd_page;

// Per-chain table pointers (virtual addresses).
static uint64_t *chain_rw_pud,   *chain_rw_pmd,   *chain_rw_pte;
static uint64_t *chain_2m_pud,   *chain_2m_pmd;
static uint64_t *chain_uss0_pud, *chain_uss0_pmd, *chain_uss0_pte;
static uint64_t *chain_rw0_pud,  *chain_rw0_pmd,  *chain_rw0_pte;
static uint64_t *chain_ro_pud,   *chain_ro_pmd,   *chain_ro_pte;

// Matching struct Page* for each chain table (so we can free_pages
// the 2 MB blocks at end of selftest instead of leaking them).
static struct Page *chain_rw_pud_page,   *chain_rw_pmd_page,   *chain_rw_pte_page;
static struct Page *chain_2m_pud_page,   *chain_2m_pmd_page;
static struct Page *chain_uss0_pud_page, *chain_uss0_pmd_page, *chain_uss0_pte_page;
static struct Page *chain_rw0_pud_page,  *chain_rw0_pmd_page,  *chain_rw0_pte_page;
static struct Page *chain_ro_pud_page,   *chain_ro_pmd_page,   *chain_ro_pte_page;

// Per-chain leaf 4 KB pages (separate alloc_pages calls; each one owns
// its own 2 MB granule, so each needs its own free_pages to avoid
// leaking it).
static struct Page *chain_rw_leaf_page;
static struct Page *chain_2m_leaf_page;
static struct Page *chain_uss0_leaf_page;
static struct Page *chain_rw0_leaf_page;
static struct Page *chain_ro_leaf_page;

// Allocate one 2 MB granule via alloc_pages() and return its
// kernel-mapped VA.  alloc_pages() counts 2 MB granules, NOT 4 KB
// pages: number=1 therefore reserves one whole 2 MB granule (see
// kernel/memory/pmm.c — pages_struct entries carry a 2 MB-aligned
// phy_address).  Only the first PAGE_4K_SIZE of it is zeroed, because
// that is the page-table page the callers use; the rest of the granule
// is untouched.  Also writes back the struct Page* via *out_pg so the
// caller can free_pages() the granule later.  Symmetric with
// restore_pt() which calls free_pages(*out_pg, 1).
static uint64_t *alloc_pgtbl_page_zeroed(struct Page **out_pg)
{
    *out_pg = (struct Page *)0;
    struct Page *pg = alloc_pages(ZONE_NORMAL, 1, 0);
    if (!pg) return (uint64_t *)0;
    uint64_t *v = (uint64_t *)Phy_To_Virt(pg->phy_address);
    memset(v, 0, PAGE_4K_SIZE);
    *out_pg = pg;
    return v;
}

// Install chain_X as g_pgd[0] for the duration of a test.
static void use_chain(uint64_t *pud)
{
    g_pgd[0] = Virt_To_Phy((uint64_t)pud) | PAGE_USER_PGD;
}

// Build a small synthetic pgd wired with the rows the walker tests
// exercise.  See header comment above for the chain layout.
static void build_synthetic_pgd(void)
{
    g_pgd = alloc_pgtbl_page_zeroed(&g_pgd_page);

    // chain_rw: 4KB user+RW at VA 0x400000 (l4=0,l3=0,l2=2,l1=0)
    {
        chain_rw_pud = alloc_pgtbl_page_zeroed(&chain_rw_pud_page);
        chain_rw_pmd = alloc_pgtbl_page_zeroed(&chain_rw_pmd_page);
        chain_rw_pte = alloc_pgtbl_page_zeroed(&chain_rw_pte_page);
        chain_rw_pud[0] = Virt_To_Phy((uint64_t)chain_rw_pmd) | PAGE_USER_PUD;
        chain_rw_pmd[2] = Virt_To_Phy((uint64_t)chain_rw_pte) | PAGE_USER_PUD;
        chain_rw_leaf_page = alloc_pages(ZONE_NORMAL, 1, 0);
        chain_rw_pte[0] = chain_rw_leaf_page->phy_address | PAGE_USER_PTE;
    }

    // chain_2m: 2MB huge user+RW at VA 0x800000 (l4=0,l3=0,l2=4)
    {
        chain_2m_pud = alloc_pgtbl_page_zeroed(&chain_2m_pud_page);
        chain_2m_pmd = alloc_pgtbl_page_zeroed(&chain_2m_pmd_page);
        chain_2m_pud[0] = Virt_To_Phy((uint64_t)chain_2m_pmd) | PAGE_USER_PUD;
        chain_2m_leaf_page = alloc_pages(ZONE_NORMAL, 1, 0);
        chain_2m_pmd[4] = (chain_2m_leaf_page->phy_address & ~(uint64_t)0x1FFFFFULL) | PAGE_USER_PMD;
    }

    // chain_uss0: 4KB leaf U/S=1, upper U/S=0 — walker rejects
    {
        chain_uss0_pud = alloc_pgtbl_page_zeroed(&chain_uss0_pud_page);
        chain_uss0_pmd = alloc_pgtbl_page_zeroed(&chain_uss0_pmd_page);
        chain_uss0_pte = alloc_pgtbl_page_zeroed(&chain_uss0_pte_page);
        chain_uss0_pud[0] = Virt_To_Phy((uint64_t)chain_uss0_pmd)
                           | PAGE_KERNEL_PUD;   // U/S=0 here
        chain_uss0_pmd[2] = Virt_To_Phy((uint64_t)chain_uss0_pte) | PAGE_USER_PUD;
        chain_uss0_leaf_page = alloc_pages(ZONE_NORMAL, 1, 0);
        chain_uss0_pte[0] = chain_uss0_leaf_page->phy_address | PAGE_USER_PTE;   // leaf U/S=1
    }

    // chain_rw0: 4KB leaf RW=1, upper RW=0 — read OK, write rejected
    {
        chain_rw0_pud = alloc_pgtbl_page_zeroed(&chain_rw0_pud_page);
        chain_rw0_pmd = alloc_pgtbl_page_zeroed(&chain_rw0_pmd_page);
        chain_rw0_pte = alloc_pgtbl_page_zeroed(&chain_rw0_pte_page);
        chain_rw0_pud[0] = Virt_To_Phy((uint64_t)chain_rw0_pmd) | PAGE_USER_PUD;
        chain_rw0_pmd[2] = Virt_To_Phy((uint64_t)chain_rw0_pte)
                          | (PAGE_USER_PUD & ~(uint64_t)PAGE_WRITE); // upper RW=0
        chain_rw0_leaf_page = alloc_pages(ZONE_NORMAL, 1, 0);
        chain_rw0_pte[0] = chain_rw0_leaf_page->phy_address | PAGE_USER_PTE;    // leaf RW=1
    }

    // chain_ro: 4KB user+RO at VA 0x400000 — read OK, write rejected
    {
        chain_ro_pud = alloc_pgtbl_page_zeroed(&chain_ro_pud_page);
        chain_ro_pmd = alloc_pgtbl_page_zeroed(&chain_ro_pmd_page);
        chain_ro_pte = alloc_pgtbl_page_zeroed(&chain_ro_pte_page);
        chain_ro_pud[0] = Virt_To_Phy((uint64_t)chain_ro_pmd) | PAGE_USER_PUD;
        chain_ro_pmd[2] = Virt_To_Phy((uint64_t)chain_ro_pte) | PAGE_USER_PUD;
        chain_ro_leaf_page = alloc_pages(ZONE_NORMAL, 1, 0);
        chain_ro_pte[0] = chain_ro_leaf_page->phy_address | PAGE_USER_PTE_RO;  // RO leaf
    }
    // 0x500000 (l2=2) is intentionally NOT mapped in any chain (the
    // unmapped test runs before use_chain is called).
}

// ── Live-CR3 hierarchy-probing helpers ───────────────────────
//
// For 0x600000/0x601000 the boot page table might:
//   - have no entries in the user half (pgd[0] = 0) — we must create
//     pud -> pmd -> pte (alloc + write + record original = 0)
//   - have a 2MB huge PDE at l2[3] (PAGE_HUGE set) — we must SPLIT it:
//     build a fresh pte with all 512 4KB subpages mapping the same
//     2 MB (preserving access for any code that happened to be using
//     a VA in 0x600000..0x7fffff), then replace the PDE with a
//     non-leaf table pointer.  Record the original PDE for restore.
//
// These helpers never touch a leaf they didn't create: they only ever
// probe/save/modify the intermediate slots needed to reach a fresh
// leaf, and they record every modification so restore is exact.

struct test_map_ctx {
    uint64_t  va;
    uint64_t  saved_l4, saved_l3, saved_l2;   // originals (0 = absent, allocated)
    uint64_t  saved_pmd;                      // original 2MB PMD if we split
    uint64_t  *new_l3, *new_l2, *new_pte;    // test-only tables we created
    struct Page *new_l3_page, *new_l2_page, *new_pte_page;  // matching 2 MB blocks for free_pages()
    uint64_t  *leaf_slot;                     // pointer into a table to leaf PTE
    int       created_l3;
    int       created_l2;
    int       created_pte;
    int       split_2m;
};

// Walk l4->l3->l2, creating intermediates as needed, then split the
// l2 PDE if it's a 2MB huge page.  Return the leaf slot pointer
// (zero on alloc failure).
static uint64_t *ensure_pt(uint64_t *pgd, uint64_t va, struct test_map_ctx *ctx)
{
    memset(ctx, 0, sizeof(*ctx));
    ctx->va = va;
    uint64_t l4 = (va >> 39) & 0x1FF;
    uint64_t l3 = (va >> 30) & 0x1FF;
    uint64_t l2 = (va >> 21) & 0x1FF;
    uint64_t l1 = (va >> 12) & 0x1FF;

    // ── l4 ──────────────────────────────────────────────────────
    ctx->saved_l4 = pgd[l4];
    if (!(pgd[l4] & PAGE_VALID)) {
        ctx->new_l3 = alloc_pgtbl_page_zeroed(&ctx->new_l3_page);
        if (!ctx->new_l3) return (uint64_t *)0;
        pgd[l4] = Virt_To_Phy((uint64_t)ctx->new_l3) | PAGE_USER_PGD;
        ctx->created_l3 = 1;
    }
    pgd[l4] |= PAGE_USER | PAGE_WRITE;
    uint64_t *pud = (uint64_t *)Phy_To_Virt(pgd[l4] & X86_PTE_4K_PA_MASK);

    // ── l3 ──────────────────────────────────────────────────────
    ctx->saved_l3 = pud[l3];
    if (!(pud[l3] & PAGE_VALID)) {
        ctx->new_l2 = alloc_pgtbl_page_zeroed(&ctx->new_l2_page);
        if (!ctx->new_l2) return (uint64_t *)0;
        pud[l3] = Virt_To_Phy((uint64_t)ctx->new_l2) | PAGE_USER_PUD;
        ctx->created_l2 = 1;
    }
    pud[l3] |= PAGE_USER | PAGE_WRITE;
    uint64_t *pmd = (uint64_t *)Phy_To_Virt(pud[l3] & X86_PTE_4K_PA_MASK);

    // ── l2: split 2MB huge or create table ──────────────────────
    uint64_t l2val = pmd[l2];
    ctx->saved_l2 = l2val;
    if (l2val & PAGE_HUGE) {
        // 2MB huge PDE — split into 512 4KB PTEs that preserve the
        // original mapping (all 511 sibling 4KB pages remain reachable).
        ctx->new_pte = alloc_pgtbl_page_zeroed(&ctx->new_pte_page);
        if (!ctx->new_pte) return (uint64_t *)0;
        uint64_t base = l2val & ~(uint64_t)0x1FFFFFULL;
        // Leaf PTE perms: P,RW,U/S, PWT,PCD,A,D, G(8) preserved; PS(7)=0;
        // PAT(12)->PTE(7); XD(63) preserved.  Strip physical bits.
        uint64_t perm_bits = l2val & (0x7FULL | 0x100ULL);
        uint64_t pat_bit   = (l2val & 0x1000ULL) >> 5;
        uint64_t xd_bit    = l2val & 0x8000000000000000ULL;
        uint64_t leaf_perm = perm_bits | pat_bit | xd_bit;
        for (int i = 0; i < 512; i++) {
            ctx->new_pte[i] = (base + ((uint64_t)i << 12)) | leaf_perm;
        }
        // Non-leaf table entry: present, RW, U/S (so user walks succeed).
        // PS(7)=0, no PAT, no physical-address bits.
        uint64_t table_perm = (l2val & (0x7FULL | 0x100ULL))
                            | (l2val & 0x8000000000000000ULL);
        ctx->saved_pmd = l2val;
        pmd[l2] = Virt_To_Phy((uint64_t)ctx->new_pte) | table_perm;
        ctx->created_pte = 1;
        ctx->split_2m = 1;
    } else if (!(l2val & PAGE_VALID)) {
        ctx->new_pte = alloc_pgtbl_page_zeroed(&ctx->new_pte_page);
        if (!ctx->new_pte) return (uint64_t *)0;
        pmd[l2] = Virt_To_Phy((uint64_t)ctx->new_pte) | PAGE_USER_PUD;
        ctx->created_pte = 1;
    }
    pmd[l2] |= PAGE_USER | PAGE_WRITE;
    uint64_t *pte = (uint64_t *)Phy_To_Virt(pmd[l2] & X86_PTE_4K_PA_MASK);

    ctx->leaf_slot = &pte[l1];
    return ctx->leaf_slot;
}

// Restore what ensure_pt created.  Call in LIFO order across ctxs.
// Within a single ctx: leaf slot was already restored by the caller
// (saved_a/b).  We only need to: free any test-only tables and put
// the parent slots back to their original values.
static void restore_pt(struct test_map_ctx *ctx)
{
    if (!ctx || !ctx->va) return;
    uint64_t l4 = (ctx->va >> 39) & 0x1ff;
    uint64_t l3 = (ctx->va >> 30) & 0x1ff;
    uint64_t l2 = (ctx->va >> 21) & 0x1ff;
    uint64_t *pgd = (uint64_t *)Phy_To_Virt((uint64_t)arch_get_page_table());
    if (pgd[l4] & PAGE_VALID) {
        uint64_t *pud = (uint64_t *)Phy_To_Virt(pgd[l4] & X86_PTE_4K_PA_MASK);
        if (pud[l3] & PAGE_VALID) {
            uint64_t *pmd = (uint64_t *)Phy_To_Virt(pud[l3] & X86_PTE_4K_PA_MASK);
            pmd[l2] = ctx->saved_l2;
        }
        pud[l3] = ctx->saved_l3;
    }
    pgd[l4] = ctx->saved_l4;
    arch_flush_tlb_all();
    if (ctx->new_pte_page) free_pages(ctx->new_pte_page, 1);
    if (ctx->new_l2_page) free_pages(ctx->new_l2_page, 1);
    if (ctx->new_l3_page) free_pages(ctx->new_l3_page, 1);
    memset(ctx, 0, sizeof(*ctx));
}

// ── selftest entry point ──────────────────────────────────────
static int cleanup_ran;
static void cb_cleanup(void *arg)
{
    (void)arg;
    cleanup_ran = 1;
}

// ── Dispatch longjmp restore sub-case (intr-dispatch phase 1, Task 5) ──
//
// Spec §9.3 "真实 guest 非局部恢复是独立硬门槛": prove that a REAL
// guest #PF travels the migrated chain
//
//   memcpy -> #PF -> do_page_fault (thin entry) -> arch_intr_dispatch()
//          -> x86 private #PF handler -> __builtin_longjmp
//
// and comes back with the task's recovery state intact.  The READ
// primitive copy_from_user_ft_res is mandatory here: unlike
// copy_to_user_ft_res it has NO prepare_user_write_range pre-check, so
// an absent source page genuinely executes the faulting read — a
// -EFAULT from this function can only come from the setjmp recovery
// branch.
//
// Discipline (same as Steps 4-9 above): every observation is recorded
// into a local FIRST; the live page table, TLB and addr_limit are
// restored on the single cleanup exit; only then do the asserts run —
// an assert failure must never leak page-table or addr_limit changes.

#define UACCESS_DISPATCH_TEST_VA 0x602000ULL

static int dispatch_cleanup_count;
static void cb_dispatch_cleanup(void *arg)
{
    (void)arg;
    dispatch_cleanup_count++;    // observable side effect: exact count
}

static int test_uaccess_dispatch_longjmp_restore(void)
{
    static const uint8_t payload[16] = {
        0xE1, 0x2B, 0x7C, 0x09, 0x5D, 0xF3, 0x86, 0x1A,
        0xB4, 0x4E, 0xD0, 0x37, 0x93, 0x6F, 0xC2, 0x18
    };

    // Test-exclusive low page, managed via ensure_pt on the LIVE page
    // table (never current->mm->pgdir — init_mm.pgdir is NULL here).
    // Runs after Step 9's LIFO restore, so the 0x600000 2MB region is
    // back to its original state and ensure_pt re-splits it for us.
    uint64_t *pgd_live = (uint64_t *)Phy_To_Virt((uint64_t)arch_get_page_table());
    if (!pgd_live)
        SELFTEST_FAIL_AT("arch_get_page_table returned NULL");

    struct test_map_ctx ctx = {0};
    uint64_t *slot = ensure_pt(pgd_live, UACCESS_DISPATCH_TEST_VA, &ctx);
    if (!slot) {
        restore_pt(&ctx);        // ensure_pt may have linked parents first
        SELFTEST_FAIL_AT("ensure_pt(0x%lx) returned NULL",
                         (unsigned long)UACCESS_DISPATCH_TEST_VA);
    }
    uint64_t saved_leaf = *slot;

    // Fresh physical page for the succeeding read (subpage 0 of a
    // dedicated 2MB block; freed with free_pages(pg, 1)).
    struct Page *pg = alloc_pages(ZONE_NORMAL, 1, 0);

    // ── Observations: recorded here, asserted only after cleanup ──
    int     absent_ok    = 0;   // live walk sees no leaf/huge mapping
    int     leaf_invalid = 0;   // direct leaf-slot probe
    ssize_t rc_fault     = 1;   // faulting read return
    int     cnt_fault    = -1;  // cleanup count after the fault
    int     fld_fault    = 0;   // 3 recovery fields restored after fault
    int     dst_intact   = 0;   // faulting read copied zero bytes
    int     setup_ok     = (pg != NULL);
    ssize_t rc_ok        = -1;  // succeeding read return
    int     cnt_ok       = -1;  // cleanup count after succeeding read
    int     fld_ok       = 0;   // recovery fields still restored
    int     bytes_ok     = 0;   // succeeding read payload correct

    void **saved_jmp = current->fault_jmp;
    void (*saved_cb)(void *) = current->fault_cleanup;
    void *saved_arg = current->fault_cleanup_arg;
    uint64_t saved_limit = current->addr_limit;

    if (setup_ok) {
        // 1. Make the source page genuinely absent and PROVE it with a
        //    live walk of the real page tables — never assume a hole.
        *slot = 0;
        arch_flush_tlb_page(UACCESS_DISPATCH_TEST_VA);
        absent_ok    = !arch_user_range_accessible(pgd_live,
                                                   UACCESS_DISPATCH_TEST_VA,
                                                   16, false);
        leaf_invalid = !(*slot & PAGE_VALID);

        // 2. Faulting read: real absent user source, valid kernel dst,
        //    non-zero length, production primitive, no lock held.
        uint8_t kdst[16];
        memset(kdst, 0x5A, sizeof(kdst));
        dispatch_cleanup_count = 0;
        current->addr_limit = 0x00007FFFFFFFFFFFULL;
        rc_fault = copy_from_user_ft_res(kdst,
                                         (const void *)UACCESS_DISPATCH_TEST_VA,
                                         sizeof(kdst),
                                         cb_dispatch_cleanup, NULL);
        current->addr_limit = saved_limit;
        cnt_fault = dispatch_cleanup_count;
        fld_fault = (current->fault_jmp == saved_jmp) &&
                    (current->fault_cleanup == saved_cb) &&
                    (current->fault_cleanup_arg == saved_arg);
        uint8_t intact = 1;
        for (size_t i = 0; i < sizeof(kdst); i++)
            if (kdst[i] != 0x5A) intact = 0;
        dst_intact = intact;

        // 3. Succeeding read on a validly mapped source of the same
        //    non-zero length: the task must keep running normally.
        uint8_t *kpage = (uint8_t *)Phy_To_Virt(pg->phy_address);
        memcpy(kpage, payload, sizeof(payload));
        *slot = pg->phy_address | PAGE_USER_PTE;
        arch_flush_tlb_page(UACCESS_DISPATCH_TEST_VA);

        memset(kdst, 0, sizeof(kdst));
        current->addr_limit = 0x00007FFFFFFFFFFFULL;
        rc_ok = copy_from_user_ft_res(kdst,
                                      (const void *)UACCESS_DISPATCH_TEST_VA,
                                      sizeof(kdst),
                                      cb_dispatch_cleanup, NULL);
        current->addr_limit = saved_limit;
        cnt_ok = dispatch_cleanup_count;
        fld_ok = (current->fault_jmp == saved_jmp) &&
                 (current->fault_cleanup == saved_cb) &&
                 (current->fault_cleanup_arg == saved_arg);
        bytes_ok = memcmp(kdst, payload, sizeof(payload)) == 0;
    }

    // ── Single cleanup exit: leaf, TLB, page-table resources, phys
    //    page; addr_limit is already restored after each probe above. ──
    *slot = saved_leaf;
    arch_flush_tlb_page(UACCESS_DISPATCH_TEST_VA);
    restore_pt(&ctx);
    if (pg) free_pages(pg, 1);

    // ── Assert on the recorded observations only now ──
    SELFTEST_ASSERT(setup_ok);
    SELFTEST_ASSERT(absent_ok);           // precondition proven, not assumed
    SELFTEST_ASSERT(leaf_invalid);
    SELFTEST_ASSERT(rc_fault == -EFAULT); // only reachable via longjmp
    SELFTEST_ASSERT(cnt_fault == 1);      // cleanup ran exactly once
    SELFTEST_ASSERT(fld_fault);           // fault_jmp/cleanup/arg restored
    SELFTEST_ASSERT(dst_intact);          // no partial copy escaped
    SELFTEST_ASSERT(rc_ok == 16);         // task kept executing
    SELFTEST_ASSERT(cnt_ok == cnt_fault); // success path fires no cleanup
    SELFTEST_ASSERT(fld_ok);              // recovery fields still restored
    SELFTEST_ASSERT(bytes_ok);            // bytes really came from the page

    // Marker only after every assertion AND every cleanup succeeded —
    // consumed by the Task 6 gate (must appear exactly once).
    serial_printk("[selftest] uaccess: dispatch longjmp restore OK\n");
    return 0;
}

static int read_cold_string(vfs_node_t *node, uint64_t offset, uint64_t size,
                            void *buf)
{
    (void)node;
    if (offset != 0 || size != PAGE_4K_SIZE || spin_is_locked(&current->mm->lock))
        return -EIO;
    memcpy((char *)buf + PAGE_4K_SIZE - 3, "ok", 3);
    return PAGE_4K_SIZE;
}

/* The fixture lives in static storage: an mm_t, a vma_t and a vfs_node_t
 * do not fit into the 512-byte stack frame the kernel selftest is allowed
 * to use (the stack-frame static audit rejects a larger frame).  The
 * selftest runs on the boot thread, so one instance is enough. */
static struct {
    mm_t       mm;
    vma_t      vma;
    vfs_node_t node;
} g_cold_page_fixture;

static int test_uaccess_cold_page_permissions(void)
{
    uint64_t va = UACCESS_DISPATCH_TEST_VA;
    mm_t *mm = &g_cold_page_fixture.mm;
    vma_t *vma = &g_cold_page_fixture.vma;
    vfs_node_t *node = &g_cold_page_fixture.node;
    memset(mm, 0, sizeof(*mm));
    memset(vma, 0, sizeof(*vma));
    memset(node, 0, sizeof(*node));
    mm->pgdir = arch_get_page_table();
    struct test_map_ctx ctx = {0};
    uint64_t *slot = ensure_pt((uint64_t *)Phy_To_Virt((uint64_t)mm->pgdir),
                               va, &ctx);
    if (!slot) {
        restore_pt(&ctx);
        return -1;
    }

    uint64_t saved_pte = *slot;
    *slot = 0;
    arch_flush_tlb_page(va);

    spin_init(&mm->lock);
    list_init(&mm->vma_list);
    vma->vm_start = va;
    vma->vm_end = va + PAGE_4K_SIZE;
    vma->vm_flags = VMA_SHARED | VMA_ANON;
    list_init(&vma->list);
    vm_area_insert_sorted(mm, vma);
    int rc = shared_backing_create_anon(&vma->vm_shared_backing);
    bool perms_ok = false;
    if (rc == 0) {
        perms_ok = x86_map_shared_fault(mm, va) == -EFAULT;
        vma->vm_flags |= VMA_PROT_READ;
        perms_ok = perms_ok &&
                   x86_map_shared_access(mm, va, USER_VM_ACCESS_WRITE) == -EFAULT &&
                   x86_map_shared_access(mm, va, USER_VM_ACCESS_EXEC) == -EFAULT &&
                   *slot == 0 && mm->resident_bytes == 0;
        shared_backing_put(vma->vm_shared_backing);
        vma->vm_shared_backing = NULL;
    }

    static const vfs_file_ops_t ops = { .read = read_cold_string };
    node->f_ops = &ops;
    vma->vm_file = node;
    vma->vm_flags = VMA_PROT_READ;
    mm_t *old_mm = current->mm;
    uint64_t old_limit = current->addr_limit;
    current->mm = mm;
    current->addr_limit = va + PAGE_4K_SIZE * 2;
    uint64_t str = va + PAGE_4K_SIZE - 3;

    int unprepared = strnlen_user((const void *)str, 8);
    bool stayed_absent = *slot == 0 && mm->resident_bytes == 0;
    int prepared = syscall_strnlen_user(str, 8);
    uint64_t mapped = *slot;
    current->addr_limit = old_limit;
    current->mm = old_mm;
    *slot = saved_pte;
    restore_pt(&ctx);
    if (mapped & PAGE_VALID)
        free_4k_page(x86_pte_4k_pa(mapped));

    SELFTEST_ASSERT(perms_ok);
    SELFTEST_ASSERT(unprepared == -EFAULT && stayed_absent);
    SELFTEST_ASSERT(prepared == 2 && (mapped & PAGE_VALID));
    SELFTEST_ASSERT(mm->resident_bytes == PAGE_4K_SIZE);
    log_info("uaccess: cold file page and shared fault permissions OK\n");
    return 0;
}

int selftest_uaccess(void)
{
    serial_printk("[selftest] uaccess: start\n");

    // ── Step 1: walker-only tests on a synthetic pgd ──────────
    build_synthetic_pgd();
    if (!g_pgd) SELFTEST_FAIL_AT("build_synthetic_pgd returned NULL");

    // VA 0x500000 (unmapped — no chain sets l2=2)
    SELFTEST_ASSERT(!arch_user_range_accessible(g_pgd, 0x500000, 4096, false));

    // 0x400000 4KB present+user+RW: read & write OK (chain_rw)
    use_chain(chain_rw_pud);
    SELFTEST_ASSERT(arch_user_range_accessible(g_pgd, 0x400000, 4096, false));
    SELFTEST_ASSERT(arch_user_range_accessible(g_pgd, 0x400000, 4096, true));

    // 0x400000 4KB user+RO (chain_ro): read OK, write rejected
    use_chain(chain_ro_pud);
    SELFTEST_ASSERT(arch_user_range_accessible(g_pgd, 0x400000, 4096, false));
    SELFTEST_ASSERT(!arch_user_range_accessible(g_pgd, 0x400000, 4096, true));

    // Upper U/S=0 (chain_uss0): leaf U/S=1 but pud has U/S=0 -> reject
    use_chain(chain_uss0_pud);
    SELFTEST_ASSERT(!arch_user_range_accessible(g_pgd, 0x400000, 4096, false));

    // Upper RW=0 (chain_rw0): read OK, write rejected
    use_chain(chain_rw0_pud);
    SELFTEST_ASSERT(arch_user_range_accessible(g_pgd, 0x400000, 4096, false));
    SELFTEST_ASSERT(!arch_user_range_accessible(g_pgd, 0x400000, 4096, true));

    // 2MB huge at 0x800000 (chain_2m)
    // COW eligibility never overrides a read-only upper-level entry.
    chain_ro_pte[0] |= PAGE_COW;
    use_chain(chain_ro_pud);
    SELFTEST_ASSERT(arch_user_range_accessible(g_pgd, 0x400000, 4096, true));
    chain_ro_pte[0] &= ~PAGE_COW;
    chain_rw0_pte[0] |= PAGE_COW;
    use_chain(chain_rw0_pud);
    SELFTEST_ASSERT(!arch_user_range_accessible(g_pgd, 0x400000, 4096, true));
    chain_rw0_pte[0] &= ~PAGE_COW;

    use_chain(chain_2m_pud);
    SELFTEST_ASSERT(arch_user_range_accessible(g_pgd, 0x800000, 4096, false));
    SELFTEST_ASSERT(arch_user_range_accessible(g_pgd, 0x800000, 4096, true));

    // Cross-two-pages: 0x600ff0..0x601010 spans the boundary at
    // 0x601000.  Build a dedicated chain for this row (it needs l2=3).
    {
        struct Page *pml3_page, *pml2_page, *pml1_page;
        uint64_t *pud = alloc_pgtbl_page_zeroed(&pml3_page);
        uint64_t *pmd = alloc_pgtbl_page_zeroed(&pml2_page);
        uint64_t *pte = alloc_pgtbl_page_zeroed(&pml1_page);
        pud[0] = Virt_To_Phy((uint64_t)pmd) | PAGE_USER_PUD;
        pmd[3] = Virt_To_Phy((uint64_t)pte) | PAGE_USER_PUD;
        struct Page *p0 = alloc_pages(ZONE_NORMAL, 1, 0);
        struct Page *p1 = alloc_pages(ZONE_NORMAL, 1, 0);
        pte[0] = p0->phy_address | PAGE_USER_PTE;
        pte[1] = p1->phy_address | PAGE_USER_PTE;
        use_chain(pud);
        SELFTEST_ASSERT(arch_user_range_accessible(g_pgd, 0x600ff0, 32, false));
        SELFTEST_ASSERT(arch_user_range_accessible(g_pgd, 0x600ff0, 32, true));
        // Free chain (each is its own 2 MB block; free_pages(pg, 1) releases it).
        free_pages(p0, 1);
        free_pages(p1, 1);
        free_pages(pml1_page, 1);
        free_pages(pml2_page, 1);
        free_pages(pml3_page, 1);
    }

    serial_printk("[selftest] uaccess: walker OK\n");

    // ── Step 2: address-math (boot ctx: init_mm.pgdir unset, fail-closed) ─
    SELFTEST_ASSERT(!syscall_check_user_range(0, 4, true));                  // NULL
    SELFTEST_ASSERT(!syscall_check_user_range(0x1, 4, true));                // < X86_USER_MIN_ADDR
    SELFTEST_ASSERT(!syscall_check_user_range(0xffff800000000000ULL, 4, true)); // kernel
    SELFTEST_ASSERT(!syscall_check_user_range(0x400000, (1ULL<<40), true));  // overflow
    SELFTEST_ASSERT(syscall_check_user_range(0x400000, 0, true));            // len==0
    serial_printk("[selftest] uaccess: address-math OK\n");

    // ── Step 3: longjmp path (unmapped VA -> #PF -> longjmp) ───
    // Boot context: addr_limit = 0xffff800000000000 (kernel).  Override to
    // user value so the do_page_fault gate sees cr2 < addr_limit.  The
    // boot kernel maps 0..2MB and 0x600000..0x800000 as 2MB huge PDEs,
    // so we use 0x40000000 (in the unmapped 1GB..2GB gap) for the fault.
    uint64_t saved_limit = current->addr_limit;
    current->addr_limit = 0x00007FFFFFFFFFFFULL;
    char ksrc[32] = {1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,
                     17,18,19,20,21,22,23,24,25,26,27,28,29,30,31,32};
    ssize_t rc = uaccess_probe((void *)0x40000000, ksrc, 16, NULL, NULL);  // unmapped -> preparation rejects
    current->addr_limit = saved_limit;
    SELFTEST_ASSERT(rc == -EFAULT);
    serial_printk("[selftest] uaccess: unmapped output rejected\n");

    // ── Step 4: live-CR3 hierarchy-probing + cross-page + _ft_res ─
    // The boot context's pgd is the kernel pgd (CR3).  NEVER use
    // current->mm->pgdir here — init_mm.pgdir is NULL.
    uint64_t *cur_pml4 = (uint64_t *)Phy_To_Virt((uint64_t)arch_get_page_table());
    if (!cur_pml4) SELFTEST_FAIL_AT("arch_get_page_table returned NULL");

    struct test_map_ctx cta = {0}, ctb = {0};
    uint64_t *slot_a = ensure_pt(cur_pml4, 0x600000, &cta);
    if (!slot_a) SELFTEST_FAIL_AT("ensure_pt(0x600000) returned NULL");
    uint64_t saved_a = *slot_a;
    uint64_t *slot_b = ensure_pt(cur_pml4, 0x601000, &ctb);
    if (!slot_b) SELFTEST_FAIL_AT("ensure_pt(0x601000) returned NULL");
    uint64_t saved_b = *slot_b;

    // Allocate two genuinely non-adjacent 4KB pages by grabbing two
    // distinct 2 MB pages from the page allocator and using subpage 0
    // of each.  Two 2 MB blocks from alloc_pages are always at
    // >=2 MB apart, so pa and pb are guaranteed non-adjacent
    // (>=512 4 KB pages between them).  Free with free_pages(pg, 1)
    // — note the struct Page* is from alloc_pages, NOT a uint64 phys
    // from alloc_4k_page.
    struct Page *pgA = alloc_pages(ZONE_NORMAL, 1, 0);
    struct Page *pgB = alloc_pages(ZONE_NORMAL, 1, 0);
    if (!pgA || !pgB || pgA == pgB) {
        if (pgA) free_pages(pgA, 1);
        if (pgB) free_pages(pgB, 1);
        *slot_a = saved_a;
        *slot_b = saved_b;
        arch_flush_tlb_page(0x600000);
        arch_flush_tlb_page(0x601000);
        restore_pt(&ctb);
        restore_pt(&cta);
        SELFTEST_FAIL_AT("alloc_pages returned NULL or same 2MB block "
                         "(pgA=%p pgB=%p)", (void *)pgA, (void *)pgB);
    }
    uint64_t pa = pgA->phy_address;
    uint64_t pb = pgB->phy_address;
    // Hard gate: two distinct 2 MB blocks MUST be >=2 MB apart in
    // phys.  If this ever fires, that's a real allocator anomaly.
    if ((pa >> 12) + 1 == (pb >> 12)) {
        free_pages(pgA, 1);
        free_pages(pgB, 1);
        *slot_a = saved_a;
        *slot_b = saved_b;
        arch_flush_tlb_page(0x600000);
        arch_flush_tlb_page(0x601000);
        restore_pt(&ctb);
        restore_pt(&cta);
        SELFTEST_FAIL_AT("non-adjacency gate fired (pa=%lx pb=%lx)",
                         (unsigned long)pa, (unsigned long)pb);
    }

    // ── Step 5: cross-page no-short-count fault test ───────────
    // After ensure_pt split the 2MB PDE, BOTH pages are mapped (all
    // 512 4KB subpages of the original 2MB mapping are preserved).
    // For the fault test we explicitly zero slot_b (saving its
    // current value for restoration).
    *slot_a = pa | PAGE_USER_PTE;
    arch_flush_tlb_page(0x600000);
    *slot_b = 0;                            // genuinely unmap page B
    arch_flush_tlb_page(0x601000);

    current->addr_limit = 0x00007FFFFFFFFFFFULL;
    rc = uaccess_probe((void *)0x600ff0, ksrc, 32, NULL, NULL);   // spans into page B
    current->addr_limit = saved_limit;
    SELFTEST_ASSERT(rc == -EFAULT);

    // ── Step 6: cross-page correctness with non-contiguous phys ─
    *slot_b = pb | PAGE_USER_PTE;
    arch_flush_tlb_page(0x601000);
    uint8_t *kA = (uint8_t *)Phy_To_Virt(pa);
    uint8_t *kB = (uint8_t *)Phy_To_Virt(pb);
    memset(kA, 0xAA, 4096);
    memset(kB, 0xBB, 4096);

    current->addr_limit = 0x00007FFFFFFFFFFFULL;
    ssize_t n = uaccess_probe((void *)0x600ff0, ksrc, 32, NULL, NULL);
    current->addr_limit = saved_limit;
    SELFTEST_ASSERT(n == 32);
    SELFTEST_ASSERT(memcmp(kA + 0xff0, ksrc, 16) == 0);    // first 16B in page A
    SELFTEST_ASSERT(memcmp(kB, ksrc + 16, 16) == 0);      // last 16B in page B
    serial_printk("[selftest] uaccess: cross-page OK\n");

    // ── Step 7: _ft_res cleanup callback ───────────────────────
    // On-fault: cleanup MUST run.  Success: cleanup MUST NOT run.
    // Use 0x40000000 (in the 1GB..2GB unmapped gap) for the fault path.
    cleanup_ran = 0;

    current->addr_limit = 0x00007FFFFFFFFFFFULL;
    rc = uaccess_probe((void *)0x40000000, ksrc, 16, cb_cleanup, NULL);
    current->addr_limit = saved_limit;
    SELFTEST_ASSERT(rc == -EFAULT);
    SELFTEST_ASSERT(cleanup_ran == 1);                    // cleanup ran on fault

    cleanup_ran = 0;
    current->addr_limit = 0x00007FFFFFFFFFFFULL;
    rc = uaccess_probe((void *)0x600000, ksrc, 16, cb_cleanup, NULL);
    current->addr_limit = saved_limit;
    SELFTEST_ASSERT(rc == 16);
    SELFTEST_ASSERT(cleanup_ran == 0);                    // success: no cleanup
    serial_printk("[selftest] uaccess: _ft_res OK\n");

    // ── Step 8: strnlen_user ──────────────────────────────────
    // page-tail NUL: "AB\0" at offset 0xffc..0xffe of page A -> returns 2.
    uint8_t *kA2 = (uint8_t *)Phy_To_Virt(pa);
    kA2[0xffc] = 'A';
    kA2[0xffd] = 'B';
    kA2[0xffe] = '\0';
    arch_flush_tlb_page(0x600000);
    current->addr_limit = 0x00007FFFFFFFFFFFULL;
    int sl = strnlen_user((void *)0x600ffc, 64);
    current->addr_limit = saved_limit;
    SELFTEST_ASSERT(sl == 2);

    // no NUL within max: 64 bytes of non-NUL -> returns 64.
    memset(kA2, 'X', 4096);
    kA2[0xfff] = 'X';   // ensure last byte in page A isn't NUL
    arch_flush_tlb_page(0x600000);
    current->addr_limit = 0x00007FFFFFFFFFFFULL;
    sl = strnlen_user((void *)0x600000, 64);
    current->addr_limit = saved_limit;
    SELFTEST_ASSERT(sl == 64);

    // unmapped -> -EFAULT (use the 1GB..2GB gap)
    current->addr_limit = 0x00007FFFFFFFFFFFULL;
    sl = strnlen_user((void *)0x40000000, 16);
    current->addr_limit = saved_limit;
    SELFTEST_ASSERT(sl == -EFAULT);
    serial_printk("[selftest] uaccess: strnlen_user OK\n");

    // ── Step 9: restore page tables + free phys pages ─────────
    // Leaf slots first (saved_a/b may be 0 if there was no original leaf),
    // then LIFO restore of the two ctxs (ctb created after cta -> ctb first).
    *slot_a = saved_a;
    *slot_b = saved_b;
    arch_flush_tlb_page(0x600000);
    arch_flush_tlb_page(0x601000);
    restore_pt(&ctb);    // LIFO: later-created first
    restore_pt(&cta);
    free_pages(pgA, 1); // 2 MB block (count arg required)
    free_pages(pgB, 1);

    // ── Step 10: free the synthetic pgd + chains + leaf pages ─
    // Each alloc_pgtbl_page_zeroed() + each chain leaf came from
    // alloc_pages(ZONE_NORMAL, 1, ...), i.e. a 2 MB block.  Free them
    // symmetrically with free_pages(pg, 1).
    free_pages(chain_rw_leaf_page,  1);
    free_pages(chain_2m_leaf_page,  1);
    free_pages(chain_uss0_leaf_page,1);
    free_pages(chain_rw0_leaf_page, 1);
    free_pages(chain_ro_leaf_page,  1);
    free_pages(chain_rw_pte_page,  1);
    free_pages(chain_rw_pmd_page,  1);
    free_pages(chain_rw_pud_page,  1);
    free_pages(chain_2m_pmd_page,  1);
    free_pages(chain_2m_pud_page,  1);
    free_pages(chain_uss0_pte_page,1);
    free_pages(chain_uss0_pmd_page,1);
    free_pages(chain_uss0_pud_page,1);
    free_pages(chain_rw0_pte_page, 1);
    free_pages(chain_rw0_pmd_page, 1);
    free_pages(chain_rw0_pud_page, 1);
    free_pages(chain_ro_pte_page,  1);
    free_pages(chain_ro_pmd_page,  1);
    free_pages(chain_ro_pud_page,  1);
    free_pages(g_pgd_page, 1);

    // ── Step 11: real guest dispatch longjmp + recovery-state proof ──
    // Private sub-case (not a registered id): its result folds into
    // this case's return value.  All of its cleanup is internal, so an
    // early return here leaks nothing.
    if (test_uaccess_dispatch_longjmp_restore() != 0 ||
        test_uaccess_cold_page_permissions() != 0)
        return -1;

    serial_printk("[selftest] uaccess: PASS\n");
    return 0;
}

#include <selftest/ktest.h>
#if defined(OS01_SELFTEST) && !defined(__aarch64__)
KTEST_CASE_EX(mm, uaccess, KTEST_PHASE_POST_DEVICES, KTEST_FLAG_X86_ONLY,
              selftest_uaccess);
#endif
