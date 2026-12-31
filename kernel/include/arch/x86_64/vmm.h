#ifndef _ARCH_X86_64_VMM_H
#define _ARCH_X86_64_VMM_H

/*
 * x86_64-private VMM surface (mm-architecture-boundaries Task 2).
 *
 * The x86 page-table implementation (kernel/arch/x86_64/memory/vmm.c)
 * and everything that manipulates raw x86 roots include this header.
 * The arch-neutral public <memory/vmm.h> carries ONLY the shared TLB
 * broadcast; nothing here may leak into it.
 */

#include <stdint.h>
#include <stddef.h>
#include <arch/mmu.h>              /* ARCH_PAGE_OFFSET, arch_flush_tlb_all */
#include <arch/x86_64/mmu.h>       /* arch_get_page_table / arch_switch_mm
                                    * / walkers (arch_virt_to_phys,
                                    * arch_user_range_accessible) */
#include <memory/user_resident.h>

struct vm_area_struct;

// Top-level page-table index shift (39 on x86_64).
#define PAGE_PGD_SHIFT 39

// Pointer to a page-table level (root or intermediate).  Replaces the old
// `#define mmap uint64_t*` type macro (ARCH-7): that macro poisoned the name
// `mmap` repo-wide, forcing save/restore blocks around every `ops->mmap`
// field.  A typedef collides with nothing.
typedef uint64_t *ptbl_t;

extern ptbl_t kernel_map;

// Local TLB reload alias: the x86 callers' shorthand for the full CR3
// reload (unmap/TLB ownership plan: the user root is single-task owned
// and active only on the local CPU).
#define flush_tlb()    arch_flush_tlb_all()

// ── Raw page-table API (implementation: arch/x86_64/memory/vmm.c) ──

int x86_vmm_try_map_2m(uint64_t *pgdir, uintptr_t physical_address,
                       uintptr_t virtual_address, uint64_t flags);
void x86_vmm_map_2m(uint64_t *pgdir, uintptr_t physical_address,
                    uintptr_t virtual_address, uint64_t flags);
ptbl_t vmm_alloc_map(void);
void vmm_free_user_map(ptbl_t pgdir);

/* vmm_init adopts the boot page table as the kernel map and direct-maps
 * every represented RAM frame.  0 on success; -ENOMEM if any
 * intermediate-table allocation fails — the caller is expected to
 * fatally halt on any non-zero return (kernel/arch/x86_64/memory/boot.c). */
int vmm_init(void);

/* Revoke the boot-time low identity mapping (kernel_map[0]) after AP bring-up.
 * Only clears PML4[0] — never frees the shared PUD referenced by PML4[256]. */
int x86_vmm_unmap_low_identity(void);

// Walk PGD->PUD->PMD->PTE, return pointer to PTE[level3] entry.
// If allocate=true, allocates missing intermediate tables via calloc.
// flags carries PAGE_USER for user-accessible intermediate levels.
// Returns NULL if allocate fails (OOM) or a required table is missing
// with allocate=false.
uint64_t *vmm_pt_walk(uint64_t *pgdir, uint64_t virt,
                      uint64_t flags, int allocate);

/* ── Boot-initializer checked table allocation (aarch64 M1 plan
 * Task 5) ─────────────────────────────────────────────────────
 * vmm_get_next_level_checked: same semantics as the internal
 * get_next_level but allocates the missing intermediate table
 * (one 4 KiB PGD/PUD/PMD page through the kernel's calloc) with a
 * checked result, returning -ENOMEM instead of constructing a NULL
 * entry.  On success *out_pa (if non-NULL) is set to the resolved
 * table page PA (whether the slot was filled or already present). */
int  vmm_get_next_level_checked(uint64_t *current_level, size_t entry,
                                uint64_t flags, uint64_t *out_pa);

/* ── x86 4 KiB PTE backend helpers (aarch64 M3.2 Task 15).  These own
 * the PAGE_* hardware bit layout.  Leaf release ownership lives in
 * x86_user_resident_take + sync + x86_user_resident_finish. */
