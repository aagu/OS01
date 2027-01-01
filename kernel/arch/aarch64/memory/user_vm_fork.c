/* kernel/arch/aarch64/memory/user_vm_fork.c
 *
 * AArch64 anonymous-VM fork transaction (M4 Task 2 body, split from
 * user_vm_policy.c; M2 lockstep tree walk + chunked page_log).
 *
 * Owns user_vm_clone_fork and its chunked page_log rollback helpers:
 * the lockstep borrow phase (via arch_vmm_user_lockstep_4k -> pt_tree_walk_lockstep),
 * the checked COW commit, child publication and exact-undo rollback.
 * Residency and sharing/backing ownership live directly in the L3 PTE
 * 4-bit software bits (VM_SHARED_REF / VM_COW / VM_BACKING / VM_PROTNONE).
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <kernel.h>                          /* container_of */
#include <list.h>
#include <sched/task.h>                      /* complete mm_t */
#include <fs/vfs.h>                          /* vfs_node_get (file VMA refs) */
#include <memory/pmm.h>                      /* pmm_cow_acquire/release,
                                              * page_cow_refs */
#include <memory/page_log.h>                 /* chunked 4K rollback log */
#include <memory/slab.h>                     /* kmalloc (VMA clones) */
#include <memory/vma.h>                      /* complete vma_t */
#include <memory/vm_area.h>                  /* vm_area_insert_sorted,
                                              * list_is_empty */
#include <arch/aarch64/mmu.h>                /* AARCH64_USER_MIN/LIMIT */
#include <arch/aarch64/user_vm_policy.h>     /* public fork API */
#include <arch/aarch64/user_vm_internal.h>
#include <memory/user_resident.h>
#include <memory/mm_rss.h>
#include <arch/aarch64/user_vm_leaf.h>       /* leaf adapter tri-state + walk */
#include <arch/aarch64/vmm_backend.h>        /* lockstep + direct-slot fork API */
#ifdef OS01_SELFTEST
#include <selftest/fork.h>
#endif

/* ── fork clone transaction ─────────────────────────────────────── */

#define A64_FORK_F_BACKING        (1u << 0)
#define A64_FORK_F_FIRST_SHARE    (1u << 1)
#define A64_FORK_F_ACQUIRED       (1u << 2)
#define A64_FORK_F_PARENT_UPDATED (1u << 3)
#define A64_FORK_F_CHILD_MAPPED   (1u << 4)

struct a64_fork_log_entry {
    uint64_t                  va;
    uint64_t                  pa;
    struct arch_vmm_fork_slot slot;
    uint32_t                  parent_old_flags;
    uint32_t                  parent_new_flags;
    uint16_t                  old_refs;
    uint16_t                  state;
};

static int fail_if_any_leaf(uint64_t va, const struct user_vm_leaf *leaf,
                            void *ctx)
{
    (void)va;
    (void)leaf;
    (void)ctx;
    return 1;
}

static int noop_teardown_leaf(uint64_t va, uint64_t pa, uint32_t vm_flags,
                              bool stashed, void *ctx)
{
    (void)va;
    (void)pa;
    (void)vm_flags;
    (void)stashed;
    (void)ctx;
    return 0;
}

/* Roll back every logged entry in reverse order: clear child leaf & RSS,
 * release PMM COW refs (preserving exact two-step first_share undo without
 * freeing the parent's page), and restore parent leaf descriptor. */
static void clone_rollback_log(mm_t *child, struct page_log *log,
                               const struct aarch64_vmm_user_batch *child_batch,
                               const struct aarch64_vmm_user_batch *parent_batch)
{
    PAGE_LOG_FOR_EACH_REV(log, struct a64_fork_log_entry, e) {
        if ((e->state & A64_FORK_F_CHILD_MAPPED) != 0) {
            if (arch_vmm_fork_slot_unmap_child(&e->slot, child_batch,
                                               e->va, e->pa) != 0)
                arch_user_vm_invariant("fork rollback child leaf mismatch");
            if (!mm_rss_sub_checked(child, PAGE_4K_SIZE))
                arch_user_vm_invariant("fork rollback child rss underflow");
            e->state &= (uint16_t)~A64_FORK_F_CHILD_MAPPED;
        }

        if ((e->state & A64_FORK_F_ACQUIRED) != 0) {
            if ((e->state & A64_FORK_F_FIRST_SHARE) != 0) {
                struct user_resident_leaf child_leaf = {
                    .va    = e->va,
                    .pa    = e->pa,
                    .span  = USER_RESIDENT_SPAN_4K,
                    .state = USER_RESIDENT_PRESENT,
                    .owner = USER_RESIDENT_COW,
                };
                if (user_resident_release(&child_leaf, NULL) < 0)
                    arch_user_vm_invariant("fork rollback first share");
                if (user_resident_cow_keep(e->pa) < 0)
                    arch_user_vm_invariant("fork rollback first share");
            } else {
                struct user_resident_leaf leaf = {
                    .va    = e->va,
                    .pa    = e->pa,
                    .span  = USER_RESIDENT_SPAN_4K,
                    .state = USER_RESIDENT_PRESENT,
                    .owner = USER_RESIDENT_COW,
                };
                if (user_resident_release(&leaf, NULL) < 0)
                    arch_user_vm_invariant("fork rollback shared");
            }
            e->state &= (uint16_t)~A64_FORK_F_ACQUIRED;
        }

        if ((e->state & A64_FORK_F_PARENT_UPDATED) != 0) {
            if (arch_vmm_fork_slot_restore_parent(&e->slot, parent_batch,
                                                  e->va, e->pa,
                                                  e->parent_old_flags,
                                                  e->parent_new_flags) != 0)
                arch_user_vm_invariant("fork rollback parent restore mismatch");
            e->state &= (uint16_t)~A64_FORK_F_PARENT_UPDATED;
        }
    }
}

