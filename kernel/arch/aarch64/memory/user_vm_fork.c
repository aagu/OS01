/* kernel/arch/aarch64/memory/user_vm_fork.c
 *
 * AArch64 anonymous-VM fork transaction (M4 Task 2 body, split from
 * user_vm_policy.c).
 *
 * Owns user_vm_clone_fork and its clone_* stage/rollback helpers:
 * the borrow phase (via 4-level page-table walk), the checked COW
 * commit, child publication and exact-undo rollback.  Residency and
 * sharing/backing ownership live directly in the L3 PTE 4-bit software
 * bits (VM_SHARED_REF / VM_COW / VM_BACKING / VM_PROTNONE).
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
#include <memory/slab.h>                     /* kmalloc / kfree */
#include <memory/vma.h>                      /* complete vma_t */
#include <memory/vm_area.h>                  /* vm_area_insert_sorted,
                                              * list_is_empty */
#include <arch/aarch64/mmu.h>                /* AARCH64_USER_MIN/LIMIT */
#include <arch/aarch64/user_vm_policy.h>     /* public fork API */
#include <arch/aarch64/user_vm_internal.h>
#include <memory/user_resident.h>
#include <memory/mm_rss.h>
#include <arch/aarch64/user_vm_leaf.h>       /* leaf adapter tri-state + walk */
#include <arch/aarch64/vmm_backend.h>        /* arch_vmm_map_4k_new/update_4k */
#ifdef OS01_SELFTEST
#include <selftest/fork.h>
#endif

/* ── fork clone transaction ─────────────────────────────────────── */

struct clone_stage {
    struct clone_stage *next;
    uint64_t            va;
    uint64_t            pa;
    struct user_vm_leaf parent_leaf;       /* PRESENT/STASHED snapshot + full old flags */
    uint32_t            parent_new_flags;  /* target flags on parent after commit */
    uint16_t            old_refs;
    bool                is_backing;
    bool                first_share;
    bool                acquired;
    bool                parent_updated;
    bool                child_mapped;
};

static int fail_if_any_leaf(uint64_t va, const struct user_vm_leaf *leaf,
                            void *ctx)
{
    (void)va;
    (void)leaf;
    (void)ctx;
    return 1;
}

static void clone_stages_free(struct clone_stage *s)
{
    while (s) {
        struct clone_stage *next = s->next;
        kfree(s);
        s = next;
    }
}

/* Borrowed child leaves: remove them, verify the PA, and decrement RSS.
 * The PA is never freed here — the parent still owns it. */
static void clone_unmap_children(mm_t *child, struct clone_stage *s,
                                 const struct aarch64_vmm_user_batch *child_batch)
{
    for (; s; s = s->next) {
        if (!s->child_mapped)
            continue;
        struct user_vm_leaf leaf;
        int rc = arch_user_vm_remove_batch(child_batch, s->va, &leaf);
        if (rc != 0 || leaf.state == USER_VM_ABSENT || leaf.pa != s->pa)
            arch_user_vm_invariant("fork rollback child leaf mismatch");
        if (!mm_rss_sub_checked(child, PAGE_4K_SIZE))
            arch_user_vm_invariant("fork rollback child rss underflow");
        s->child_mapped = false;
    }
}

/* Undo the committed PMM COW references.  A first share established BOTH
 * references, so it is released back to exclusive (0); an already-shared
 * page only loses the one reference this fork added. */
static void clone_release_refs(struct clone_stage *s)
{
    for (; s; s = s->next) {
        if (!s->acquired)
            continue;
        if (s->first_share) {
            struct user_resident_leaf child_leaf = {
                .va    = s->va,
                .pa    = s->pa,
                .span  = USER_RESIDENT_SPAN_4K,
                .state = USER_RESIDENT_PRESENT,
                .owner = USER_RESIDENT_COW,
            };
            if (user_resident_release(&child_leaf, NULL) < 0)
                arch_user_vm_invariant("fork rollback first share");
            if (user_resident_cow_keep(s->pa) < 0)
                arch_user_vm_invariant("fork rollback first share");
        } else {
            struct user_resident_leaf leaf = {
                .va    = s->va,
                .pa    = s->pa,
                .span  = USER_RESIDENT_SPAN_4K,
                .state = USER_RESIDENT_PRESENT,
                .owner = USER_RESIDENT_COW,
            };
            if (user_resident_release(&leaf, NULL) < 0)
                arch_user_vm_invariant("fork rollback shared");
        }
        s->acquired = false;
    }
}

/* Restore every parent leaf whose flags (permissions or software bits)
 * this fork modified during Commit. */
