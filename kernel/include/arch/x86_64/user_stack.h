#ifndef _ARCH_X86_64_USER_STACK_H
#define _ARCH_X86_64_USER_STACK_H

/*
 * x86_64 user-stack construction (User VM 3 Task 2).
 *
 * The product stack is one private anonymous RW/NX VMA of
 * USER_PRODUCT_STACK_BYTES committed eagerly as 512 resident 4 KiB
 * leaves, with a single unmapped 4 KiB guard page directly below it.
 * Both entry points run on an UNPUBLISHED root the caller owns
 * exclusively; nothing here may touch an already-published mm.
 *
 * The checked slot probe (x86_vmm_user_stack_slot) lives with the page
 * tables in <arch/x86_64/vmm.h>.
 */

#include <stddef.h>
#include <stdint.h>

#include <memory/vma.h>   /* mm_t */

/*
 * Installs the stack for mm: validates [start_stack - 4 KiB,
 * start_stack + 2 MiB) against existing VMAs, leaves, stashes and legal
 * huge leaves, then allocates, zero-fills and maps one user RW/NX 4 KiB
 * leaf per page and publishes exactly one VMA_STACK node LAST.
 *
 * Returns 0 on success, -EEXIST on any conflict, -EINVAL on an invalid
 * range or a broken ancestor chain, and -ENOMEM for the VMA node, a
 * data page or an intermediate table.  On failure every page this call
 * installed is withdrawn and returned exactly once (VM 1 take/finish),
 * the never-installed page is freed directly, and empty intermediate
 * tables stay for the outer root destructor.
 */
int x86_user_stack_install(mm_t *mm);

/*
 * Bounded startup-frame writer: ctx is the mm_t whose stack VMA is
 * being filled.  Every page is checked to be an exclusive present user
 * RW/NX leaf of that VMA before its PA reaches the shared writer.
 * Returns 0, or -EFAULT for an out-of-range destination or a leaf that
 * fails validation.
 */
int x86_user_stack_write(void *ctx, uint64_t dst, const void *src, size_t len);

#endif /* _ARCH_X86_64_USER_STACK_H */
