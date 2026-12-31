#include <memory/memory.h>
#include <kasan/kasan.h>
#include <memory/vmm.h>        // tlb_shootdown (shared broadcast)
#include <memory/vma.h>        // vma_t, VMA_IO
#include <memory/user_resident.h>
#include <arch/x86_64/mm_rss.h>
#include <arch/x86_64/vmm.h>   // raw x86 page-table API + kernel_map
#include <arch/x86_64/pte.h>   // PAGE_* x86 hardware PTE bits (Task 14 split)
#include <percpu/percpu.h>
#include <memory/pmm.h>
#include <memory/slab.h>
#include <core/debug.h>
#include <core/panic.h>
#include <core/printk.h>
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <driver/serial.h>
#ifdef OS01_SELFTEST
#include <selftest/fork.h>
#endif

// kernel map
ptbl_t kernel_map;

/* Allocate a fresh PGD/PUD/PMD table page. Returns 0 on success with
 * *out_pa set to the physical address; returns -ENOMEM if calloc
 * cannot satisfy the request. The intermediate table walker for the
 * boot-time direct mapper (boot_direct_map.c) goes through this
 * helper so an OOM anywhere in the PGD/PUD/PMD chain propagates
 * cleanly back to the boot facade as -ENOMEM instead of constructing
 * a NULL descriptor (PA=0).
 *
 * Runtime callers (vmm_pt_walk, x86_vmm_map_2m) keep their inline
 * calloc pattern — this helper is only invoked from the boot path. */
static int vmm_boot_alloc_table(uint64_t *out_pa)
{
    void *va = calloc(1, PAGE_4K_SIZE);
    if (va == NULL) return -ENOMEM;
    *out_pa = Virt_To_Phy((uint64_t)va);
    return 0;
}

// get next Level of map
static ptbl_t get_next_level(uint64_t *current_level, size_t entry, uint64_t flags)
{
    if (!(current_level[entry] & 1))
    {
        current_level[entry] = Virt_To_Phy((uint64_t)calloc(1, PAGE_4K_SIZE));
        current_level[entry] |= flags;
    }
    return (uint64_t *)Phy_To_Virt((uint64_t)x86_pte_4k_pa(current_level[entry]));
}

/* Get next Level of map — boot-initializer variant. Walks the same
 * PGD/PUD/PMD hierarchy as get_next_level above, but uses
 * vmm_boot_alloc_table for the intermediate-table allocation so an
 * OOM propagates cleanly instead of constructing a NULL descriptor.
 * Returns 0 on success, -ENOMEM on allocation failure. *out_pa is
 * set to the PA of the next-level table on every successful return.
 * Only the boot mapper (kernel/arch/x86_64/memory/boot_direct_map.c)
 * and vmm_init use this — runtime callers keep the legacy
 * get_next_level pattern. */
int vmm_get_next_level_checked(uint64_t *current_level, size_t entry,
                               uint64_t flags, uint64_t *out_pa)
{
    if (!(current_level[entry] & 1)) {
        uint64_t pa;
        int rc = vmm_boot_alloc_table(&pa);
        if (rc != 0) return rc;
        current_level[entry] = pa | flags;
    }
    if (out_pa) *out_pa = x86_pte_4k_pa(current_level[entry]);
    return 0;
}

// Map one 2 MiB PMD leaf at `va`, preparing KASan shadow and intermediate
// page tables before publishing the leaf.  Returns 0 on success, -EINVAL
// if shadow validation rejects the range, or -ENOMEM on allocation failure
// (leaving any existing leaf untouched).
int x86_vmm_try_map_2m(uint64_t *pgdir, uintptr_t physical_address,
                       uintptr_t virtual_address, uint64_t flags)
{
    size_t pgd_idx = (size_t)(virtual_address >> PAGE_PGD_SHIFT) & 0x1ff;
    size_t pud_idx = (size_t)(virtual_address >> PAGE_1G_SHIFT)  & 0x1ff;
    size_t pmd_idx = (size_t)(virtual_address >> PAGE_2M_SHIFT)  & 0x1ff;

    // KERNEL_KASAN: prepare shadow BEFORE publishing the PMD leaf so
    // instrumented code never observes a mapped VA without shadow.
    if (pgdir == kernel_map) {
        int rc = kasan_shadow_prepare(virtual_address, PAGE_2M_SIZE);
        if (rc != 0)
            return rc;
    }

    // Use user-accessible intermediate levels when mapping a user page
    uint64_t pgd_flags = (flags & PAGE_USER) ? PAGE_USER_PGD : PAGE_KERNEL_PGD;
    uint64_t pud_flags = (flags & PAGE_USER) ? PAGE_USER_PUD : PAGE_KERNEL_PUD;
    uint64_t pud_pa = 0;
    uint64_t pmd_pa = 0;
    int rc = vmm_get_next_level_checked(pgdir, pgd_idx, pgd_flags, &pud_pa);
    if (rc != 0)
        return rc;
    uint64_t *pud = (uint64_t *)Phy_To_Virt(pud_pa);
    rc = vmm_get_next_level_checked(pud, pud_idx, pud_flags, &pmd_pa);
    if (rc != 0)
        return rc;
    uint64_t *pmd = (uint64_t *)Phy_To_Virt(pmd_pa);
    pmd[pmd_idx] = x86_pte_2m_make(physical_address, flags);

    // If modifying the shared kernel page table after APs are online,
    // broadcast TLB invalidation so other cores drop stale PMD/TLB entries.
    if (pgdir == kernel_map && num_cpus > 1)
        tlb_shootdown();
    return 0;
}

void x86_vmm_map_2m(uint64_t *pgdir, uintptr_t physical_address, uintptr_t virtual_address, uint64_t flags)
{
    int rc = x86_vmm_try_map_2m(pgdir, physical_address, virtual_address, flags);
    if (rc != 0)
        kpanic("x86_vmm_map_2m failed (va=%#lx, rc=%d)\n",
               (unsigned long)virtual_address, rc);
}

