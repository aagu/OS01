/* kernel/memory/user_stack.c — arch-neutral bounded user-stack writer.
 *
 * Startup frames are written straight into the resident 4 KiB leaves of a
 * not-yet-published stack VMA.  The writer owns no page-table knowledge:
 * the architecture supplies one lookup that answers "which physical page
 * backs this stack VA" for a single page, and the writer copies at most
 * the bytes left in that page per iteration.  Physical adjacency between
 * consecutive stack pages is never assumed, and no whole-stack scratch
 * buffer or PA table exists.
 */

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <memory/memory.h>
#include <memory/pmm.h>
#include <memory/user_stack.h>

#define USER_STACK_PAGE_SIZE ((uint64_t)PAGE_4K_SIZE)
#define USER_STACK_PAGE_MASK ((uint64_t)PAGE_4K_MASK)

int user_stack_write(uint64_t base, uint64_t end, uint64_t dst,
                     const void *src, size_t len,
                     user_stack_lookup_fn lookup, void *ctx)
{
    /* Range check by subtraction: dst + len may wrap, end - dst cannot. */
    if (dst < base || dst > end)
        return -EFAULT;
    if ((uint64_t)len > end - dst)
        return -EFAULT;

    /* An empty write is a no-op — it never consults the backend. */
    if (len == 0)
        return 0;

    if (!lookup || !src)
        return -EFAULT;

    const uint8_t *from = (const uint8_t *)src;

    while (len > 0) {
        uint64_t page_va = dst & USER_STACK_PAGE_MASK;
        uint64_t page_pa = 0;

        /* One lookup per page: the backend validates the stack VMA and
         * the leaf, and returns that page's own base address only. */
        if (lookup(ctx, page_va, &page_pa) != 0)
            return -EFAULT;
        if ((page_pa & (USER_STACK_PAGE_SIZE - 1ULL)) != 0)
            return -EFAULT;

        uint64_t page_off = dst - page_va;
        size_t chunk = (size_t)(USER_STACK_PAGE_SIZE - page_off);
        if (chunk > len)
            chunk = len;

        memcpy((uint8_t *)Phy_To_Virt(page_pa) + page_off, from, chunk);

        dst += chunk;   /* cannot wrap: chunk <= len <= end - dst */
        from += chunk;
        len -= chunk;
    }

    return 0;
}
