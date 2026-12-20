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
    if (mode == CONTEXT_RETURN_SIGNAL_ONLY) {
        if (frame->cs & 3)
            arch_do_signal_delivery(frame);
        return;
    }

    while (__atomic_load_n(&current->signal, __ATOMIC_ACQUIRE) != 0) {
        if (!arch_do_signal_delivery(frame))
            break;
    }
}
