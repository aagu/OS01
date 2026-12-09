/* kernel/include/core/unwind.h — shared exception frame walk */
#ifndef _KERNEL_CORE_UNWIND_H
#define _KERNEL_CORE_UNWIND_H

#include <arch/unwind.h>
#include <stdbool.h>
#include <stdint.h>

/* Walk the exception frame chain starting at the cursor's FP, invoking
 * visit for each validated caller frame starting at level 1 (level 0 is
 * the faulting PC, owned by the caller).  depth counts frame 0.  The
 * walker owns the origin/stack-range checks, frame-readability checks,
 * the architectural frame read, the return-address query conversion and
 * the next-FP validation (must be strictly beyond the current frame).
 * visit(level, display_pc, query_pc) receives the raw return address and
 * the architecture-normalised symbol-query address; returning false
 * stops the walk.  Safe to call from exception context: no locks, no
 * allocation and no_stack_protector. */
void unwind_walk(const struct unwind_cursor *cursor, unsigned int depth,
                 bool (*visit)(unsigned int level, uintptr_t display_pc,
                               uintptr_t query_pc));

#endif /* _KERNEL_CORE_UNWIND_H */
