/* kernel/arch/aarch64/memory/user_mm.c — AArch64 mm-owned user root
 * lifecycle.  See <arch/aarch64/user_mm.h> for the public contract.
 *
 * Ownership and active-CPU publication refcounts live lock-free in the
 * PMM 4 KiB subpage-pool page_meta word (via vmm_gate.c CAS helpers),
 * and the per-mm ASID lives directly in mm->arch_asid — zero linked
 * lists and zero global registration spinlocks.
 */

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#include <arch/mmu.h>                     /* Phy_To_Virt, ARCH_PAGE_OFFSET */
#include <arch/aarch64/page_table.h>      /* AARCH64_TTBR_BASE_MASK */
#include <arch/aarch64/user_asid.h>
#include <arch/aarch64/vmm_backend.h>     /* AARCH64_PT_DESC_{VALID,TABLE} */
#include <arch/aarch64/vmm_gate.h>        /* O(1) root meta + runtime gate */
#include <arch/aarch64/user_mm.h>
#include <memory/mm.h>                    /* mm_alloc */
#include <memory/memory.h>                /* PAGE_4K_SIZE */
#include <memory/pmm.h>                   /* alloc/free 4k pages */
#include <memory/slab.h>                  /* kfree */
#include <sched/task.h>                   /* mm_t layout + init_mm */
#include <arch/aarch64/user_vm_policy.h>

/* Root PA ⇄ direct-map pointer conversion (spec: pgdir holds the PA,
 * the M3 primitives receive direct-map pointers). */
static inline uint64_t user_mm_ptr_to_pa(const uint64_t *root)
{
    return (uint64_t)(uintptr_t)root - ARCH_PAGE_OFFSET;
}

/* ── Backend-facing predicates ──────────────────────────────────── */

bool aarch64_user_mm_owns_root(const uint64_t *root)
{
    if (!root)
        return false;
    return aarch64_pt_root_is_owned(user_mm_ptr_to_pa(root));
}

bool aarch64_user_mm_root_busy(const uint64_t *root)
{
    if (!root)
        return false;
    uint64_t pa = user_mm_ptr_to_pa(root);
    if (!pa)
        return false;

    if (aarch64_pt_root_is_published(&pa))
        return true;
    /* Also busy when it is the LIVE TTBR0 root (installed without the
     * probe runner's publish bookkeeping, e.g. a future installer). */
    uint64_t ttbr0;
    __asm__ __volatile__("mrs %0, ttbr0_el1" : "=r"(ttbr0));
    return (ttbr0 & AARCH64_TTBR_BASE_MASK) == pa;
}

/* ── Tree walks ─────────────────────────────────────────────────── */

/* Read-only sweep of the whole tree: returns 0 only when no slot in
 * any L3 leaf is non-empty, and no L0..L2 slot holds anything but a
 * table descriptor (a block mapping or a PA-stashing invalid leaf is
 * a leaf for this purpose).  Mutates nothing. */
static int user_mm_scan_no_leaves(const uint64_t *table, unsigned level)
{
    const uint64_t k_table =
        AARCH64_PT_DESC_VALID | AARCH64_PT_DESC_TABLE;
    const unsigned n = (unsigned)(PAGE_4K_SIZE / sizeof(*table));

    for (unsigned i = 0; i < n; i++) {
        uint64_t desc = table[i];
        if (!desc)
            continue;
        if (level >= 3)
            return -EBUSY;              /* any L3 leaf (valid or stash) */
        if ((desc & k_table) != k_table)
            return -EBUSY;              /* block / unexpected descriptor */
        int rc = user_mm_scan_no_leaves(
            (const uint64_t *)Phy_To_Virt(desc & AARCH64_TTBR_BASE_MASK),
            level + 1);
        if (rc)
            return rc;
    }
    return 0;
}

/* Second pass — reclaim every intermediate table and the root itself.
 * All intermediate descriptors were allocated by M3 for 4 KiB mappings
 * (same shape as user_root.c's free_tables); leaves belong to the
 * caller and are gone by the time this runs.  Empty tables left by a
 * failed map are reclaimed by the same walk. */
static void user_mm_free_tables(uint64_t *table, unsigned level)
{
    if (level < 3) {
        const uint64_t k_table =
            AARCH64_PT_DESC_VALID | AARCH64_PT_DESC_TABLE;
        const unsigned n = (unsigned)(PAGE_4K_SIZE / sizeof(*table));
        for (unsigned i = 0; i < n; i++) {
            uint64_t desc = table[i];
            if ((desc & k_table) == k_table)
                user_mm_free_tables(
                    (uint64_t *)Phy_To_Virt(desc & AARCH64_TTBR_BASE_MASK),
                    level + 1);
        }
    }
    free_4k_page((uintptr_t)table - ARCH_PAGE_OFFSET);
}

