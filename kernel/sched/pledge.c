#include <sched/pledge.h>
#include <sched/thread.h>
#include <uapi/pledge.h>
#include <uapi/syscall.h>
#include <errno.h>
#include <stddef.h>

#ifdef OS01_HOST_TEST
/*
 * Under OS01_HOST_TEST, arch_current_task() falls back to masking RSP when
 * host_test_current is NULL, which would dereference an invalid stack-derived
 * address in tests that do not mount a fake task_t. Read the weak symbol
 * directly and treat NULL / undefined as unrestricted.
 */
extern task_t *host_test_current __attribute__((weak));

static inline task_t *pledge_current_task(void)
{
    task_t **slot = &host_test_current;
    return slot ? *slot : NULL;
}
#else
static inline task_t *pledge_current_task(void)
{
    return current;
}
#endif

uint64_t task_pledge_get_deny_mask(const task_t *tsk)
{
    if (!tsk)
        return 0;
    thread_group_t *tg = __atomic_load_n(&tsk->tg, __ATOMIC_ACQUIRE);
    if (tg)
        return __atomic_load_n(&tg->pledge_deny_mask, __ATOMIC_ACQUIRE);
    return __atomic_load_n(&tsk->pledge_deny_mask, __ATOMIC_ACQUIRE);
}

void task_pledge_inherit(task_t *child, const task_t *parent)
{
    if (!child)
        return;
    uint64_t mask = task_pledge_get_deny_mask(parent);
    __atomic_store_n(&child->pledge_deny_mask, mask, __ATOMIC_RELEASE);
}

int task_pledge_narrow(task_t *tsk, uint64_t allow_mask, uint64_t flags)
{
    if (!tsk)
        return -ESRCH;
    if (flags != 0 || (allow_mask & ~OS01_PLEDGE_ALL) != 0)
        return -EINVAL;

    uint64_t drop_mask = OS01_PLEDGE_ALL & ~allow_mask;
    thread_group_t *tg = __atomic_load_n(&tsk->tg, __ATOMIC_ACQUIRE);
    uint64_t *slot = tg ? &tg->pledge_deny_mask : &tsk->pledge_deny_mask;

    uint64_t cur = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
    for (;;) {
        if ((allow_mask & cur) != 0)
            return -EPERM;
        uint64_t next = cur | drop_mask;
        if (next == cur)
            return 0;
        if (__atomic_compare_exchange_n(slot, &cur, next, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            return 0;
    }
}

bool syscall_pledge_mask_allows(uint64_t deny_mask, uint64_t nr)
{
    if (deny_mask != 0 && nr == SYS_clock_settime)
        return false;
    if (deny_mask & OS01_PLEDGE_PATH_OPEN) {
        if (nr == SYS_open || nr == SYS_openat ||
            nr == SYS_mount || nr == SYS_umount2)
            return false;
    }
    return true;
}

bool syscall_pledge_allowed(uint64_t nr)
{
    task_t *tsk = pledge_current_task();
    if (!tsk || (tsk->flags & PF_KTHREAD))
        return true;
    return syscall_pledge_mask_allows(task_pledge_get_deny_mask(tsk), nr);
}
