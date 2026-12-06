#include <sync/futex.h>
#include <arch/irq.h>
#include <arch/mmu.h>         // arch_user_va_to_phys
#include <kernel.h>           // container_of
#include <sched/task.h>       // task_t, current
#include <sync/wait.h>        // wait_queue_t
#include <memory/memory.h>    // Phy_To_Virt
#include <memory/uaccess.h>   // syscall_check_user_range, uaccess_addr_is_user
#include <uapi/futex.h>
#include <list.h>
#include <errno.h>

#define FUTEX_BUCKETS 64

struct futex_bucket {
    spinlock_T lock;
    wait_queue_t wq;
};

static struct futex_bucket futex_buckets[FUTEX_BUCKETS];

void futex_init(void)
{
    for (int i = 0; i < FUTEX_BUCKETS; i++) {
        spin_init(&futex_buckets[i].lock);
        wait_queue_init(&futex_buckets[i].wq);
    }
}

static struct futex_bucket *futex_hash(void *pgd, const int *uaddr)
{
    uint64_t key = (uint64_t)pgd ^ ((uint64_t)uaddr >> 12);
    return &futex_buckets[key & (FUTEX_BUCKETS - 1)];
}

int do_futex_wait(int *uaddr, int val)
{
    uint64_t va = (uint64_t)uaddr;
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

    struct futex_bucket *bucket = futex_hash(self->mm->pgdir, uaddr);
    uint64_t flags = spin_lock_irqsave(&bucket->lock);

    // 3. Read *uaddr via kernel direct mapping under the bucket lock.
    void *kaddr = (void *)((uintptr_t)Phy_To_Virt(page_phys) + (va & 0xFFFULL));
    int futex_val = *(volatile int *)kaddr;
    if (futex_val != val) {
        spin_unlock_irqrestore(&bucket->lock, flags);
        return -EAGAIN;
    }

    // 4. Block: add to wq, set INTERRUPTIBLE (under bucket lock), then unlock + schedule.
    list_add_to_before(&bucket->wq.head, &self->io_wait_node);
    self->state = TASK_INTERRUPTIBLE;
    spin_unlock_irqrestore(&bucket->lock, flags);

    schedule();
    arch_local_irq_enable();

    // 5. Cleanup on return.
    if (!list_is_empty(&self->io_wait_node)) {
        uint64_t f2 = spin_lock_irqsave(&bucket->lock);
        list_del_init(&self->io_wait_node);
        spin_unlock_irqrestore(&bucket->lock, f2);
    }
    self->state = TASK_RUNNING;

    if (__atomic_load_n(&self->signal, __ATOMIC_ACQUIRE))
        return -EINTR;

    return 0;
}

int do_futex_wake(int *uaddr, int val)
{
    task_t *self = current;
    if (!self || !self->mm || !self->mm->pgdir)
        return -EFAULT;
    if (!uaccess_addr_is_user((uint64_t)uaddr))
        return -EFAULT;

    struct futex_bucket *bucket = futex_hash(self->mm->pgdir, uaddr);
    uint64_t flags = spin_lock_irqsave(&bucket->lock);

    int woken = 0;
    while (woken < val && !list_is_empty(&bucket->wq.head)) {
        list_t *node = bucket->wq.head.next;
        list_del_init(node);
        task_t *t = container_of(node, task_t, io_wait_node);
        task_wake(t);
        woken++;
    }

    spin_unlock_irqrestore(&bucket->lock, flags);
    return woken;
}