/* ── Lifecycle ──────────────────────────────────────────────────── */

int aarch64_user_mm_create(mm_t **out)
{
    if (!out)
        return -EINVAL;
    *out = NULL;

    int rc = aarch64_user_mm_runtime_check();
    if (rc)
        return rc;

    mm_t *mm = mm_alloc();
    if (!mm)
        return -ENOMEM;

    uint64_t root_pa = alloc_4k_page();
    if (!root_pa) {
        kfree(mm);
        return -ENOMEM;
    }
    uint64_t *root = (uint64_t *)Phy_To_Virt(root_pa);
    __builtin_memset(root, 0, PAGE_4K_SIZE);

    if (!aarch64_pt_root_mark_owned(root_pa)) {
        free_4k_page(root_pa);
        kfree(mm);
        return -EIO;
    }

    mm->pgdir = (uint64_t *)(uintptr_t)root_pa;
    mm->arch_asid = aarch64_asid_alloc();
    *out = mm;
    return 0;
}

int aarch64_user_mm_destroy(mm_t *mm)
{
    if (!mm || mm == &init_mm || !mm->pgdir)
        return -EINVAL;

    /* Spec 运行期门控与检查顺序: destroy uses the runtime gate like
     * create — before inspecting metadata or freeing anything, so an
     * unready/unfriendly topology never gets past this point. */
    int rc = aarch64_user_mm_runtime_check();
    if (rc)
        return rc;

    uint64_t root_pa = (uint64_t)(uintptr_t)mm->pgdir;

    /* TOCTOU-free CAS-first teardown claim: atomically transitions
     * (A64_ROOT_OWNED | 0) -> 0 so concurrent destroyers or backend
     * operations cannot observe the root as owned once teardown starts.
     * Returns -EINVAL if unowned, -EBUSY if active refs > 0. */
    rc = aarch64_pt_root_try_begin_destroy(root_pa);
    if (rc)
        return rc;

    /* Also reject if installed directly in the local live TTBR0_EL1. */
    uint64_t ttbr0;
    __asm__ __volatile__("mrs %0, ttbr0_el1" : "=r"(ttbr0));
    if ((ttbr0 & AARCH64_TTBR_BASE_MASK) == root_pa) {
        aarch64_pt_root_abort_destroy(root_pa);
        return -EBUSY;
    }

    uint64_t *root = (uint64_t *)Phy_To_Virt(root_pa);

    /* Read-only scan first: any leaf → restore ownership and return
     * -EBUSY with the tree and mm untouched. */
    if (user_mm_scan_no_leaves(root, 0)) {
        aarch64_pt_root_abort_destroy(root_pa);
        return -EBUSY;
    }

    /* A leaf-free root may still carry anonymous-VM metadata (a VMA
     * or a resident record).  The image destroy path releases that
     * before calling here; refusing keeps the ownership split honest. */
    if (user_vm_has_metadata(mm)) {
        aarch64_pt_root_abort_destroy(root_pa);
        return -EBUSY;
    }

    /* Scan passed: invalidate translations first, clear mm metadata,
     * reclaim page tables + mm, and return the ASID tag last. */
    uint8_t asid = (uint8_t)mm->arch_asid;
    aarch64_asid_tlbi(asid);
    mm->arch_asid = 0;
    mm->pgdir = NULL;

    user_mm_free_tables(root, 0);

    kfree(mm);
    aarch64_asid_release_quiesced(asid);
    return 0;
}

uint64_t aarch64_user_ttbr0_value(const struct mm_struct *mm)
{
    if (!mm || !mm->pgdir)
        return 0;

    uint64_t root_pa = (uint64_t)(uintptr_t)mm->pgdir;
    if (!aarch64_pt_root_is_owned(root_pa))
        return 0;

    return (root_pa & AARCH64_TTBR_BASE_MASK) |
           ((uint64_t)(uint8_t)mm->arch_asid << 48);
}

int aarch64_user_mm_quiesce(struct mm_struct *mm)
{
    if (!mm || mm == &init_mm || !mm->pgdir)
        return -EINVAL;

    int rc = aarch64_user_mm_runtime_check();
    if (rc)
        return rc;

    uint64_t root_pa = (uint64_t)(uintptr_t)mm->pgdir;
    if (!aarch64_pt_root_is_owned(root_pa))
        return -EINVAL;

    return aarch64_mm_quiesce_root(root_pa, (uint8_t)mm->arch_asid);
}