static void clone_child_clear(mm_t *child)
{
    aarch64_user_vm_free_vmas(child);
    if (mm_rss_bytes(child) != 0)
        arch_user_vm_invariant("clone_child_clear: non-zero rss");
    child->start_code   = child->end_code   = 0;
    child->start_data   = child->end_data   = 0;
    child->start_rodata = child->end_rodata = 0;
    child->start_brk    = child->end_brk    = 0;
    child->start_stack  = 0;
    child->mmap_base    = 0;
}

struct clone_borrow_ctx {
    mm_t                                *child;
    const struct aarch64_vmm_user_batch *child_batch;
    struct page_log                     *log;
};

static int clone_borrow_leaf_cb(uint64_t va, uint64_t pa, uint32_t vm_flags,
                                bool stashed, struct arch_vmm_fork_slot *slot,
                                void *raw_ctx)
{
    struct clone_borrow_ctx *b = (struct clone_borrow_ctx *)raw_ctx;

    /* Device-window leaves (VM_NOCACHE) are never inherited across fork. */
    if ((vm_flags & VM_NOCACHE) != 0)
        return 0;

    bool is_backing = (vm_flags & VM_BACKING) != 0;

    struct a64_fork_log_entry entry;
    __builtin_memset(&entry, 0, sizeof(entry));
    entry.va               = va;
    entry.pa               = pa;
    entry.slot             = *slot;
    entry.parent_old_flags = vm_flags;
    if (is_backing)
        entry.state |= A64_FORK_F_BACKING;

    uint32_t child_vm = 0;

    if (is_backing) {
        entry.old_refs = 0;
        entry.parent_new_flags = vm_flags;
        child_vm = stashed ? (VM_PROTNONE | VM_BACKING) : vm_flags;
    } else {
        entry.old_refs = page_cow_refs(pa);
        if ((vm_flags & VM_SHARED_REF) == 0) {
            if (entry.old_refs != 0)
                return -EINVAL;
            entry.state |= A64_FORK_F_FIRST_SHARE;
        } else {
            if (entry.old_refs == 0)
                return -EINVAL;
            if (entry.old_refs == UINT16_MAX)
                return -EOVERFLOW;
            if (!stashed && (vm_flags & VM_WRITE))
                return -EINVAL;
        }

        uint32_t shared_flags;
        if (stashed) {
            shared_flags = VM_PROTNONE | VM_SHARED_REF;
        } else if ((vm_flags & (VM_WRITE | VM_COW)) != 0) {
            shared_flags = VM_USER_RO | VM_NO_EXEC | VM_SHARED_REF | VM_COW;
        } else {
            shared_flags = vm_flags | VM_SHARED_REF;
        }
        entry.parent_new_flags = shared_flags;
        child_vm = shared_flags;
    }

    if (entry.parent_new_flags != entry.parent_old_flags) {
        int prc = arch_vmm_fork_slot_prepare_parent(&entry.slot, pa,
                                                    entry.parent_new_flags);
        if (prc)
            return prc;
    }

    /* Push log entry before writing child leaf so rollback always sees it. */
    struct a64_fork_log_entry *logged =
        (struct a64_fork_log_entry *)page_log_push(b->log);
    if (!logged)
        return -ENOMEM;
    *logged = entry;

    int rc = arch_vmm_fork_slot_write_child(&logged->slot, b->child_batch,
                                            va, pa, child_vm);
    if (rc)
        return rc;

    /* Record child mapping + RSS immediately before any subsequent fallible
     * step (including fault injection) so rollback never underflows RSS. */
    logged->state |= A64_FORK_F_CHILD_MAPPED;
    mm_rss_add(b->child, PAGE_4K_SIZE);

#ifdef OS01_SELFTEST
    if (sched_fork_test_hit(current ? current->pid : 0,
                            SCHED_FORK_TEST_CLONE_A))
        return -ENOMEM;
#endif

    return 0;
}

