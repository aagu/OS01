#ifndef _KERNEL_MEMORY_MM_RSS_H
#define _KERNEL_MEMORY_MM_RSS_H

/* Atomic resident RAM accounting helpers on mm_t (RSS 1).
 *
 * Requires a complete struct mm_struct (mm_t) with a uint64_t resident_bytes
 * field in scope before inclusion.  Header-only so both production kernels
 * and lightweight host-test fixtures share the exact same accounting logic.
 */

#include <stdbool.h>
#include <stdint.h>

static inline uint64_t mm_rss_bytes(const mm_t *mm)
{
    if (!mm)
        return 0;
    return __atomic_load_n(&mm->resident_bytes, __ATOMIC_RELAXED);
}

static inline void mm_rss_add(mm_t *mm, uint64_t bytes)
{
    if (!mm || bytes == 0)
        return;
    __atomic_add_fetch(&mm->resident_bytes, bytes, __ATOMIC_RELAXED);
}

static inline bool mm_rss_sub_checked(mm_t *mm, uint64_t bytes)
{
    if (!mm || bytes == 0)
        return true;
    uint64_t cur = __atomic_load_n(&mm->resident_bytes, __ATOMIC_RELAXED);
    for (;;) {
        if (cur < bytes)
            return false;
        if (__atomic_compare_exchange_n(&mm->resident_bytes, &cur,
                                        cur - bytes, true,
                                        __ATOMIC_RELAXED,
                                        __ATOMIC_RELAXED))
            return true;
    }
}

#endif /* _KERNEL_MEMORY_MM_RSS_H */