int vmm_init()
{
    kernel_map = (uint64_t *)Phy_To_Virt(0x101000);
    uint64_t i, j;
    #ifdef DEBUG
    unsigned long * tmp = NULL;
    tmp = (unsigned long *)(((unsigned long)Phy_To_Virt((unsigned long)arch_get_page_table() & (~ 0xfffUL))) + 8 * 256);

	debug_mm("1:%#018lx,%#018lx\t\t\n",(unsigned long)tmp,*tmp);
	tmp = Phy_To_Virt(*tmp & (~0xfffUL));

	debug_mm("2:%#018lx,%#018lx\t\t\n",(unsigned long)tmp,*tmp);
	tmp = Phy_To_Virt(*tmp & (~0xfffUL));
	debug_mm("3:%#018lx,%#018lx\t\t\n",(unsigned long)tmp,*tmp);
    #endif

    for (i = 0; i < PMMngr.zones_size; i++)
    {
        struct Zone * z = PMMngr.zones_struct + i;
        struct Page * p = z->pages_group;

        if (ZONE_UNMAPPED_INDEX && i == ZONE_UNMAPPED_INDEX)
            break;

        for (j = 0; j < z->pages_length; j++, p++)
        {
            uint64_t pa;
            /* Boot-initializer path: every intermediate-table
             * allocation is checked; -ENOMEM propagates instead of
             * constructing a NULL descriptor (PA=0). */
            int rc = vmm_get_next_level_checked(kernel_map,
                (size_t) ((uintptr_t)Phy_To_Virt(p->phy_address) >> PAGE_PGD_SHIFT) & 0x1ff,
                PAGE_KERNEL_PGD, &pa);
            if (rc != 0) return rc;
            uint64_t *pud = (uint64_t *)Phy_To_Virt(pa);
            rc = vmm_get_next_level_checked(pud,
                (size_t) ((uintptr_t)Phy_To_Virt(p->phy_address) >> PAGE_1G_SHIFT) & 0x1ff,
                PAGE_KERNEL_PUD, &pa);
            if (rc != 0) return rc;
            uint64_t *pmd = (uint64_t *)Phy_To_Virt(pa);
            pmd[((size_t)((uintptr_t)Phy_To_Virt(p->phy_address) >> PAGE_2M_SHIFT)) & 0x1ff] =
                x86_pte_2m_make(p->phy_address, PAGE_KERNEL_PMD);
            #ifdef DEBUG
            if(j % 50 == 0)
            {
                uint64_t *pgd, *pud_dbg, *pmd_dbg;
                size_t pgd_idx, pud_idx, pmd_idx;

                pgd_idx = (size_t) ((uintptr_t)Phy_To_Virt(p->phy_address) >> PAGE_PGD_SHIFT) & 0x1ff;
                pud_idx = (size_t) ((uintptr_t)Phy_To_Virt(p->phy_address) >> PAGE_1G_SHIFT)  & 0x1ff;
                pmd_idx = (size_t) ((uintptr_t)Phy_To_Virt(p->phy_address) >> PAGE_2M_SHIFT)  & 0x1ff;

                pgd = kernel_map;
                pud_dbg = get_next_level(pgd, pgd_idx, PAGE_KERNEL_PGD);
                pmd_dbg = get_next_level(pud_dbg, pud_idx, PAGE_KERNEL_PUD);

                // pmd[pmd_idx] = 0;
                debug_mm("-----\t\n");
                debug_mm("pud:%#018lx,%#018lx\t\n",(unsigned long)pud_dbg,pud_dbg[pud_idx]);
                debug_mm("pmd:%#018lx,%#018lx\t\n",(unsigned long)pmd_dbg,pmd_dbg[pmd_idx]);
            }
            #endif
        }
    }

    tlb_shootdown();
    return 0;
}

ptbl_t vmm_alloc_map() {
    return calloc(1, PAGE_4K_SIZE);
}

#ifdef OS01_SELFTEST
static uint64_t *g_watch_free_root;
static pid_t g_watch_parent_pid;

void x86_fork_test_watch_free_root(uint64_t *pgdir, pid_t parent_pid)
{
    __atomic_store_n(&g_watch_parent_pid, parent_pid, __ATOMIC_RELEASE);
    __atomic_store_n(&g_watch_free_root, pgdir, __ATOMIC_RELEASE);
}

void x86_fork_test_note_reclaim(uint64_t *root,
                                  const struct user_resident_leaf *leaf)
{
    if (!root || !leaf || leaf->state == USER_RESIDENT_ABSENT)
        return;
    uint64_t *watch_root = __atomic_load_n(&g_watch_free_root, __ATOMIC_ACQUIRE);
    pid_t watch_pid = __atomic_load_n(&g_watch_parent_pid, __ATOMIC_ACQUIRE);
    if (watch_root == NULL || root != watch_root || watch_pid <= 0)
        return;
    if (leaf->owner != USER_RESIDENT_EXCLUSIVE)
        return;
    if (leaf->span == USER_RESIDENT_SPAN_2M) {
        sched_fork_test_resource_delta(watch_pid, SCHED_FORK_RES_X86_PRIVATE_2M, -1);
    } else if (leaf->span == USER_RESIDENT_SPAN_4K) {
        sched_fork_test_resource_delta(watch_pid, SCHED_FORK_RES_X86_PRIVATE_4K, -1);
    }
}
#else
void x86_fork_test_note_reclaim(uint64_t *root,
                                  const struct user_resident_leaf *leaf)
{
    (void)root;
    (void)leaf;
}
#endif