int user_vm_clone_fork(mm_t *parent, mm_t *child, int (*publish)(void *),
                       void *arg)
{
    if (!parent || !child || !publish || parent == child)
        return -EINVAL;
    if (!parent->pgdir || !child->pgdir)
        return -EINVAL;
    if (!list_is_empty(&child->vma_list) || mm_rss_bytes(child) != 0)
        return -EINVAL;

    uint64_t *parent_root = aarch64_user_vm_root_va(parent);
    uint64_t *child_root  = aarch64_user_vm_root_va(child);

    /* Mandatory empty-root check (catches dirty roots with bare IO leaves
     * whose RSS is 0). */
    if (arch_user_vm_walk(child_root, AARCH64_USER_MIN, AARCH64_USER_LIMIT,
                          fail_if_any_leaf, NULL) != 0)
        return -EINVAL;

    struct aarch64_vmm_user_batch child_batch;
    struct aarch64_vmm_user_batch parent_batch;
    int rc = arch_vmm_user_batch_begin(child_root, true, &child_batch);
    if (rc)
        return rc;
    rc = arch_vmm_user_batch_begin(parent_root, true, &parent_batch);
    if (rc)
        return rc;

    struct page_log log;
    page_log_init(&log, sizeof(struct a64_fork_log_entry), NULL, NULL);

    /* Copy the address layout, then every VMA node. */
    child->start_code   = parent->start_code;
    child->end_code     = parent->end_code;
    child->start_data   = parent->start_data;
    child->end_data     = parent->end_data;
    child->start_rodata = parent->start_rodata;
    child->end_rodata   = parent->end_rodata;
    child->start_brk    = parent->start_brk;
    child->end_brk      = parent->end_brk;
    child->start_stack  = parent->start_stack;
    child->mmap_base    = parent->mmap_base;

    for (list_t *p = parent->vma_list.next; p != &parent->vma_list;
         p = p->next) {
        vma_t *pv = container_of(p, vma_t, list);
        vma_t *cv = kmalloc(sizeof(*cv));
        if (!cv) {
            rc = -ENOMEM;
            goto fail;
        }
        *cv = *pv;
        list_init(&cv->list);
        aarch64_user_vm_vma_get_refs(cv);
        vm_area_insert_sorted(child, cv);
    }

    /* Phase 1 (Borrow): lockstep dual-tree walk populates child leaves directly
     * at the same PAs with zero per-page radix walks or kmallocs. */
    struct clone_borrow_ctx bctx = {
        .child       = child,
        .child_batch = &child_batch,
        .log         = &log,
    };
    rc = arch_vmm_user_lockstep_4k(&parent_batch, &child_batch,
                                   clone_borrow_leaf_cb, &bctx);
    if (rc)
        goto fail;

    /* Phase 2 (Commit): acquire PMM COW references and update parent
     * leaves directly via saved PTE slot pointers. Backing leaves are skipped. */
    PAGE_LOG_FOR_EACH(&log, struct a64_fork_log_entry, e) {
        if ((e->state & A64_FORK_F_BACKING) != 0)
            continue;

        bool first_share = (e->state & A64_FORK_F_FIRST_SHARE) != 0;
        rc = pmm_cow_acquire(e->pa, first_share);
        if (rc)
            goto fail;
        e->state |= A64_FORK_F_ACQUIRED;

        if (e->parent_new_flags != e->parent_old_flags) {
            if (arch_vmm_fork_slot_commit_parent(&e->slot, &parent_batch,
                                                 e->va, e->pa,
                                                 e->parent_old_flags,
                                                 e->parent_new_flags) != 0)
                arch_user_vm_invariant("fork parent update mismatch");
            e->state |= A64_FORK_F_PARENT_UPDATED;
        }
    }
    arch_vmm_user_batch_sync(&parent_batch);

    /* Phase 3 (Publish). */
    rc = publish(arg);
    if (rc)
        goto fail;

    page_log_free(&log);
    return 0;

fail:
    clone_rollback_log(child, &log, &child_batch, &parent_batch);
    arch_vmm_user_batch_sync(&parent_batch);
    /* Reclaim any intermediate child page tables allocated during Phase 1. */
    (void)arch_vmm_user_teardown_4k(child_root, noop_teardown_leaf, NULL);
    clone_child_clear(child);
    page_log_free(&log);
    return rc;
}
