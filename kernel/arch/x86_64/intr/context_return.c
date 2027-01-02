#include <arch/context.h>
#include <arch/x86_64/regs.h>
#include <arch/x86_64/trap.h>
#include <intr/softirq.h>
#include <percpu/percpu.h>
#include <sched/task.h>

void arch_context_run_deferred_work(void)
{
    if (__atomic_load_n(&softirq_status, __ATOMIC_ACQUIRE) != 0)
        do_softirq();
}

bool arch_context_reschedule_return(struct pt_regs *frame)
{
    (void)frame;
    /* Only the rq_lock-protected pick in schedule() consumes the request. */
    if (__atomic_load_n(&this_cpu()->need_resched, __ATOMIC_ACQUIRE))
        schedule();
    return true;
}

void arch_context_deliver_return_signals(struct pt_regs *frame,
                                         enum context_return_mode mode)
{
    (void)mode;
    /* Deliver at most one user signal frame per return-to-user (matching
     * aarch64 and Linux): stacking multiple frames in a single return would
     * execute handlers in LIFO (reverse priority) order.  Subsequent pending
     * signals are delivered cleanly on return from sigreturn. */
    if (frame && (frame->cs & 3))
        (void)arch_do_signal_delivery(frame);
}