static void vmm_free_user_map_impl(mm_t *mm, ptbl_t pgdir)
{
    if (!pgdir)
        return;

#ifdef OS01_SELFTEST
    uint64_t *watch_root = __atomic_load_n(&g_watch_free_root, __ATOMIC_ACQUIRE);
    pid_t watch_pid = __atomic_load_n(&g_watch_parent_pid, __ATOMIC_ACQUIRE);
    bool watched = (watch_root != NULL && pgdir == watch_root && watch_pid > 0);
#endif

    // Walk PGD entries 0-255 (user half). Entries 256-511 are
    // shared kernel entries and must not be freed.
    for (int l0 = 0; l0 < 256; l0++) {
        uint64_t pgde = pgdir[l0];
        if (!(pgde & PAGE_VALID))
            continue;

        uint64_t *pud = (uint64_t *)Phy_To_Virt(x86_pte_4k_pa(pgde));

        // Walk PUD entries (pointers to PMD pages)
        for (int l1 = 0; l1 < 512; l1++) {
            uint64_t pude = pud[l1];
            if (!(pude & PAGE_VALID))
                continue;

            uint64_t *pmd = (uint64_t *)Phy_To_Virt(x86_pte_4k_pa(pude));

            // Walk PMD entries (2 MiB pages via PAGE_HUGE)
            for (int l2 = 0; l2 < 512; l2++) {
                uint64_t pmde = pmd[l2];
                if (!(pmde & PAGE_VALID))
                    continue;

                if (pmde & PAGE_HUGE) {
                    uint64_t va = ((uint64_t)l0 << PAGE_PGD_SHIFT) |
                                  ((uint64_t)l1 << PAGE_1G_SHIFT)  |
                                  ((uint64_t)l2 << PAGE_2M_SHIFT);
                    struct user_resident_leaf leaf = {0};
                    if (x86_mm_resident_take(mm, pgdir, va, NULL, &leaf, NULL) < 0)
                        x86_user_resident_invariant("vmm_free_user_map: bad 2M leaf");
                    x86_fork_test_note_reclaim(pgdir, &leaf);
                    x86_user_resident_finish(&leaf);
                } else {
                    uint64_t *pt = (uint64_t *)Phy_To_Virt(x86_pte_4k_pa(pmde));
                    for (int l3 = 0; l3 < 512; l3++) {
                        uint64_t pte = pt[l3];
                        if (!(pte & (PAGE_VALID | PAGE_PROTNONE)))
                            continue;
                        uint64_t va = ((uint64_t)l0 << PAGE_PGD_SHIFT) |
                                      ((uint64_t)l1 << PAGE_1G_SHIFT)  |
                                      ((uint64_t)l2 << PAGE_2M_SHIFT)  |
                                      ((uint64_t)l3 << PAGE_4K_SHIFT);
                        struct user_resident_leaf leaf = {0};
                        if (x86_mm_resident_take(mm, pgdir, va, NULL, &leaf, NULL) < 0)
                            x86_user_resident_invariant("vmm_free_user_map: bad 4K leaf");
                        x86_fork_test_note_reclaim(pgdir, &leaf);
                        x86_user_resident_finish(&leaf);
                    }
                    kfree(pt);
#ifdef OS01_SELFTEST
                    if (watched)
                        sched_fork_test_resource_delta(watch_pid,
                                                       SCHED_FORK_RES_X86_CHILD_PT, -1);
#endif
                }
            }

            kfree(pmd);
#ifdef OS01_SELFTEST
            if (watched)
                sched_fork_test_resource_delta(watch_pid,
                                               SCHED_FORK_RES_X86_CHILD_PT, -1);
#endif
        }

        kfree(pud);
#ifdef OS01_SELFTEST
        if (watched)
            sched_fork_test_resource_delta(watch_pid,
                                           SCHED_FORK_RES_X86_CHILD_PT, -1);
#endif
    }

    kfree(pgdir);
#ifdef OS01_SELFTEST
    if (watched)
        sched_fork_test_resource_delta(watch_pid,
                                       SCHED_FORK_RES_X86_CHILD_PT, -1);
#endif
}

void vmm_free_user_map(ptbl_t pgdir)
{
    vmm_free_user_map_impl(NULL, pgdir);
}

void x86_mm_free_user_map(mm_t *mm)
{
    if (!mm)
        return;
    if (mm->pgdir) {
        ptbl_t pgdir = (ptbl_t)Phy_To_Virt((uint64_t)mm->pgdir);
        vmm_free_user_map_impl(mm, pgdir);
    }
    if (mm_rss_bytes(mm) != 0)
        x86_user_resident_invariant("x86_mm_free_user_map: non-zero rss");
}

