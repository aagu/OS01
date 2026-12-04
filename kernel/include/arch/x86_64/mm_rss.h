#ifndef _ARCH_X86_64_MM_RSS_H
#define _ARCH_X86_64_MM_RSS_H

/* Thin mm_t-bound user-leaf primitives for x86_64 (RSS 1).
 *
 * Page tables remain the single source of truth on x86_64.  These thin
 * wrappers bind user-leaf installation and withdrawal directly to
 * mm->resident_bytes so call sites cannot drift from RSS accounting,
 * while leaving raw x86_vmm_map_4k / x86_user_resident_take intact for
 * kernel mappings and host-test mocks.
 */

#include <sched/task.h>
#include <memory/user_resident.h>
#include <memory/mm_rss.h>
#include <arch/x86_64/vmm.h>

static inline int x86_mm_map_4k(mm_t *mm, uint64_t *pgdir, uint64_t phys,
                                uint64_t virt, uint64_t flags)
{
    int rc = x86_vmm_map_4k(pgdir, phys, virt, flags);
    if (rc == 0 && mm)
        mm_rss_add(mm, USER_RESIDENT_SPAN_4K);
    return rc;
}

static inline int x86_mm_resident_take(mm_t *mm, uint64_t *root, uint64_t va,
                                       const struct vm_area_struct *vma,
                                       struct user_resident_leaf *out,
                                       uint64_t *old_word)
{
    int rc = x86_user_resident_take(root, va, vma, out, old_word);
    if (rc == 0 && mm && out) {
        uint64_t bytes = user_resident_leaf_rss_bytes(out);
        if (bytes != 0 && !mm_rss_sub_checked(mm, bytes))
            x86_user_resident_invariant("x86_mm_resident_take: rss underflow");
    }
    return rc;
}

#endif /* _ARCH_X86_64_MM_RSS_H */
