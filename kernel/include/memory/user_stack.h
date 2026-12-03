#ifndef _KERNEL_MEMORY_USER_STACK_H
#define _KERNEL_MEMORY_USER_STACK_H

/*
 * Shared product user-stack capacity and the bounded per-page writer
 * (User VM 3 Task 1).
 *
 * Both ports commit the product stack eagerly as 4 KiB leaves inside one
 * private anonymous RW/NX VMA of USER_PRODUCT_STACK_BYTES, with a single
 * unmapped 4 KiB guard page directly below it.  Startup frames reach those
 * leaves only through user_stack_write(): it range-checks [base, end) with
 * subtraction, splits the request at page boundaries and asks the
 * architecture-owned lookup for EACH page's own physical address, so no
 * physical adjacency between consecutive stack pages is ever assumed.
 *
 * This header carries no page-table implementation detail — no PTE bits,
 * no root (CR3 / TTBR0) type.  The lookup callback is owned by the port
 * (x86 VMM checked walker / aarch64 checked resident query).
 */

#include <stddef.h>
#include <stdint.h>

/* Product stack: 2 MiB committed as 512 eager 4 KiB leaves.  The VMA
 * type of that range is VMA_STACK in <memory/vma.h>. */
#define USER_PRODUCT_STACK_BYTES UINT64_C(0x200000)
#define USER_PRODUCT_STACK_PAGES 512u

_Static_assert(USER_PRODUCT_STACK_BYTES ==
               (uint64_t)USER_PRODUCT_STACK_PAGES * 4096u,
               "product stack capacity must equal 512 x 4 KiB");

/*
 * Answers "which physical page backs this stack page VA".  Returns 0 and
 * that page's own base address, or a negative errno when the VA is not a
 * validated resident stack leaf.
 */
typedef int (*user_stack_lookup_fn)(void *ctx, uint64_t page_va,
                                    uint64_t *pa_out);

/*
 * Copies len bytes from src to [dst, dst + len) inside the stack range
 * [base, end).
 *
 * Returns 0 on success.  Returns -EFAULT before the first lookup when the
 * range is invalid (dst below base, above end, or len larger than what is
 * left of the range), and -EFAULT when a lookup refuses a page.  A
 * zero-length write never calls lookup.  When a later page fails, the
 * bytes already written to earlier pages stay written: the caller owns
 * destroying the unpublished image.
 */
int user_stack_write(uint64_t base, uint64_t end, uint64_t dst,
                     const void *src, size_t len,
                     user_stack_lookup_fn lookup, void *ctx);

#endif /* _KERNEL_MEMORY_USER_STACK_H */