// Walk PGD->PUD->PMD->PTE, return pointer to PTE[level3] entry.
// If allocate=true, allocates missing intermediate tables via calloc.
// flags carries PAGE_USER for user-accessible intermediate levels.
// Returns NULL if allocate fails (OOM) or a required table is missing
// with allocate=false.
uint64_t *vmm_pt_walk(uint64_t *pgdir, uint64_t virt,
                      uint64_t flags, int allocate)
{
    size_t l0 = (size_t)(virt >> PAGE_PGD_SHIFT) & 0x1ff;
    size_t l1 = (size_t)(virt >> PAGE_1G_SHIFT)  & 0x1ff;
    size_t l2 = (size_t)(virt >> PAGE_2M_SHIFT)  & 0x1ff;
    size_t l3 = (size_t)(virt >> PAGE_4K_SHIFT)  & 0x1ff;

    // User-half only: entries 0-255.  l0 >= 256 are kernel entries
    // shared via memcpy(&child_pgd[256], ...) -- must never be touched.
    if (l0 >= 256) return NULL;

    uint64_t *pgd = pgdir;
    uint64_t pgd_flags = (flags & PAGE_USER) ? PAGE_USER_PGD : PAGE_KERNEL_PGD;
    uint64_t pud_flags = (flags & PAGE_USER) ? PAGE_USER_PUD : PAGE_KERNEL_PUD;

    // PGD -> PUD
    if (!(pgd[l0] & PAGE_VALID)) {
        if (!allocate) return NULL;
        void *t = calloc(1, PAGE_4K_SIZE);
        if (!t) return NULL;  // OOM check before Virt_To_Phy(0)
        pgd[l0] = Virt_To_Phy((uint64_t)t) | pgd_flags;
    }
    uint64_t *pud = (uint64_t *)Phy_To_Virt(x86_pte_4k_pa(pgd[l0]));

    // PUD -> PMD
    if (!(pud[l1] & PAGE_VALID)) {
        if (!allocate) return NULL;
        void *t = calloc(1, PAGE_4K_SIZE);
        if (!t) return NULL;
        pud[l1] = Virt_To_Phy((uint64_t)t) | pud_flags;
    }
    uint64_t *pmd = (uint64_t *)Phy_To_Virt(x86_pte_4k_pa(pud[l1]));

    // PMD -> PTE table (4 KiB leaf).
    // Guard: if PMD[l2] is a 2 MiB huge page (PAGE_HUGE), return NULL.
    // 4 KiB operations must not walk into a 2 MiB PMD as if it were a PTE table.
    if (pmd[l2] & PAGE_HUGE)
        return NULL;

    if (!(pmd[l2] & PAGE_VALID)) {
        if (!allocate) return NULL;
        void *t = calloc(1, PAGE_4K_SIZE);
        if (!t) return NULL;
        pmd[l2] = Virt_To_Phy((uint64_t)t) | pud_flags;
    }
    uint64_t *pte_table = (uint64_t *)Phy_To_Virt(x86_pte_4k_pa(pmd[l2]));

    return &pte_table[l3];
}

/* x86 4 KiB PTE backend helpers (aarch64 M3.2 Task 15) — see
 * arch/x86_64/pte.h for the public contract.  These own the
 * PAGE_* hardware bit layout and the free/COW ownership semantics.
 */

// x86 4 KiB map — allocates intermediate tables via vmm_pt_walk;
// returns -ENOMEM if any table allocation fails.
int x86_vmm_map_4k(uint64_t *pgdir, uint64_t phys,
                   uint64_t virt, uint64_t flags)
{
    // KERNEL_KASAN: prepare shadow BEFORE publishing the 4K leaf PTE.
    if (pgdir == kernel_map) {
        int rc = kasan_shadow_prepare(virt, PAGE_4K_SIZE);
        if (rc != 0)
            return rc;
    }

    uint64_t *pte = vmm_pt_walk(pgdir, virt, flags, 1);
    if (!pte)
        return -ENOMEM;

    *pte = x86_pte_4k_make(phys, flags);
    return 0;
}

// x86 4 KiB query — read back phys + flags without modifying the PTE.
// Returns 0 on success; -ENOENT if the slot is not present
// (PAGE_VALID | PAGE_PROTNONE both clear). phys_out/flags_out may be
// NULL if the caller only needs the presence check.
int x86_vmm_query_4k_page(uint64_t *pgdir, uint64_t virt,
                          uint64_t *phys_out, uint64_t *flags_out)
{
    uint64_t *pte = vmm_pt_walk(pgdir, virt, 0, 0);
    if (!pte)
        return -ENOENT;

    if (!(*pte & (PAGE_VALID | PAGE_PROTNONE)))
        return -ENOENT;

    if (phys_out)
        *phys_out = x86_pte_4k_pa(*pte);
    if (flags_out)
        *flags_out = x86_pte_4k_flags(*pte);
    return 0;
}

// ── Allocation-free leaf withdraw / release (munmap transaction) ──
//
// take: save the full descriptor (PRESENT or PROTNONE), clear the
// slot, and touch nothing else.  The caller owns the returned
// descriptor and must synchronize the TLB before release.
uint64_t x86_vmm_take_4k(uint64_t *root, uint64_t va)
{
    uint64_t *pte = vmm_pt_walk(root, va, 0, 0);
    if (!pte)
        return 0;
    uint64_t old = *pte;
    *pte = 0;
    if (!(old & (PAGE_VALID | PAGE_PROTNONE)))
        return 0;               // empty slot: nothing was installed
    return old;
}

// ── Checked user-stack slot probe (User VM 3 Task 2) ──────────────
//
// Every level is validated before the next table is dereferenced, so a
// corrupted or supervisor-only ancestor can never be walked into.  See
// <arch/x86_64/vmm.h> for the full contract.

// A table pointer must be present, carry no leaf/stash form, and name a
// legal physical page (non-zero, 4 KiB aligned, representable through
// the direct map).
static bool x86_vmm_table_ptr_ok(uint64_t entry)
{
    if (!(entry & PAGE_VALID))
        return false;
    if (entry & (PAGE_HUGE | PAGE_PROTNONE))
        return false;
    uint64_t pa = x86_pte_4k_pa(entry);
    if (pa == 0)
        return false;
    if ((pa & (PAGE_4K_SIZE - 1)) != 0)
        return false;
    if (pa > UINT64_MAX - (uint64_t)ARCH_PAGE_OFFSET)
        return false;
    return true;
}

// A user-writable ancestor: any level without USER or WRITE makes the
// whole subtree supervisor-only or read-only.
static bool x86_vmm_ancestor_user_rw(uint64_t entry)
{
    return (entry & (PAGE_USER | PAGE_WRITE)) == (PAGE_USER | PAGE_WRITE);
}

// A legal huge leaf: user-writable, no software stash/COW markers, and a
// base aligned to its own granularity.
static bool x86_vmm_huge_leaf_ok(uint64_t entry, uint64_t pa, uint64_t span)
{
    if (!x86_vmm_ancestor_user_rw(entry))
        return false;
    if (entry & (PAGE_COW | PAGE_PROTNONE))
        return false;
    return (pa & (span - 1)) == 0;
}

