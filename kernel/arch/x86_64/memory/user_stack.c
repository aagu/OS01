/* kernel/arch/x86_64/memory/user_stack.c — x86_64 user stack from
 * resident 4 KiB pages (User VM 3 Task 2).
 *
 * One private anonymous RW/NX VMA of USER_PRODUCT_STACK_BYTES, committed
 * eagerly as 512 resident 4 KiB leaves, with a single unmapped guard page
 * directly below it.  Both entry points run on an unpublished root the
 * caller owns exclusively, so no TLB synchronization is needed here: the
 * outer teardown (vma_free_all + vmm_free_user_map) owns the tables.
 */

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <kernel.h>               /* container_of */
#include <sched/task.h>           /* complete mm_t */
#include <memory/memory.h>        /* Phy_To_Virt */
#include <memory/pmm.h>           /* PAGE_4K_SIZE, alloc_4k_page */
#include <memory/slab.h>          /* kmalloc / kfree */
#include <memory/vma.h>           /* vma_t, VMA_* */
#include <memory/vm_area.h>       /* vm_area_lookup / insert_sorted */
#include <memory/user_resident.h>
#include <memory/user_stack.h>    /* shared capacity + bounded writer */
#include <arch/x86_64/pte.h>      /* PAGE_* hardware bits */
#include <arch/x86_64/vmm.h>
#include <arch/x86_64/mm_rss.h>      /* checked slot probe, map_4k, VM 1 */
#include <arch/x86_64/user_stack.h>

#define STACK_PAGE_BYTES ((uint64_t)PAGE_4K_SIZE)
#define STACK_LEAF_FLAGS (PAGE_USER | PAGE_WRITE | PAGE_VALID | PAGE_NO_EXEC)

static uint64_t *stack_root(mm_t *mm)
{
    return (uint64_t *)Phy_To_Virt((uint64_t)mm->pgdir);
}

/* Nothing may already own [guard, top): no VMA, no leaf, no stash and
 * no legal huge leaf.  Runs before the first allocation, so a rejection
 * publishes nothing. */
static int x86_user_stack_precheck(mm_t *mm, uint64_t guard, uint64_t top)
{
    uint64_t *root = stack_root(mm);

    for (list_t *pos = mm->vma_list.next; pos != &mm->vma_list; pos = pos->next) {
        vma_t *v = container_of(pos, vma_t, list);
        if (v->vm_end <= v->vm_start)
            continue;                    /* zero-length node owns nothing */
        if (v->vm_start < top && v->vm_end > guard)
            return -EEXIST;
    }

    for (uint64_t va = guard; va < top; va += STACK_PAGE_BYTES) {
        uint64_t word = 0;
        int rc = x86_vmm_user_stack_slot(root, va, &word);
        if (rc != 0)
            return rc;                   /* -EEXIST huge leaf / -EINVAL chain */
        if (word != 0)
            return -EEXIST;              /* present leaf or stash */
    }
    return 0;
}

int x86_user_stack_install(mm_t *mm)
{
    if (!mm || !mm->pgdir)
        return -EINVAL;

    uint64_t base = mm->start_stack;
    if (base == 0 || (base & (STACK_PAGE_BYTES - 1)) != 0)
        return -EINVAL;
    if (base < STACK_PAGE_BYTES)              /* no room for the guard */
        return -EINVAL;
    if (base > UINT64_MAX - USER_PRODUCT_STACK_BYTES)
        return -EINVAL;

    uint64_t guard = base - STACK_PAGE_BYTES;
    uint64_t top = base + USER_PRODUCT_STACK_BYTES;

    int rc = x86_user_stack_precheck(mm, guard, top);
    if (rc != 0)
        return rc;

    /* One VMA node, allocated before the first data page so the rollback
     * never has to allocate.  It is published only after the last leaf. */
    vma_t *vma = (vma_t *)kmalloc(sizeof(vma_t));
    if (!vma)
        return -ENOMEM;
    memset(vma, 0, sizeof(*vma));
    list_init(&vma->list);
    vma->vm_start = base;
    vma->vm_end = top;
    vma->vm_flags = VMA_STACK | VMA_ANON | VMA_PROT_READ | VMA_PROT_WRITE;
    vma->vm_pgoff = 0;
    vma->vm_file = NULL;
    vma->vm_shared_backing = NULL;

    uint64_t *root = stack_root(mm);
    uint64_t installed = 0;

    for (uint64_t i = 0; i < USER_PRODUCT_STACK_PAGES; i++) {
        uint64_t va = base + i * STACK_PAGE_BYTES;
        uint64_t pa = alloc_4k_page();
        if (pa == 0) {
            rc = -ENOMEM;
            goto rollback;
        }
        memset((void *)Phy_To_Virt(pa), 0, STACK_PAGE_BYTES);

        if (x86_mm_map_4k(mm, root, pa, va, STACK_LEAF_FLAGS) != 0) {
            /* The leaf was never installed: this call still owns it. */
            free_4k_page(pa);
            rc = -ENOMEM;
            goto rollback;
        }
        installed++;
    }

    if (vm_area_insert_sorted(mm, vma) != 0) {
        rc = -EINVAL;
        goto rollback;
    }
    return 0;

rollback:
    /* Withdraw the installed prefix through the VM 1 contract: clear the
     * slot, then release the owned page exactly once.  Empty intermediate
     * tables stay for the outer root destructor. */
    for (uint64_t i = 0; i < installed; i++) {
        struct user_resident_leaf leaf = {0};
        if (x86_mm_resident_take(mm, root, base + i * STACK_PAGE_BYTES,
                                 NULL, &leaf, NULL) < 0)
            continue;
        if (leaf.state == USER_RESIDENT_ABSENT)
            continue;
        x86_user_resident_finish(&leaf);
    }
    kfree(vma);
    return rc;
}

/* One lookup per page: the page must belong to this mm's stack VMA and
 * be an exclusive present user RW/NX 4 KiB leaf. */
static int x86_user_stack_lookup(void *ctx, uint64_t page_va, uint64_t *pa_out)
{
    mm_t *mm = (mm_t *)ctx;
    if (!mm || !mm->pgdir || !pa_out)
        return -EFAULT;

    vma_t *vma = vm_area_lookup(mm, page_va);
    if (!vma || !(vma->vm_flags & VMA_STACK))
        return -EFAULT;

    uint64_t word = 0;
    if (x86_vmm_user_stack_slot(stack_root(mm), page_va, &word) != 0)
        return -EFAULT;                  /* huge leaf or broken chain */
    if (word == 0)
        return -EFAULT;                  /* absent */
    if ((word & STACK_LEAF_FLAGS) != STACK_LEAF_FLAGS)
        return -EFAULT;                  /* not user RW/NX */
    if (word & (PAGE_COW | PAGE_PROTNONE | PAGE_HUGE))
        return -EFAULT;                  /* shared or stashed */

    *pa_out = x86_pte_4k_pa(word);
    return 0;
}

int x86_user_stack_write(void *ctx, uint64_t dst, const void *src, size_t len)
{
    mm_t *mm = (mm_t *)ctx;
    if (!mm || !mm->pgdir)
        return -EFAULT;

    uint64_t base = mm->start_stack;
    if (base == 0 || base > UINT64_MAX - USER_PRODUCT_STACK_BYTES)
        return -EFAULT;

    return user_stack_write(base, base + USER_PRODUCT_STACK_BYTES,
                            dst, src, len, x86_user_stack_lookup, mm);
}
