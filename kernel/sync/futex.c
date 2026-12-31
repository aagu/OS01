#include <sync/futex.h>
#include <sync/conc_point.h>
#include <sync/lockdep.h>
#include <arch/irq.h>
#include <arch/mmu.h>         // arch_user_va_to_phys
#include <kernel.h>           // container_of
#include <sched/task.h>       // task_t, current
#include <time/timer.h>       // init_timer, add_timer, del_timer_sync
#include <time/clockevent.h>  // OS01_TICK_HZ
#include <memory/memory.h>    // Phy_To_Virt
#include <memory/uaccess.h>   // syscall_check_user_range, uaccess_addr_is_user
#include <uapi/futex.h>
#include <list.h>
#include <trace/event.h>
#include <errno.h>
#include <stdbool.h>

#define FUTEX_BUCKETS 64

struct futex_bucket {
    spinlock_T lock;
    list_t head;
};

struct futex_waiter {
    list_t node;
    task_t *task;
    mm_t *mm;
    uint64_t uaddr;
    struct futex_bucket *bucket;
    int woken;
    int timed_out;
};

static struct futex_bucket futex_buckets[FUTEX_BUCKETS];

void futex_init(void)
{
    for (int i = 0; i < FUTEX_BUCKETS; i++) {
        spin_init(&futex_buckets[i].lock);
        list_init(&futex_buckets[i].head);
    }
}

static struct futex_bucket *futex_hash(mm_t *mm, uint64_t va)
{
    uint64_t key = (uint64_t)(uintptr_t)mm ^ (va >> 2) ^ (va >> 12);
    return &futex_buckets[key & (FUTEX_BUCKETS - 1)];
}

static uint64_t futex_ns_to_ticks_ceil(uint64_t ns)
{
    if (ns == 0)
        return 0;
    const uint64_t tick_ns = 1000000000ULL / OS01_TICK_HZ;
    uint64_t ticks = ns / tick_ns;
    if ((ns % tick_ns) != 0)
        ticks++;
    return ticks ? ticks : 1ULL;
}

static void futex_timeout_cb(void *data)
{
    struct futex_waiter *w = (struct futex_waiter *)data;
    struct futex_bucket *bucket = w->bucket;
    uint64_t flags = spin_lock_irqsave(&bucket->lock);
    if (!list_is_empty(&w->node)) {
        list_del_init(&w->node);
        w->timed_out = 1;
        task_wake(w->task);
    }
    spin_unlock_irqrestore(&bucket->lock, flags);
}

static int futex_wait_internal(int *uaddr, int val, uint64_t timeout_ns, bool has_timeout)
{
    ASSERT_CAN_SLEEP();

    uint64_t va = (uint64_t)(uintptr_t)uaddr;
    if ((va & 3ULL) != 0)
        return -EFAULT;

    task_t *self = current;
    if (!self || !self->mm || !self->mm->pgdir)
        return -EFAULT;

    // 1. Validate address (range, perms) BEFORE acquiring the bucket lock.
    if (!syscall_check_user_range(va, 4, true))
        return -EFAULT;

    // 2. Translate user page to physical address via arch-specific walker
    //    BEFORE acquiring the bucket spinlock (aarch64 vm_edit_begin
    //    acquires mm->lock).
    uint64_t page_phys = arch_user_va_to_phys(self->mm, va & ~0xFFFULL);
    if (!page_phys)
        return -EFAULT;

    CONC_SCHED_POINT("futex_pre_bucket_lock");
    struct futex_bucket *bucket = futex_hash(self->mm, va);
    uint64_t flags = spin_lock_irqsave(&bucket->lock);

    // 3. Read *uaddr via kernel direct mapping under the bucket lock.
    void *kaddr = (void *)((uintptr_t)Phy_To_Virt(page_phys) + (va & 0xFFFULL));
    int futex_val = *(volatile int *)kaddr;
    if (futex_val != val) {
        spin_unlock_irqrestore(&bucket->lock, flags);
        return -EAGAIN;
    }

    if (has_timeout && timeout_ns == 0) {
        spin_unlock_irqrestore(&bucket->lock, flags);
        return -ETIMEDOUT;
    }

    struct futex_waiter waiter;
    list_init(&waiter.node);
    waiter.task = self;
    waiter.mm = self->mm;
    waiter.uaddr = va;
    waiter.bucket = bucket;
    waiter.woken = 0;
    waiter.timed_out = 0;

    // 4. Block: add exact-address waiter, set INTERRUPTIBLE under bucket lock.
    list_add_to_before(&bucket->head, &waiter.node);
    self->state = TASK_INTERRUPTIBLE;
    event_trace_emit(EVENT_FUTEX_WAIT, (uint64_t)self->pid, has_timeout ? 1u : 0u);
    spin_unlock_irqrestore(&bucket->lock, flags);

    struct timer tmr;
    if (has_timeout) {
        uint64_t ticks = futex_ns_to_ticks_ceil(timeout_ns);
        init_timer(&tmr, futex_timeout_cb, &waiter, ticks);
        add_timer(&tmr);
    }

    CONC_SCHED_POINT("futex_post_unlock_pre_sched");
    schedule();
    arch_local_irq_enable();

    // 5. Disarm timeout timer synchronously BEFORE stack waiter leaves scope.
    if (has_timeout)
        del_timer_sync(&tmr);

    uint64_t f2 = spin_lock_irqsave(&bucket->lock);
    if (!list_is_empty(&waiter.node))
        list_del_init(&waiter.node);
    int woken = waiter.woken;
    int timed_out = waiter.timed_out;
    spin_unlock_irqrestore(&bucket->lock, f2);

    self->state = TASK_RUNNING;

    if (woken)
        return 0;
    if (timed_out)
        return -ETIMEDOUT;
    if (__atomic_load_n(&self->signal, __ATOMIC_ACQUIRE))
        return -EINTR;
    return 0;
}

int do_futex_wait(int *uaddr, int val)
{
    return futex_wait_internal(uaddr, val, 0, false);
}

int do_futex_wait_timeout(int *uaddr, int val, uint64_t timeout_ns)
{
    return futex_wait_internal(uaddr, val, timeout_ns, true);
}

int do_futex_wake(int *uaddr, int val)
{
    if (val <= 0)
        return 0;

    task_t *self = current;
    if (!self || !self->mm || !self->mm->pgdir)
        return -EFAULT;

    uint64_t va = (uint64_t)(uintptr_t)uaddr;
    if ((va & 3ULL) != 0)
        return -EFAULT;
    if (!uaccess_addr_is_user(va))
        return -EFAULT;

    struct futex_bucket *bucket = futex_hash(self->mm, va);
    uint64_t flags = spin_lock_irqsave(&bucket->lock);

    int woken = 0;
    list_t *node = bucket->head.next;
    while (woken < val && node != &bucket->head) {
        list_t *next = node->next;
        struct futex_waiter *w = container_of(node, struct futex_waiter, node);
        if (w->mm == self->mm && w->uaddr == va) {
            list_del_init(&w->node);
            w->woken = 1;
            CONC_SCHED_POINT("futex_pre_wake_task");
            task_wake(w->task);
            woken++;
        }
        node = next;
    }

    event_trace_emit(EVENT_FUTEX_WAKE, (uint64_t)self->pid, (uint64_t)(uint32_t)woken);
    spin_unlock_irqrestore(&bucket->lock, flags);
    return woken;
}
