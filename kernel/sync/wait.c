#include <sync/wait.h>
#include <arch/irq.h>
#include <kernel.h>
#include <percpu/percpu.h>
#include <sync/conc_point.h>

#ifdef CONFIG_KERNEL_LOCKDEP
void __wait_queue_init_impl(wait_queue_t *wq)
{
    list_init(&wq->head);
    raw_spin_init(&wq->lock);
}
#else
void wait_queue_init(wait_queue_t *wq)
{
    list_init(&wq->head);
    spin_init(&wq->lock);
}
#endif

// Shared core for wait_queue_sleep.  Lifts the
// "enqueue-under-lock + state=INTERRUPTIBLE" so it can be paired
// with an explicit schedule() and disarm by callers (like
// do_poll_core) that need an arm-then-recheck-then-schedule
// handshake.  No public API change for wait_queue_sleep's callers.
static inline void wait_queue_lock_and_enqueue(wait_queue_t *wq)
{
    uint64_t flags = spin_lock_irqsave(&wq->lock);
    list_add_to_before(&wq->head, &current->io_wait_node);
    current->state = TASK_INTERRUPTIBLE;  // set before unlock (SMP: prevents lost-wakeup)
    spin_unlock_irqrestore(&wq->lock, flags);
}

void wait_queue_arm(wait_queue_t *wq)
{
    wait_queue_lock_and_enqueue(wq);
}

void wait_queue_sleep(wait_queue_t *wq)
{
    lockdep_check_may_sleep(__FILE__, (uint32_t)__LINE__);

    // Enqueue + re-check pattern: grab lock, add self,
    // release, then set INTERRUPTIBLE and schedule.
    // The double-check of the caller's condition happens
    // OUTSIDE this function (same as tty_read does after
    // schedule() returns).
    wait_queue_lock_and_enqueue(wq);
    CONC_SCHED_POINT("wq_post_arm_pre_sched");

    schedule();
    arch_local_irq_enable();

    // Clean up if we were woken by something other than
    // wait_queue_wake_one (signal, etc.).  The normal path
    // already did list_del_init on our node.
    wait_queue_disarm_wq(wq);
}

void wait_queue_disarm(void)
{
    if (!list_is_empty(&current->io_wait_node))
        list_del_init(&current->io_wait_node);
    current->state = TASK_RUNNING;
}

void wait_queue_disarm_wq(wait_queue_t *wq)
{
    if (!wq) {
        wait_queue_disarm();
        return;
    }
    uint64_t flags = spin_lock_irqsave(&wq->lock);
    if (!list_is_empty(&current->io_wait_node))
        list_del_init(&current->io_wait_node);
    current->state = TASK_RUNNING;
    spin_unlock_irqrestore(&wq->lock, flags);
}

void wait_queue_wake_one(wait_queue_t *wq)
{
    uint64_t flags = spin_lock_irqsave(&wq->lock);
    if (!list_is_empty(&wq->head)) {
        list_t *node = wq->head.next;
        list_del_init(node);
        task_t *t = container_of(node, task_t, io_wait_node);
        task_wake(t);
    }
    spin_unlock_irqrestore(&wq->lock, flags);
}

void wait_queue_wake_all(wait_queue_t *wq)
{
    uint64_t flags = spin_lock_irqsave(&wq->lock);
    while (!list_is_empty(&wq->head)) {
        list_t *node = wq->head.next;
        list_del_init(node);
        task_t *t = container_of(node, task_t, io_wait_node);
        task_wake(t);
    }
    spin_unlock_irqrestore(&wq->lock, flags);
}
