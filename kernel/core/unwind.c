/* kernel/core/unwind.c — shared exception frame walk
 *
 * Frame-chain traversal extracted from core/trace.c so both architectures
 * share one set of traversal invariants.  Output stays with the caller:
 * the visit callback decides what to print and may reject frames (e.g.
 * addresses outside kernel text) to stop the walk.
 */
#include <core/unwind.h>

/* Same checks as the pre-extraction trace walker: power-of-two frame
 * alignment, FP inside [max(stack_low, sp), stack_high) and room for a
 * whole frame inside the trusted stack window without wrapping. */
static bool fp_in_range(const struct unwind_cursor *cursor, uintptr_t fp)
{
    if (cursor->frame_align == 0 || (cursor->frame_align & (cursor->frame_align - 1u)) != 0) {
        return false;
    }
    if ((fp & (cursor->frame_align - 1u)) != 0) {
        return false;
    }
    if ((fp & (sizeof(uintptr_t) - 1u)) != 0) {
        return false;
    }
    if (fp < cursor->stack_low || fp < cursor->sp) {
        return false;
    }
    if (fp >= cursor->stack_high) {
        return false;
    }
    if (fp > UINTPTR_MAX - sizeof(struct unwind_frame)) {
        return false;
    }
    if ((cursor->stack_high - fp) < sizeof(struct unwind_frame)) {
        return false;
    }
    return true;
}

__attribute__((no_stack_protector))
void unwind_walk(const struct unwind_cursor *cursor, unsigned int depth,
                 bool (*visit)(unsigned int level, uintptr_t display_pc,
                               uintptr_t query_pc))
{
    if (!cursor || !visit || depth < 1u) {
        return;
    }
    if (cursor->stack_low >= cursor->stack_high) {
        return;
    }
    if (cursor->sp < cursor->stack_low || cursor->sp >= cursor->stack_high) {
        return;
    }

    uintptr_t fp = cursor->fp;
    for (unsigned int level = 1; level < depth; level++) {
        if (!fp_in_range(cursor, fp)) {
            return;
        }

        struct unwind_frame frame;
        if (!arch_unwind_read_frame(fp, &frame)) {
            return;
        }

        uintptr_t query_pc = 0;
        if (!arch_unwind_return_query_pc(frame.return_pc, &query_pc)) {
            return;
        }
        if (!visit(level, frame.return_pc, query_pc)) {
            return;
        }

        if (frame.next_fp == 0) {
            return;
        }
        if (fp > UINTPTR_MAX - sizeof(struct unwind_frame) ||
            frame.next_fp < fp + sizeof(struct unwind_frame)) {
            return;
        }
        fp = frame.next_fp;
    }
}