int x86_vmm_user_stack_slot(uint64_t *root, uint64_t va, uint64_t *leaf_word)
{
    if (leaf_word)
        *leaf_word = 0;
    if (!root)
        return -EINVAL;
    if ((va & (PAGE_4K_SIZE - 1)) != 0)
        return -EINVAL;

    size_t l0 = (size_t)(va >> PAGE_PGD_SHIFT) & 0x1ff;
    size_t l1 = (size_t)(va >> PAGE_1G_SHIFT)  & 0x1ff;
    size_t l2 = (size_t)(va >> PAGE_2M_SHIFT)  & 0x1ff;
    size_t l3 = (size_t)(va >> PAGE_4K_SHIFT)  & 0x1ff;

    if (l0 >= 256)
        return -EINVAL;                 // kernel half is never edited

    uint64_t pgde = root[l0];
    if (!(pgde & PAGE_VALID)) {
        if (pgde & (PAGE_HUGE | PAGE_PROTNONE))
            return -EINVAL;             // reserved form
        return 0;                       // no table yet: empty slot
    }
    if (pgde & PAGE_HUGE)
        return -EINVAL;                 // a PGD has no leaf form
    if (!x86_vmm_ancestor_user_rw(pgde) || !x86_vmm_table_ptr_ok(pgde))
        return -EINVAL;

    uint64_t *pud = (uint64_t *)Phy_To_Virt(x86_pte_4k_pa(pgde));
    uint64_t pude = pud[l1];
    if (!(pude & PAGE_VALID)) {
        if (pude & (PAGE_HUGE | PAGE_PROTNONE))
            return -EINVAL;
        return 0;
    }
    if (pude & PAGE_HUGE) {
        if (!x86_vmm_huge_leaf_ok(pude, x86_pte_1g_pa(pude),
                                  (uint64_t)1 << PAGE_1G_SHIFT))
            return -EINVAL;
        return -EEXIST;                 // legal 1 GiB leaf covers va
    }
    if (!x86_vmm_ancestor_user_rw(pude) || !x86_vmm_table_ptr_ok(pude))
        return -EINVAL;

    uint64_t *pmd = (uint64_t *)Phy_To_Virt(x86_pte_4k_pa(pude));
    uint64_t pmde = pmd[l2];
    if (!(pmde & PAGE_VALID)) {
        if (pmde & (PAGE_HUGE | PAGE_PROTNONE))
            return -EINVAL;
        return 0;
    }
    if (pmde & PAGE_HUGE) {
        if (!x86_vmm_huge_leaf_ok(pmde, x86_pte_2m_pa(pmde), PAGE_2M_SIZE))
            return -EINVAL;
        return -EEXIST;                 // legal 2 MiB leaf covers va
    }
    if (!x86_vmm_ancestor_user_rw(pmde) || !x86_vmm_table_ptr_ok(pmde))
        return -EINVAL;

    uint64_t *pt = (uint64_t *)Phy_To_Virt(x86_pte_4k_pa(pmde));
    if (leaf_word)
        *leaf_word = pt[l3];
    return 0;
}

// ── Resident leaf query / take / finish ────────────────────────
static void x86_user_resident_free_2m(uint64_t pa)
{
    struct Page *page = Phy_to_2M_Page(pa);
    page_clean(page);
    free_pages(page, 1);
}

#ifdef OS01_HOST_TEST
__attribute__((weak))
#endif
_Noreturn void x86_user_resident_invariant(const char *reason)
{
#ifdef OS01_HOST_TEST
    (void)reason;
    __builtin_trap();
#else
    log_err("x86_user_resident_invariant: %s\n", reason ? reason : "unknown");
    for (;;)
        __asm__ __volatile__("cli; hlt");
#endif
}