int  x86_vmm_map_4k(uint64_t *pgdir, uint64_t phys,
                    uint64_t virt, uint64_t flags);
int  x86_vmm_query_4k_page(uint64_t *pgdir, uint64_t virt,
                           uint64_t *phys_out, uint64_t *flags_out);

/* ── Checked user-stack slot probe (User VM 3 Task 2) ─────────────
 *
 * Answers one question for an UNPUBLISHED user root: what does the
 * 4 KiB leaf slot of this stack VA hold?  Every level is validated
 * BEFORE the next table is dereferenced:
 *   - user half only, page-aligned VA, non-NULL root;
 *   - a reserved form (PAGE_HUGE on a PGD entry, PAGE_HUGE or
 *     PAGE_PROTNONE on a non-present PUD/PMD entry) is -EINVAL;
 *   - a present ancestor must be a table pointer with a legal
 *     (non-zero, page-aligned, representable) PA and must carry
 *     PAGE_USER | PAGE_WRITE;
 *   - a legal 2 MiB / 1 GiB leaf covering the VA is -EEXIST — the
 *     installer treats it as a conflict and never overwrites it.
 *
 * Returns 0 with *leaf_word set: 0 for an empty slot, or the raw word
 * of a PRESENT leaf / PROTNONE stash for the caller to judge. */
int  x86_vmm_user_stack_slot(uint64_t *root, uint64_t va,
                             uint64_t *leaf_word);

/* ── Allocation-free leaf withdraw / release (munmap transaction) ──
 *
 * x86_vmm_take_4k saves the full old descriptor (PRESENT or PROTNONE)
 * and clears the slot.  It NEVER frees the data page or changes a COW
 * count.
 *
 * x86_user_resident_{query,take,finish} classify leaves against an
 * optional VMA, clear the slot before returning ownership, and release
 * owned resources via the shared user_resident_release contract.
 *
 * x86_vmm_has_2m reports a user 2 MiB block leaf covering va;
 * x86_vmm_take_2m (2 MiB-aligned va only) clears and returns it.
 * The 2 MiB pages themselves stay with their current owner. */
uint64_t x86_vmm_take_4k(uint64_t *root, uint64_t va);
bool     x86_vmm_has_2m(uint64_t *root, uint64_t va);
uint64_t x86_vmm_take_2m(uint64_t *root, uint64_t va);

int  x86_user_resident_query(uint64_t *root, uint64_t va,
                             const struct vm_area_struct *vma,
                             struct user_resident_leaf *out);
int  x86_user_resident_take(uint64_t *root, uint64_t va,
                            const struct vm_area_struct *vma,
                            struct user_resident_leaf *out, uint64_t *old_word);
void x86_user_resident_finish(struct user_resident_leaf *leaf);
_Noreturn void x86_user_resident_invariant(const char *reason);
void x86_fork_test_note_reclaim(uint64_t *root,
                                  const struct user_resident_leaf *leaf);

struct mm_struct;
void x86_mm_free_user_map(struct mm_struct *mm);

/* ── Intermediate-table preparation for a range (device MAP_FIXED) ──
 *
 * Allocate every missing PGD/PUD/PMD/PT table covering the 4 KiB
 * aligned [start, end) range WITHOUT writing a leaf.  Every published
 * table gets an undo record allocated first; on any allocation
 * failure the parent slots are restored in reverse publish order, the
 * local sync runs, and then the new tables are freed.  Huge-leaf
 * conflicts and addresses outside the user half return -EINVAL before
 * any allocation.  After success every 4 KiB slot is writable without
 * further allocation.
 *
 * x86_vmm_local_sync is the local CR3 reload used by that rollback.
 * It is weak in the kernel so host harnesses can observe the
 * clear -> sync -> free order without executing privileged asm. */
int  x86_vmm_prepare_4k_range(uint64_t *root, uint64_t start,
                              uint64_t end);
void x86_vmm_local_sync(void);

#endif /* _ARCH_X86_64_VMM_H */