static void clone_restore_parent_leaves(struct clone_stage *s,
                                        const struct aarch64_vmm_user_batch *parent_batch)
{
    for (; s; s = s->next) {
        if (!s->parent_updated)
            continue;
        uint64_t old_pa = 0;
        uint32_t old_vm = 0;
        int rc = arch_vmm_user_batch_update_4k(parent_batch, s->pa, s->va,
                                               s->parent_leaf.flags,
                                               &old_pa, &old_vm);
        if (rc != 0 || old_pa != s->pa || old_vm != s->parent_new_flags)
            arch_user_vm_invariant("fork rollback parent restore mismatch");
        s->parent_updated = false;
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
    struct clone_stage                 **tail;
};

static int clone_borrow_leaf_cb(uint64_t va, const struct user_vm_leaf *leaf,
                                void *raw_ctx)
{
    struct clone_borrow_ctx *b = (struct clone_borrow_ctx *)raw_ctx;

    /* Device-window leaves (VM_NOCACHE) are never inherited across fork. */
    if ((leaf->flags & VM_NOCACHE) != 0)
        return 0;

    bool is_backing = (leaf->flags & VM_BACKING) != 0;

    struct clone_stage *st = kmalloc(sizeof(*st));
    if (!st)
        return -ENOMEM;
    __builtin_memset(st, 0, sizeof(*st));
    st->va          = va;
    st->pa          = leaf->pa;
    st->parent_leaf = *leaf;
    st->is_backing  = is_backing;
    *b->tail = st;
    b->tail = &st->next;

    uint32_t child_init_vm = 0;
    uint32_t child_stashed_vm = 0;

    if (is_backing) {
        st->old_refs = 0;
        st->first_share = false;
        st->parent_new_flags = leaf->flags;
        if (leaf->state == USER_VM_STASHED) {
            child_init_vm    = VM_USER_RO | VM_NO_EXEC | VM_BACKING;
            child_stashed_vm = VM_PROTNONE | VM_BACKING;
        } else {
            child_init_vm = leaf->flags;
        }
    } else {
        st->old_refs = page_cow_refs(leaf->pa);
        if ((leaf->flags & VM_SHARED_REF) == 0) {
            if (st->old_refs != 0)
                return -EINVAL;
            st->first_share = true;
        } else {
            if (st->old_refs == 0)
                return -EINVAL;
            if (st->old_refs == UINT16_MAX)
                return -EOVERFLOW;
            if (leaf->state == USER_VM_PRESENT && (leaf->flags & VM_WRITE))
                return -EINVAL;
        }

        uint32_t shared_flags;
        if (leaf->state == USER_VM_STASHED) {
            shared_flags     = VM_PROTNONE | VM_SHARED_REF;
            child_init_vm    = VM_USER_RO | VM_NO_EXEC | VM_SHARED_REF;
            child_stashed_vm = shared_flags;
        } else if ((leaf->flags & (VM_WRITE | VM_COW)) != 0) {
            shared_flags  = VM_USER_RO | VM_NO_EXEC | VM_SHARED_REF | VM_COW;
            child_init_vm = shared_flags;
        } else {
            shared_flags  = leaf->flags | VM_SHARED_REF;
            child_init_vm = shared_flags;
        }
        st->parent_new_flags = shared_flags;
    }

    int rc = arch_vmm_user_batch_map_4k(b->child_batch, leaf->pa, va,
                                        child_init_vm);
    if (rc)
        return rc;
    /* Record child mapping + RSS immediately before any subsequent fallible
     * step (including fault injection and STASHED update) so rollback never
     * underflows RSS. */
    st->child_mapped = true;
    mm_rss_add(b->child, PAGE_4K_SIZE);

#ifdef OS01_SELFTEST
    if (sched_fork_test_hit(current ? current->pid : 0,
                            SCHED_FORK_TEST_CLONE_A))
        return -ENOMEM;
#endif

    if (leaf->state == USER_VM_STASHED) {
        rc = arch_vmm_user_batch_update_4k(b->child_batch, leaf->pa, va,
                                           child_stashed_vm, NULL, NULL);
        if (rc)
            return rc;
    }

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

    struct clone_stage *stages = NULL;
    struct clone_stage **tail = &stages;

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

    /* Phase 1 (Borrow): walk parent page table tree and populate child
     * leaves at the same PAs.  No PMM reference is acquired yet. */
    struct clone_borrow_ctx bctx = {
        .child       = child,
        .child_batch = &child_batch,
        .tail        = tail,
    };
    rc = arch_user_vm_walk(parent_root, AARCH64_USER_MIN, AARCH64_USER_LIMIT,
                           clone_borrow_leaf_cb, &bctx);
    if (rc)
        goto fail;

    /* Phase 2 (Commit): acquire PMM COW references and update parent
     * leaves (writable -> RO/NX|SHARED|COW, first-share RO/RX/STASHED ->
     * |SHARED).  Backing leaves are skipped. */
    for (struct clone_stage *st = stages; st; st = st->next) {
        if (st->is_backing)
            continue;

        rc = pmm_cow_acquire(st->pa, st->first_share);
        if (rc)
            goto fail;
        st->acquired = true;

        if (st->parent_new_flags != st->parent_leaf.flags) {
            uint64_t old_pa = 0;
            uint32_t old_vm = 0;
            int urc = arch_vmm_user_batch_update_4k(&parent_batch, st->pa,
                                                    st->va,
                                                    st->parent_new_flags,
                                                    &old_pa, &old_vm);
            if (urc != 0 || old_pa != st->pa ||
                old_vm != st->parent_leaf.flags)
                arch_user_vm_invariant("fork parent update mismatch");
            st->parent_updated = true;
        }
    }

    /* Phase 3 (Publish). */
    rc = publish(arg);
    if (rc)
        goto fail;

    clone_stages_free(stages);
    return 0;

fail:
    clone_unmap_children(child, stages, &child_batch);
    clone_release_refs(stages);
    clone_restore_parent_leaves(stages, &parent_batch);
    clone_child_clear(child);
    clone_stages_free(stages);
    return rc;
}