static int x86_user_resident_inspect(uint64_t *root, uint64_t va,
                                     const struct vm_area_struct *vma,
                                     struct user_resident_leaf *out,
                                     uint64_t **slot_out)
{
    if (slot_out)
        *slot_out = NULL;
    if (!root || !out)
        return -EINVAL;

    *out = (struct user_resident_leaf){0};

    size_t l0 = (size_t)(va >> PAGE_PGD_SHIFT) & 0x1ff;
    size_t l1 = (size_t)(va >> PAGE_1G_SHIFT)  & 0x1ff;
    size_t l2 = (size_t)(va >> PAGE_2M_SHIFT)  & 0x1ff;
    size_t l3 = (size_t)(va >> PAGE_4K_SHIFT)  & 0x1ff;

    if (l0 >= 256)
        return -EINVAL;

    uint64_t pgde = root[l0];
    if (!(pgde & PAGE_VALID))
        return 0;

    uint64_t *pud = (uint64_t *)Phy_To_Virt(x86_pte_4k_pa(pgde));
    uint64_t pude = pud[l1];
    if (!(pude & PAGE_VALID))
        return 0;
    if (pude & PAGE_HUGE)
        return -EINVAL;

    uint64_t *pmd = (uint64_t *)Phy_To_Virt(x86_pte_4k_pa(pude));
    uint64_t pmde = pmd[l2];

    if ((pmde & PAGE_VALID) && (pmde & PAGE_HUGE)) {
        if (!(pmde & PAGE_USER) || (pmde & (PAGE_COW | PAGE_PROTNONE)))
            return -EINVAL;
        uint64_t base_va = va & PAGE_2M_MASK;
        enum user_resident_owner owner = USER_RESIDENT_EXCLUSIVE;
        if (vma) {
            if (vma->vm_start > base_va || vma->vm_end < base_va + PAGE_2M_SIZE)
                return -EINVAL;
            if (vma->vm_shared_backing != NULL)
                return -EINVAL;
            if (vma->vm_flags & VMA_IO)
                owner = USER_RESIDENT_DEVICE;
        }
        struct user_resident_leaf cand = {
            .va    = base_va,
            .pa    = x86_pte_2m_pa(pmde),
            .span  = USER_RESIDENT_SPAN_2M,
            .state = USER_RESIDENT_PRESENT,
            .owner = owner,
        };
        int rc = user_resident_validate(&cand);
        if (rc < 0)
            return rc;
        *out = cand;
        if (slot_out)
            *slot_out = &pmd[l2];
        return 0;
    }

    if (!(pmde & PAGE_VALID)) {
        if (pmde & (PAGE_HUGE | PAGE_PROTNONE))
            return -EINVAL;
        return 0;
    }

    uint64_t *pt = (uint64_t *)Phy_To_Virt(x86_pte_4k_pa(pmde));
    uint64_t pte = pt[l3];
    if (!(pte & (PAGE_VALID | PAGE_PROTNONE)))
        return 0;
    if ((pte & PAGE_VALID) && (pte & PAGE_PROTNONE))
        return -EINVAL;

    uint64_t base_va = va & PAGE_4K_MASK;
    bool is_cow = (pte & PAGE_COW) != 0;
    enum user_resident_owner owner;
    if (vma) {
        if (vma->vm_start > base_va || vma->vm_end <= base_va)
            return -EINVAL;
        bool is_io = (vma->vm_flags & VMA_IO) != 0;
        bool is_backing = (vma->vm_shared_backing != NULL);
        if ((is_io && is_backing) || ((is_io || is_backing) && is_cow))
            return -EINVAL;
        if (is_io)
            owner = USER_RESIDENT_DEVICE;
        else if (is_backing)
            owner = USER_RESIDENT_BACKING;
        else if (is_cow)
            owner = USER_RESIDENT_COW;
        else
            owner = USER_RESIDENT_EXCLUSIVE;
    } else {
        owner = is_cow ? USER_RESIDENT_COW : USER_RESIDENT_EXCLUSIVE;
    }

    struct user_resident_leaf cand = {
        .va    = base_va,
        .pa    = x86_pte_4k_pa(pte),
        .span  = USER_RESIDENT_SPAN_4K,
        .state = (pte & PAGE_VALID) ? USER_RESIDENT_PRESENT : USER_RESIDENT_STASHED,
        .owner = owner,
    };
    int rc = user_resident_validate(&cand);
    if (rc < 0)
        return rc;
    *out = cand;
    if (slot_out)
        *slot_out = &pt[l3];
    return 0;
}

int x86_user_resident_query(uint64_t *root, uint64_t va,
                            const struct vm_area_struct *vma,
                            struct user_resident_leaf *out)
{
    return x86_user_resident_inspect(root, va, vma, out, NULL);
}

int x86_user_resident_take(uint64_t *root, uint64_t va,
                           const struct vm_area_struct *vma,
                           struct user_resident_leaf *out, uint64_t *old_word)
{
    uint64_t *slot = NULL;
    int rc = x86_user_resident_inspect(root, va, vma, out, &slot);
    if (rc < 0)
        return rc;
    if (out->state == USER_RESIDENT_ABSENT) {
        if (old_word)
            *old_word = 0;
        return 0;
    }
    uint64_t old = *slot;
    *slot = 0;
    if (old_word)
        *old_word = old;
    return 0;
}

void x86_user_resident_finish(struct user_resident_leaf *leaf)
{
    if (!leaf || leaf->state == USER_RESIDENT_ABSENT)
        return;
    int rc = user_resident_release(leaf, x86_user_resident_free_2m);
    if (rc < 0)
        x86_user_resident_invariant("x86_user_resident_finish: release failed");
}

// PMD slot for va (2 MiB-aligned callers).  NULL when any level is
// missing, the top level is kernel-only, or the PUD is a 1 GiB leaf.
static uint64_t *x86_vmm_pmd_slot(uint64_t *root, uint64_t va)
{
    size_t l0 = (size_t)(va >> PAGE_PGD_SHIFT) & 0x1ff;
    size_t l1 = (size_t)(va >> PAGE_1G_SHIFT)  & 0x1ff;
    size_t l2 = (size_t)(va >> PAGE_2M_SHIFT)  & 0x1ff;

    if (l0 >= 256) return NULL;
    if (!(root[l0] & PAGE_VALID)) return NULL;
    uint64_t *pud = (uint64_t *)Phy_To_Virt(x86_pte_4k_pa(root[l0]));
    if (!(pud[l1] & PAGE_VALID) || (pud[l1] & PAGE_HUGE)) return NULL;
    uint64_t *pmd = (uint64_t *)Phy_To_Virt(x86_pte_4k_pa(pud[l1]));
    return &pmd[l2];
}

bool x86_vmm_has_2m(uint64_t *root, uint64_t va)
{
    uint64_t *pmd = x86_vmm_pmd_slot(root, va & PAGE_2M_MASK);
    if (!pmd) return false;
    return (*pmd & (PAGE_VALID | PAGE_HUGE | PAGE_USER)) ==
           (PAGE_VALID | PAGE_HUGE | PAGE_USER);
}

// Clear a fully-covered user 2 MiB leaf.  The physical block stays
// with its owner (stack/device borrow); the caller never releases it.
uint64_t x86_vmm_take_2m(uint64_t *root, uint64_t va)
{
    if (va & (PAGE_2M_SIZE - 1)) return 0;
    uint64_t *pmd = x86_vmm_pmd_slot(root, va);
    if (!pmd) return 0;
    uint64_t old = *pmd;
    if ((old & (PAGE_VALID | PAGE_HUGE | PAGE_USER)) !=
        (PAGE_VALID | PAGE_HUGE | PAGE_USER)) return 0;
    *pmd = 0;
    return old;
}

// ── Intermediate-table preparation for a range ─────────────────
// Device MAP_FIXED prepares every missing table before it touches a
// leaf, so the commit itself has no fallible allocation left.

typedef struct pt_undo {
    uint64_t       *slot;   // parent entry that was published
    uint64_t        old;    // its pre-publish value
    void           *table;  // the newly allocated table
    struct pt_undo *next;
} pt_undo_t;

// Local CR3 reload used by the rollback.  Weak so host harnesses can
// observe the clear -> sync -> free order without privileged asm.
__attribute__((weak)) void x86_vmm_local_sync(void)
{
    arch_flush_tlb_all();
}

// Pre-check the whole range: user half only, no huge leaves in the
// way.  Runs before the first allocation so a rejection publishes
// nothing.
static int pt_range_precheck(uint64_t *root, uint64_t start, uint64_t end)
{
    for (uint64_t va = start; va < end; va += PAGE_4K_SIZE) {
        size_t l0 = (size_t)(va >> PAGE_PGD_SHIFT) & 0x1ff;
        size_t l1 = (size_t)(va >> PAGE_1G_SHIFT)  & 0x1ff;
        size_t l2 = (size_t)(va >> PAGE_2M_SHIFT)  & 0x1ff;

        if (l0 >= 256)
            return -EINVAL;             // kernel half is never edited

        uint64_t pgde = root[l0];
        if (!(pgde & PAGE_VALID))
            continue;
        uint64_t *pud = (uint64_t *)Phy_To_Virt(x86_pte_4k_pa(pgde));

        uint64_t pude = pud[l1];
        if (!(pude & PAGE_VALID))
            continue;
        if (pude & PAGE_HUGE)
            return -EINVAL;             // 1 GiB leaf

        uint64_t *pmd = (uint64_t *)Phy_To_Virt(x86_pte_4k_pa(pude));
        if ((pmd[l2] & PAGE_VALID) && (pmd[l2] & PAGE_HUGE))
            return -EINVAL;             // 2 MiB leaf
    }
    return 0;
}

// Return the next-level table for *slot, publishing a fresh one (with
// its undo record allocated first) when the slot is empty.
static uint64_t *pt_get_next(uint64_t *slot, uint64_t flags,
                             pt_undo_t **undo, int *rc)
{
    if (*slot & PAGE_VALID) {
        if (*slot & PAGE_HUGE) {
            *rc = -EINVAL;
            return NULL;
        }
        return (uint64_t *)Phy_To_Virt(x86_pte_4k_pa(*slot));
    }

    // Undo record BEFORE the table is published: rollback never has
    // to allocate.
    pt_undo_t *u = (pt_undo_t *)kmalloc(sizeof(*u));
    if (!u) {
        *rc = -ENOMEM;
        return NULL;
    }
    void *t = calloc(1, PAGE_4K_SIZE);
    if (!t) {
        kfree(u);
        *rc = -ENOMEM;
        return NULL;
    }
    u->slot  = slot;
    u->old   = *slot;
    u->table = t;
    u->next  = *undo;
    *undo    = u;

    *slot = Virt_To_Phy((uint64_t)t) | flags;
    return (uint64_t *)t;
}

int x86_vmm_prepare_4k_range(uint64_t *root, uint64_t start, uint64_t end)
{
    if (!root)
        return -EINVAL;
    if ((start | end) & (PAGE_4K_SIZE - 1))     // 4 KiB aligned range
        return -EINVAL;
    if (end < start)
        return -EINVAL;
    if (start == end)
        return 0;

    int rc = pt_range_precheck(root, start, end);
    if (rc)
        return rc;

    pt_undo_t *undo = NULL;
    for (uint64_t va = start; va < end; va += PAGE_4K_SIZE) {
        size_t l0 = (size_t)(va >> PAGE_PGD_SHIFT) & 0x1ff;
        size_t l1 = (size_t)(va >> PAGE_1G_SHIFT)  & 0x1ff;
        size_t l2 = (size_t)(va >> PAGE_2M_SHIFT)  & 0x1ff;

        uint64_t *pud = pt_get_next(&root[l0], PAGE_USER_PGD, &undo, &rc);
        if (!pud) break;
        uint64_t *pmd = pt_get_next(&pud[l1], PAGE_USER_PUD, &undo, &rc);
        if (!pmd) break;
        uint64_t *pt  = pt_get_next(&pmd[l2], PAGE_USER_PUD, &undo, &rc);
        if (!pt) break;
    }

    if (rc != 0) {
        // Restore the published parent slots (reverse publish order),
        // then reload CR3, and only then release the new tables.
        for (pt_undo_t *u = undo; u; u = u->next)
            *u->slot = u->old;
        if (undo)
            x86_vmm_local_sync();
        while (undo) {
            pt_undo_t *n = undo->next;
            kfree(undo->table);
            kfree(undo);
            undo = n;
        }
        return rc;
    }

    // Success: the tables stay published; only the undo records go.
    while (undo) {
        pt_undo_t *n = undo->next;
        kfree(undo);
        undo = n;
    }
    return 0;
}

// ── Translation + permission walkers (moved from <arch/mmu.h>) ──
// Contract: full-leaf translation for 4 KiB / 2 MiB / 1 GiB entries
// (page base + in-page offset), no PTE-flag interpretation; and the
// cross-level effective-permission snapshot for a user range.  The
// algorithms are byte-identical to the former arch/mmu.h inline
// bodies — only the linkage changed (inline → vmm TU function).

uintptr_t arch_virt_to_phys(void *pgtbl, uintptr_t va)
{
    uint64_t *pgd = (uint64_t *)pgtbl;
    uint64_t l0 = (va >> 39) & 0x1FF;
    if (!(pgd[l0] & 1)) return 0;
    uint64_t *pud = (uint64_t *)(x86_pte_4k_pa(pgd[l0]) + ARCH_PAGE_OFFSET);
    uint64_t l1 = (va >> 30) & 0x1FF;
    if (!(pud[l1] & 1)) return 0;
    if (pud[l1] & 0x80)  // 1 GiB huge page
        return x86_pte_1g_pa(pud[l1]) | (va & 0x3FFFFFFF);
    uint64_t *pmd = (uint64_t *)(x86_pte_4k_pa(pud[l1]) + ARCH_PAGE_OFFSET);
    uint64_t l2 = (va >> 21) & 0x1FF;
    if (!(pmd[l2] & 1)) return 0;
    if (pmd[l2] & 0x80)  // 2 MiB huge page
        return x86_pte_2m_pa(pmd[l2]) | (va & 0x1FFFFF);
    uint64_t *pte = (uint64_t *)(x86_pte_4k_pa(pmd[l2]) + ARCH_PAGE_OFFSET);
    uint64_t l3 = (va >> 12) & 0x1FF;
    if (!(pte[l3] & 1)) return 0;
    return x86_pte_4k_pa(pte[l3]) | (va & 0xFFF);
}

// Cross-level effective-permission walk: returns true iff every page in
// [addr, addr+len) is valid + user-accessible + (writable ? RW or COW set),
// ANDing perms across pgd→pud→pmd→pte (x86 semantics: any level
// USER=0 → supervisor page, any level WRITE=0 → read-only, COW bit
// 10 (x86_64 ignored) counts as a writable-eligible marker — see below).
// Handles 4 KiB + 2 MiB pages (OS01 creates no 1 GiB pages, defensive false on 1 GiB
// PUD entry).
//
// COW-eligibility (Task 7): when writable=true, a PTE that has
// PAGE_VALID + PAGE_USER + PAGE_COW (bit 10) passes the check.  This is
// the "pure syscall_check_user_range accepts eligible COW without
// changing PTEs" contract — a kernel caller may fast-check the range,
// and any actual write goes through prepare_user_write_range(_locked)
// to privatize the COW leaf atomically.  CALLERS WHO ONLY WANT TO
// VERIFY "is this range fully writable" SHOULD FOLLOW UP WITH
// prepare_user_write_range (the FT path); this check is a snapshot,
// not a pin — munmap can race the gap.
//
// 2 MiB huge pages do not carry PAGE_COW (huge pages are private from
// allocation; fork copies them eagerly — see kernel/arch/x86_64/sched/fork.c), so
// the huge branch keeps its strict RW requirement.
//
// addr+len overflow is self-guarded here -- callers may legitimately pass
// (addr=2, len=UINT64_MAX) for hostile-input filtering, so we cannot rely
// on the caller to pre-check.
//
// `pgtbl` is parameterized (not read from CR3) so the selftest (Task 3)
// can exercise the walker against synthetic page tables.
bool arch_user_range_accessible(void *pgtbl, uint64_t addr,
                                uint64_t len, bool writable)
{
    uint64_t *pgd = (uint64_t *)pgtbl;
    if (len == 0) return true;                       // empty range → trivially OK
    if (addr + len < addr) return false;              // addr+len overflow
    uint64_t end = addr + len;
    for (uint64_t va = addr & ~(uint64_t)0xFFF; va < end; ) {
        uint64_t l0 = (va >> 39) & 0x1FF;
        if (!(pgd[l0] & 1)) return false;
        bool user = !!(pgd[l0] & 4), rw = !!(pgd[l0] & 2);

        uint64_t *pud = (uint64_t *)(x86_pte_4k_pa(pgd[l0]) + ARCH_PAGE_OFFSET);
        uint64_t l1 = (va >> 30) & 0x1FF;
        if (!(pud[l1] & 1)) return false;
        user = user && !!(pud[l1] & 4);
        rw   = rw   && !!(pud[l1] & 2);
        if (pud[l1] & 0x80) return false;           // 1 GiB: defensive (not created)

        uint64_t *pmd = (uint64_t *)(x86_pte_4k_pa(pud[l1]) + ARCH_PAGE_OFFSET);
        uint64_t l2 = (va >> 21) & 0x1FF;
        if (!(pmd[l2] & 1)) return false;
        user = user && !!(pmd[l2] & 4);
        rw   = rw   && !!(pmd[l2] & 2);
        if (pmd[l2] & 0x80) {                       // 2 MiB huge page (PMD is leaf)
            if (!user || (writable && !rw)) return false;
            va = (va & ~(uint64_t)0x1FFFFF) + 0x200000ULL;
            continue;
        }

        uint64_t *pte = (uint64_t *)(x86_pte_4k_pa(pmd[l2]) + ARCH_PAGE_OFFSET);
        uint64_t l3 = (va >> 12) & 0x1FF;
        if (!(pte[l3] & 1)) return false;
        user = user && !!(pte[l3] & 4);
        bool upper_rw = rw;
        rw   = rw   && !!(pte[l3] & 2);
        // PAGE_COW (bit 10) counts as writable-eligible: the kernel
        // path that ACTUALLY writes to user memory must privatize the
        // leaf via prepare_user_write_range first.
        bool cow = !!(pte[l3] & (1UL << 10));
        if (!user || (writable && !rw && !(upper_rw && cow))) return false;
        va += 0x1000ULL;
    }
    return true;
}

/* LMAP-M3: Revoke boot-time low identity mapping (PML4[0]) once all APs
 * have completed real-mode trampoline bring-up and run in the high half.
 * IMPORTANT: PML4[0] aliases the same physical PUD table as PML4[256]
 * (direct-map at ARCH_PAGE_OFFSET); only clear the slot, never free it. */
int x86_vmm_unmap_low_identity(void)
{
    if (kernel_map == NULL)
        return -EINVAL;
#ifndef OS01_HOST_TEST
    uint64_t rsp = 0;
    __asm__ volatile("mov %%rsp, %0" : "=r"(rsp));
    if (rsp < ARCH_PAGE_OFFSET)
        return -EPERM;
#endif
    __atomic_store_n(&kernel_map[0], 0ULL, __ATOMIC_RELEASE);
    tlb_shootdown();
    return 0;
}
