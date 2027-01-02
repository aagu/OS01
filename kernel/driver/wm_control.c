/* kernel/driver/wm_control.c — Bounded synchronous WM control transactions.
 *
 * Static 8-slot FIFO shared between /dev/wm/{resize,clipboard} and the
 * compositor's /dev/gfx0 ioctl loop.  Under g_wm_ctl.lock we only perform
 * bounded state transitions, memory copies of at most sizeof(wm_ctl_msg_t),
 * and wait-queue wakes — never allocation, sleeping, or user-memory access.
 */

#include <driver/wm_control.h>
#include <arch/irq.h>
#include <errno.h>
#include <fs/poll.h>
#include <list.h>
#include <memory/slab.h>
#include <memory/uaccess.h>
#include <sched/signal.h>
#include <sched/task.h>
#include <sched/thread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <arch/spinlock.h>
#include <sync/wait.h>
#include <time/clockevent.h>
#include <time/clocksource.h>
#include <time/timer.h>

#ifndef container_of
#define container_of(ptr, type, member) \
    ((type *)((char *)(ptr) - __builtin_offsetof(type, member)))
#endif

#define WM_CTL_SLOTS         8u
#define WM_CTL_TIMEOUT_NS    5000000000ULL /* 5 s */
#define WM_CTL_REVOKED_RING  16u

typedef enum {
    WM_CTL_SLOT_FREE = 0,
    WM_CTL_SLOT_QUEUED = 1,
    WM_CTL_SLOT_TAKEN = 2,
    WM_CTL_SLOT_DONE = 3,
} wm_ctl_slot_state_t;

typedef struct {
    wm_ctl_slot_state_t state;
    uint64_t            epoch;
    uint64_t            id;
    int                 result;     /* 0 if reply stored, else negative errno */
    wm_ctl_msg_t        msg;
    list_t              fifo_node;
    wait_queue_t        wq;
} wm_ctl_slot_t;

static struct {
    spinlock_T    lock;
    bool          initialized;
    bool          bound;
    const void   *view;
    int64_t       owner_pid;
    int64_t       owner_tgid;
    uint64_t      epoch;
    uint64_t      next_epoch;
    uint64_t      next_id;
    bool          has_inflight;
    uint64_t      inflight_epoch;
    uint64_t      inflight_id;
    list_t        fifo;
    list_t        poll_list;
    wm_ctl_slot_t slots[WM_CTL_SLOTS];
    const void   *revoked_views[WM_CTL_REVOKED_RING];
    uint32_t      revoked_next;
} g_wm_ctl;

static void wm_ctl_wake_poll_locked(void)
{
    list_t *pos = g_wm_ctl.poll_list.next;
    while (pos != &g_wm_ctl.poll_list) {
        list_t *next = pos->next;
        poll_wait_entry_t *e = container_of(pos, poll_wait_entry_t, node);
        if (e->poll_wq)
            wait_queue_wake_all(e->poll_wq);
        pos = next;
    }
}

static bool wm_ctl_is_revoked_locked(const void *view)
{
    for (uint32_t i = 0; i < WM_CTL_REVOKED_RING; i++) {
        if (g_wm_ctl.revoked_views[i] == view)
            return true;
    }
    return false;
}

static void wm_ctl_record_revoked_locked(const void *view)
{
    if (!view || wm_ctl_is_revoked_locked(view))
        return;
    g_wm_ctl.revoked_views[g_wm_ctl.revoked_next % WM_CTL_REVOKED_RING] = view;
    g_wm_ctl.revoked_next++;
}

static bool wm_ctl_is_valid_op(uint32_t op)
{
    return op >= WM_CTL_GET_SIZE && op <= WM_CTL_CLEAR_CLIP;
}

static bool wm_ctl_is_allowed_reply_errno(int32_t status)
{
    switch (status) {
    case 0:
    case -ENOENT:
    case -EOPNOTSUPP:
    case -EBUSY:
    case -EINVAL:
    case -ERANGE:
    case -EPIPE:
    case -EIO:
    case -EAGAIN:
        return true;
    default:
        return false;
    }
}

static bool wm_ctl_bytes_zero(const uint8_t *buf, size_t start, size_t end)
{
    for (size_t i = start; i < end; i++) {
        if (buf[i] != 0)
            return false;
    }
    return true;
}

static bool wm_ctl_validate_request(const wm_ctl_msg_t *msg)
{
    if (!msg || !wm_ctl_is_valid_op(msg->op))
        return false;
    if (msg->status != 0 || msg->reserved != 0)
        return false;

    switch (msg->op) {
    case WM_CTL_SET_SIZE:
        if (msg->len > WM_CTL_SIZE_MAX)
            return false;
        break;
    case WM_CTL_SET_CLIP:
        if (msg->len > WM_CTL_CLIP_MAX)
            return false;
        break;
    case WM_CTL_GET_SIZE:
    case WM_CTL_GET_CLIP:
    case WM_CTL_CLEAR_CLIP:
        if (msg->len != 0)
            return false;
        break;
    default:
        return false;
    }

    return wm_ctl_bytes_zero(msg->data, msg->len, WM_CTL_CLIP_MAX);
}

static bool wm_ctl_validate_reply(const wm_ctl_msg_t *rep)
{
    if (!rep || !wm_ctl_is_valid_op(rep->op))
        return false;
    if (rep->reserved != 0)
        return false;
    if (!wm_ctl_is_allowed_reply_errno(rep->status))
        return false;

    if (rep->status != 0) {
        if (rep->len != 0)
            return false;
        return wm_ctl_bytes_zero(rep->data, 0, WM_CTL_CLIP_MAX);
    }

    switch (rep->op) {
    case WM_CTL_GET_SIZE:
        if (rep->len == 0 || rep->len > WM_CTL_SIZE_MAX)
            return false;
        break;
    case WM_CTL_GET_CLIP:
        if (rep->len > WM_CTL_CLIP_MAX)
            return false;
        break;
    case WM_CTL_SET_SIZE:
    case WM_CTL_SET_CLIP:
    case WM_CTL_CLEAR_CLIP:
        if (rep->len != 0)
            return false;
        break;
    default:
        return false;
    }

    return wm_ctl_bytes_zero(rep->data, rep->len, WM_CTL_CLIP_MAX);
}

static void wm_ctl_timer_cb(void *data)
{
    wait_queue_t *wq = (wait_queue_t *)data;
    if (wq)
        wait_queue_wake_all(wq);
}

static wm_ctl_slot_t *wm_ctl_alloc_slot_locked(void)
{
    for (uint32_t i = 0; i < WM_CTL_SLOTS; i++) {
        if (g_wm_ctl.slots[i].state == WM_CTL_SLOT_FREE)
            return &g_wm_ctl.slots[i];
    }
    return NULL;
}

static void wm_ctl_cancel_slot_locked(wm_ctl_slot_t *slot, int err)
{
    if (slot->state == WM_CTL_SLOT_QUEUED) {
        list_del_init(&slot->fifo_node);
    } else if (slot->state == WM_CTL_SLOT_TAKEN) {
        if (g_wm_ctl.has_inflight &&
            g_wm_ctl.inflight_epoch == slot->epoch &&
            g_wm_ctl.inflight_id == slot->id) {
            g_wm_ctl.has_inflight = false;
            g_wm_ctl.inflight_epoch = 0;
            g_wm_ctl.inflight_id = 0;
            if (!list_is_empty(&g_wm_ctl.fifo))
                wm_ctl_wake_poll_locked();
        }
    } else {
        return;
    }

    slot->result = err;
    slot->state = WM_CTL_SLOT_DONE;
    wait_queue_wake_all(&slot->wq);
}

static bool wm_ctl_is_owner_locked(const void *view)
{
    if (!g_wm_ctl.bound || g_wm_ctl.view != view || !current)
        return false;
    return current->pid == g_wm_ctl.owner_pid &&
           task_tgid(current) == g_wm_ctl.owner_tgid;
}

static void wm_ctl_ensure_init(void)
{
    if (!g_wm_ctl.initialized)
        wm_ctl_init();
}

void wm_ctl_init(void)
{
    memset(&g_wm_ctl, 0, sizeof(g_wm_ctl));
    spin_init(&g_wm_ctl.lock);
    list_init(&g_wm_ctl.fifo);
    list_init(&g_wm_ctl.poll_list);
    g_wm_ctl.next_epoch = 1;
    g_wm_ctl.next_id = 1;
    for (uint32_t i = 0; i < WM_CTL_SLOTS; i++) {
        g_wm_ctl.slots[i].state = WM_CTL_SLOT_FREE;
        list_init(&g_wm_ctl.slots[i].fifo_node);
        wait_queue_init(&g_wm_ctl.slots[i].wq);
    }
    g_wm_ctl.initialized = true;
}

uint64_t wm_ctl_epoch(void)
{
    wm_ctl_ensure_init();
    uint64_t flags = spin_lock_irqsave(&g_wm_ctl.lock);
    uint64_t epoch = g_wm_ctl.bound ? g_wm_ctl.epoch : 0;
    spin_unlock_irqrestore(&g_wm_ctl.lock, flags);
    return epoch;
}

int wm_ctl_bind(const void *view)
{
    if (!view || !current)
        return -EINVAL;
    wm_ctl_ensure_init();

    uint64_t flags = spin_lock_irqsave(&g_wm_ctl.lock);
    if (g_wm_ctl.bound) {
        spin_unlock_irqrestore(&g_wm_ctl.lock, flags);
        return -EBUSY;
    }
    if (g_wm_ctl.next_epoch == 0) {
        spin_unlock_irqrestore(&g_wm_ctl.lock, flags);
        return -EOVERFLOW;
    }

    uint64_t ep = g_wm_ctl.next_epoch++;
    g_wm_ctl.bound = true;
    g_wm_ctl.view = view;
    g_wm_ctl.owner_pid = current->pid;
    g_wm_ctl.owner_tgid = task_tgid(current);
    g_wm_ctl.epoch = ep;
    g_wm_ctl.has_inflight = false;
    g_wm_ctl.inflight_epoch = 0;
    g_wm_ctl.inflight_id = 0;
    spin_unlock_irqrestore(&g_wm_ctl.lock, flags);
    return 0;
}

static void wm_ctl_revoke_locked(const void *view)
{
    if (!g_wm_ctl.bound || g_wm_ctl.view != view)
        return;

    uint64_t dead_epoch = g_wm_ctl.epoch;
    g_wm_ctl.bound = false;
    g_wm_ctl.view = NULL;
    g_wm_ctl.owner_pid = 0;
    g_wm_ctl.owner_tgid = 0;
    g_wm_ctl.epoch = 0;
    g_wm_ctl.has_inflight = false;
    g_wm_ctl.inflight_epoch = 0;
    g_wm_ctl.inflight_id = 0;
    wm_ctl_record_revoked_locked(view);

    for (uint32_t i = 0; i < WM_CTL_SLOTS; i++) {
        wm_ctl_slot_t *s = &g_wm_ctl.slots[i];
        if ((s->state == WM_CTL_SLOT_QUEUED || s->state == WM_CTL_SLOT_TAKEN) &&
            s->epoch == dead_epoch) {
            wm_ctl_cancel_slot_locked(s, -ENODEV);
        }
    }
    wm_ctl_wake_poll_locked();
}

int wm_ctl_unbind(const void *view)
{
    if (!view || !current)
        return -EINVAL;
    wm_ctl_ensure_init();

    uint64_t flags = spin_lock_irqsave(&g_wm_ctl.lock);
    if (!g_wm_ctl.bound || g_wm_ctl.view != view) {
        spin_unlock_irqrestore(&g_wm_ctl.lock, flags);
        return 0;
    }
    if (!wm_ctl_is_owner_locked(view)) {
        spin_unlock_irqrestore(&g_wm_ctl.lock, flags);
        return -EACCES;
    }
    wm_ctl_revoke_locked(view);
    spin_unlock_irqrestore(&g_wm_ctl.lock, flags);
    return 0;
}

void wm_ctl_revoke(const void *view)
{
    if (!view || !g_wm_ctl.initialized)
        return;

    uint64_t flags = spin_lock_irqsave(&g_wm_ctl.lock);
    wm_ctl_revoke_locked(view);
    spin_unlock_irqrestore(&g_wm_ctl.lock, flags);
}

int wm_ctl_submit(wm_ctl_msg_t *msg)
{
    if (!msg || !current)
        return -EINVAL;
    wm_ctl_ensure_init();

    if (!wm_ctl_validate_request(msg))
        return -EINVAL;

    uint64_t flags = spin_lock_irqsave(&g_wm_ctl.lock);
    if (!g_wm_ctl.bound || msg->epoch == 0 || msg->epoch != g_wm_ctl.epoch) {
        spin_unlock_irqrestore(&g_wm_ctl.lock, flags);
        return -ENODEV;
    }
    if (task_tgid(current) == g_wm_ctl.owner_tgid) {
        spin_unlock_irqrestore(&g_wm_ctl.lock, flags);
        return -EDEADLK;
    }
    if (g_wm_ctl.next_id == 0) {
        spin_unlock_irqrestore(&g_wm_ctl.lock, flags);
        return -EOVERFLOW;
    }

    wm_ctl_slot_t *slot = wm_ctl_alloc_slot_locked();
    if (!slot) {
        spin_unlock_irqrestore(&g_wm_ctl.lock, flags);
        return -EAGAIN;
    }

    uint64_t id = g_wm_ctl.next_id++;
    slot->state = WM_CTL_SLOT_QUEUED;
    slot->epoch = msg->epoch;
    slot->id = id;
    slot->result = 0;
    memcpy(&slot->msg, msg, sizeof(*msg));
    slot->msg.id = id;
    slot->msg.status = 0;
    slot->msg.reserved = 0;
    list_add_to_before(&g_wm_ctl.fifo, &slot->fifo_node);
    if (!g_wm_ctl.has_inflight)
        wm_ctl_wake_poll_locked();
    spin_unlock_irqrestore(&g_wm_ctl.lock, flags);

    const uint64_t tick_ns = 1000000000ULL / OS01_TICK_HZ;
    uint64_t start_ns = clocksource_read_ns();
    uint64_t deadline_ns = (WM_CTL_TIMEOUT_NS > UINT64_MAX - start_ns)
                               ? UINT64_MAX
                               : (start_ns + WM_CTL_TIMEOUT_NS);

    int rc = 0;
    for (;;) {
        uint64_t now_ns = clocksource_read_ns();
        uint64_t rem_ns = (now_ns < deadline_ns) ? (deadline_ns - now_ns) : 0;
        uint64_t ticks = (rem_ns + tick_ns - 1ULL) / tick_ns;
        if (ticks == 0)
            ticks = 1ULL;

        timer_t tmr;
        init_timer(&tmr, wm_ctl_timer_cb, &slot->wq, ticks);
        wait_queue_arm(&slot->wq);

        flags = spin_lock_irqsave(&g_wm_ctl.lock);
        if (slot->state == WM_CTL_SLOT_DONE) {
            spin_unlock_irqrestore(&g_wm_ctl.lock, flags);
            wait_queue_disarm_wq(&slot->wq);
            break;
        }
        if (signal_wait_should_abort(current)) {
            wm_ctl_cancel_slot_locked(slot, -EINTR);
            spin_unlock_irqrestore(&g_wm_ctl.lock, flags);
            wait_queue_disarm_wq(&slot->wq);
            break;
        }
        if (now_ns >= deadline_ns) {
            wm_ctl_cancel_slot_locked(slot, -ETIMEDOUT);
            spin_unlock_irqrestore(&g_wm_ctl.lock, flags);
            wait_queue_disarm_wq(&slot->wq);
            break;
        }
        spin_unlock_irqrestore(&g_wm_ctl.lock, flags);

        add_timer(&tmr);
        schedule();
        arch_local_irq_enable();
        del_timer_sync(&tmr);
        wait_queue_disarm_wq(&slot->wq);

        flags = spin_lock_irqsave(&g_wm_ctl.lock);
        if (slot->state == WM_CTL_SLOT_DONE) {
            spin_unlock_irqrestore(&g_wm_ctl.lock, flags);
            break;
        }
        if (signal_wait_should_abort(current)) {
            wm_ctl_cancel_slot_locked(slot, -EINTR);
            spin_unlock_irqrestore(&g_wm_ctl.lock, flags);
            break;
        }
        now_ns = clocksource_read_ns();
        if (now_ns >= deadline_ns) {
            wm_ctl_cancel_slot_locked(slot, -ETIMEDOUT);
            spin_unlock_irqrestore(&g_wm_ctl.lock, flags);
            break;
        }
        spin_unlock_irqrestore(&g_wm_ctl.lock, flags);
    }

    flags = spin_lock_irqsave(&g_wm_ctl.lock);
    rc = slot->result;
    if (rc == 0)
        memcpy(msg, &slot->msg, sizeof(*msg));
    memset(&slot->msg, 0, sizeof(slot->msg));
    slot->epoch = 0;
    slot->id = 0;
    slot->result = 0;
    slot->state = WM_CTL_SLOT_FREE;
    spin_unlock_irqrestore(&g_wm_ctl.lock, flags);
    return rc;
}

int wm_ctl_take(const void *view, void *user)
{
    if (!view || !current)
        return -EINVAL;
    wm_ctl_ensure_init();

    if (!syscall_check_user_range((uint64_t)(uintptr_t)user, sizeof(wm_ctl_msg_t), true))
        return -EFAULT;
    if (uaccess_prefault((uint64_t)(uintptr_t)user, sizeof(wm_ctl_msg_t), true) != 0)
        return -EFAULT;

    wm_ctl_msg_t *stage = kmalloc(sizeof(*stage));
    if (!stage)
        return -ENOMEM;

    uint64_t taken_epoch = 0;
    uint64_t taken_id = 0;

    uint64_t flags = spin_lock_irqsave(&g_wm_ctl.lock);
    if (!wm_ctl_is_owner_locked(view)) {
        spin_unlock_irqrestore(&g_wm_ctl.lock, flags);
        kfree(stage);
        return -EACCES;
    }
    if (g_wm_ctl.has_inflight) {
        spin_unlock_irqrestore(&g_wm_ctl.lock, flags);
        kfree(stage);
        return -EAGAIN;
    }
    if (list_is_empty(&g_wm_ctl.fifo)) {
        spin_unlock_irqrestore(&g_wm_ctl.lock, flags);
        kfree(stage);
        return -EAGAIN;
    }

    list_t *node = g_wm_ctl.fifo.next;
    wm_ctl_slot_t *slot = container_of(node, wm_ctl_slot_t, fifo_node);
    list_del_init(&slot->fifo_node);
    slot->state = WM_CTL_SLOT_TAKEN;
    taken_epoch = slot->epoch;
    taken_id = slot->id;
    g_wm_ctl.has_inflight = true;
    g_wm_ctl.inflight_epoch = taken_epoch;
    g_wm_ctl.inflight_id = taken_id;
    memcpy(stage, &slot->msg, sizeof(*stage));
    spin_unlock_irqrestore(&g_wm_ctl.lock, flags);

    ssize_t copy_rc = copy_to_user_ft(user, stage, sizeof(*stage));
    kfree(stage);

    flags = spin_lock_irqsave(&g_wm_ctl.lock);
    bool still_current = wm_ctl_is_owner_locked(view) &&
                         g_wm_ctl.epoch == taken_epoch &&
                         g_wm_ctl.has_inflight &&
                         g_wm_ctl.inflight_epoch == taken_epoch &&
                         g_wm_ctl.inflight_id == taken_id;
    if (!still_current) {
        spin_unlock_irqrestore(&g_wm_ctl.lock, flags);
        return -ESTALE;
    }
    if (copy_rc != (ssize_t)sizeof(*stage)) {
        for (uint32_t i = 0; i < WM_CTL_SLOTS; i++) {
            wm_ctl_slot_t *s = &g_wm_ctl.slots[i];
            if (s->state == WM_CTL_SLOT_TAKEN &&
                s->epoch == taken_epoch &&
                s->id == taken_id) {
                wm_ctl_cancel_slot_locked(s, -EFAULT);
                break;
            }
        }
        spin_unlock_irqrestore(&g_wm_ctl.lock, flags);
        return -EFAULT;
    }
    spin_unlock_irqrestore(&g_wm_ctl.lock, flags);
    return 0;
}

int wm_ctl_reply(const void *view, const void *user)
{
    if (!view || !current)
        return -EINVAL;
    wm_ctl_ensure_init();

    if (!syscall_check_user_range((uint64_t)(uintptr_t)user, sizeof(wm_ctl_msg_t), false))
        return -EFAULT;
    if (uaccess_prefault((uint64_t)(uintptr_t)user, sizeof(wm_ctl_msg_t), false) != 0)
        return -EFAULT;

    uint64_t flags = spin_lock_irqsave(&g_wm_ctl.lock);
    if (!wm_ctl_is_owner_locked(view)) {
        spin_unlock_irqrestore(&g_wm_ctl.lock, flags);
        return -EACCES;
    }
    spin_unlock_irqrestore(&g_wm_ctl.lock, flags);

    wm_ctl_msg_t *rep = kmalloc(sizeof(*rep));
    if (!rep)
        return -ENOMEM;

    ssize_t copy_rc = copy_from_user_ft(rep, user, sizeof(*rep));
    if (copy_rc != (ssize_t)sizeof(*rep)) {
        kfree(rep);
        return -EFAULT;
    }

    if (!wm_ctl_validate_reply(rep)) {
        kfree(rep);
        return -EINVAL;
    }

    flags = spin_lock_irqsave(&g_wm_ctl.lock);
    if (!wm_ctl_is_owner_locked(view)) {
        spin_unlock_irqrestore(&g_wm_ctl.lock, flags);
        kfree(rep);
        return -EACCES;
    }
    if (rep->epoch != g_wm_ctl.epoch ||
        !g_wm_ctl.has_inflight ||
        rep->id != g_wm_ctl.inflight_id ||
        rep->epoch != g_wm_ctl.inflight_epoch) {
        spin_unlock_irqrestore(&g_wm_ctl.lock, flags);
        kfree(rep);
        return -ESTALE;
    }

    wm_ctl_slot_t *target = NULL;
    for (uint32_t i = 0; i < WM_CTL_SLOTS; i++) {
        wm_ctl_slot_t *s = &g_wm_ctl.slots[i];
        if (s->state == WM_CTL_SLOT_TAKEN &&
            s->epoch == rep->epoch &&
            s->id == rep->id) {
            target = s;
            break;
        }
    }
    if (!target) {
        spin_unlock_irqrestore(&g_wm_ctl.lock, flags);
        kfree(rep);
        return -ESTALE;
    }
    if (rep->op != target->msg.op) {
        spin_unlock_irqrestore(&g_wm_ctl.lock, flags);
        kfree(rep);
        return -EINVAL;
    }

    g_wm_ctl.has_inflight = false;
    g_wm_ctl.inflight_epoch = 0;
    g_wm_ctl.inflight_id = 0;
    memcpy(&target->msg, rep, sizeof(*rep));
    target->result = 0;
    target->state = WM_CTL_SLOT_DONE;
    wait_queue_wake_all(&target->wq);
    if (!list_is_empty(&g_wm_ctl.fifo))
        wm_ctl_wake_poll_locked();
    spin_unlock_irqrestore(&g_wm_ctl.lock, flags);

    kfree(rep);
    return 0;
}

uint32_t wm_ctl_poll(const void *view, uint32_t requested, struct poll_table *pt)
{
    (void)requested;
    if (!view || !g_wm_ctl.initialized)
        return 0;

    uint64_t flags = spin_lock_irqsave(&g_wm_ctl.lock);
    if (g_wm_ctl.bound && g_wm_ctl.view == view) {
        if (!g_wm_ctl.has_inflight && !list_is_empty(&g_wm_ctl.fifo)) {
            spin_unlock_irqrestore(&g_wm_ctl.lock, flags);
            return POLLIN | POLLRDNORM;
        }
        if (pt)
            poll_wait(pt, &g_wm_ctl.poll_list, &g_wm_ctl.lock);
        spin_unlock_irqrestore(&g_wm_ctl.lock, flags);
        return 0;
    }
    bool revoked = wm_ctl_is_revoked_locked(view);
    spin_unlock_irqrestore(&g_wm_ctl.lock, flags);
    return revoked ? POLLHUP : 0;
}

#ifndef OS01_HOST_TEST
#include <log/log.h>
#include <fs/devfs.h>
#include <fs/file.h>
#include <sync/mutex.h>

#ifndef O_ACCMODE
#define O_ACCMODE 3
#endif
#ifndef O_RDONLY
#define O_RDONLY 0
#endif
#ifndef O_WRONLY
#define O_WRONLY 1
#endif
#ifndef O_RDWR
#define O_RDWR 2
#endif

typedef enum {
    WM_CTL_NODE_RESIZE    = 0,
    WM_CTL_NODE_CLIPBOARD = 1,
} wm_ctl_node_kind_t;

typedef struct wm_ctl_file {
    wm_ctl_node_kind_t kind;
    uint64_t           epoch;
    bool               snapshot_valid;
    uint32_t           snapshot_len;
    uint32_t           cursor;
    uint8_t            snapshot[WM_CTL_CLIP_MAX];
} wm_ctl_file_t;

static int wm_ctl_copy_from_user_checked(void *dst, const void *src, size_t len)
{
    if (!syscall_check_user_range((uint64_t)(uintptr_t)src, len, false))
        return -EFAULT;
    if (uaccess_prefault((uint64_t)(uintptr_t)src, len, false) != 0)
        return -EFAULT;
    return copy_from_user_ft(dst, src, len) == (ssize_t)len ? 0 : -EFAULT;
}

static int wm_ctl_copy_to_user_checked(void *dst, const void *src, size_t len)
{
    if (!syscall_check_user_range((uint64_t)(uintptr_t)dst, len, true))
        return -EFAULT;
    if (uaccess_prefault((uint64_t)(uintptr_t)dst, len, true) != 0)
        return -EFAULT;
    return copy_to_user_ft(dst, src, len) == (ssize_t)len ? 0 : -EFAULT;
}

static int64_t wm_ctl_file_read(file_t *f, void *buf, uint64_t size)
{
    if (!f || !f->dev_private)
        return -EINVAL;
    int acc = f->flags & O_ACCMODE;
    if (acc == O_WRONLY)
        return -EBADF;

    wm_ctl_file_t *cf = (wm_ctl_file_t *)f->dev_private;
    if (cf->epoch == 0 || cf->epoch != wm_ctl_epoch())
        return -ENODEV;
    if (size == 0)
        return 0;
    if (!buf)
        return -EFAULT;

    bool nonblock = (f->flags & O_NONBLOCK) != 0;
    if (nonblock) {
        if (!mutex_trylock(&f->pos_lock))
            return -EAGAIN;
    } else {
        mutex_lock(&f->pos_lock);
    }

    if (cf->epoch != wm_ctl_epoch()) {
        mutex_unlock(&f->pos_lock);
        return -ENODEV;
    }

    if (!cf->snapshot_valid) {
        if (nonblock) {
            mutex_unlock(&f->pos_lock);
            return -EAGAIN;
        }
        wm_ctl_msg_t *msg = kmalloc(sizeof(*msg));
        if (!msg) {
            mutex_unlock(&f->pos_lock);
            return -ENOMEM;
        }
        memset(msg, 0, sizeof(*msg));
        msg->epoch = cf->epoch;
        msg->op = (cf->kind == WM_CTL_NODE_RESIZE) ? WM_CTL_GET_SIZE : WM_CTL_GET_CLIP;
        int rc = wm_ctl_submit(msg);
        if (rc < 0) {
            kfree(msg);
            mutex_unlock(&f->pos_lock);
            return rc;
        }
        if (msg->status != 0) {
            rc = msg->status;
            kfree(msg);
            mutex_unlock(&f->pos_lock);
            return rc;
        }
        uint32_t max_len = (cf->kind == WM_CTL_NODE_RESIZE) ? WM_CTL_SIZE_MAX : WM_CTL_CLIP_MAX;
        if (msg->len > max_len) {
            kfree(msg);
            mutex_unlock(&f->pos_lock);
            return -EIO;
        }
        if (msg->len > 0)
            memcpy(cf->snapshot, msg->data, msg->len);
        cf->snapshot_len = msg->len;
        cf->cursor = 0;
        cf->snapshot_valid = true;
        kfree(msg);
    }

    uint32_t avail = (cf->cursor <= cf->snapshot_len) ? (cf->snapshot_len - cf->cursor) : 0;
    size_t to_copy = (size < avail) ? (size_t)size : (size_t)avail;
    if (to_copy == 0) {
        mutex_unlock(&f->pos_lock);
        return 0;
    }

    if (wm_ctl_copy_to_user_checked(buf, cf->snapshot + cf->cursor, to_copy) != 0) {
        mutex_unlock(&f->pos_lock);
        return -EFAULT;
    }

    cf->cursor += (uint32_t)to_copy;
    mutex_unlock(&f->pos_lock);
    return (int64_t)to_copy;
}

static int64_t wm_ctl_file_write(file_t *f, const void *buf, uint64_t size)
{
    if (!f || !f->dev_private)
        return -EINVAL;
    int acc = f->flags & O_ACCMODE;
    if (acc == O_RDONLY)
        return -EBADF;

    wm_ctl_file_t *cf = (wm_ctl_file_t *)f->dev_private;
    if (cf->epoch == 0 || cf->epoch != wm_ctl_epoch())
        return -ENODEV;
    if (size == 0)
        return 0;
    if (!buf)
        return -EFAULT;

    uint32_t max_len = (cf->kind == WM_CTL_NODE_RESIZE) ? WM_CTL_SIZE_MAX : WM_CTL_CLIP_MAX;
    if (size > max_len)
        return -E2BIG;
    if ((f->flags & O_NONBLOCK) != 0)
        return -EAGAIN;

    wm_ctl_msg_t *msg = kmalloc(sizeof(*msg));
    if (!msg)
        return -ENOMEM;
    memset(msg, 0, sizeof(*msg));
    msg->epoch = cf->epoch;
    msg->op = (cf->kind == WM_CTL_NODE_RESIZE) ? WM_CTL_SET_SIZE : WM_CTL_SET_CLIP;
    msg->len = (uint32_t)size;
    if (wm_ctl_copy_from_user_checked(msg->data, buf, (size_t)size) != 0) {
        kfree(msg);
        return -EFAULT;
    }

    int rc = wm_ctl_submit(msg);
    if (rc < 0) {
        kfree(msg);
        return rc;
    }
    rc = msg->status;
    kfree(msg);
    return (rc < 0) ? rc : (int64_t)size;
}

static int64_t wm_ctl_file_ioctl(file_t *f, int cmd, void *arg)
{
    (void)arg;
    if (!f || !f->dev_private)
        return -EINVAL;
    wm_ctl_file_t *cf = (wm_ctl_file_t *)f->dev_private;
    if ((uint32_t)cmd != WM_CTL_CLEAR || cf->kind != WM_CTL_NODE_CLIPBOARD)
        return -ENOTTY;
    if ((f->flags & O_ACCMODE) == O_RDONLY)
        return -EBADF;
    if (cf->epoch == 0 || cf->epoch != wm_ctl_epoch())
        return -ENODEV;
    if ((f->flags & O_NONBLOCK) != 0)
        return -EAGAIN;

    wm_ctl_msg_t *msg = kmalloc(sizeof(*msg));
    if (!msg)
        return -ENOMEM;
    memset(msg, 0, sizeof(*msg));
    msg->epoch = cf->epoch;
    msg->op = WM_CTL_CLEAR_CLIP;
    int rc = wm_ctl_submit(msg);
    if (rc < 0) {
        kfree(msg);
        return rc;
    }
    rc = msg->status;
    kfree(msg);
    return rc;
}

static uint32_t wm_ctl_file_poll(file_t *f, uint32_t requested, poll_table_t *pt)
{
    (void)requested;
    (void)pt;
    if (!f || !f->dev_private)
        return POLLNVAL;
    wm_ctl_file_t *cf = (wm_ctl_file_t *)f->dev_private;
    if (cf->epoch == 0 || cf->epoch != wm_ctl_epoch())
        return POLLHUP;
    int acc = f->flags & O_ACCMODE;
    uint32_t mask = 0;
    if (acc == O_RDONLY || acc == O_RDWR)
        mask |= POLLIN | POLLRDNORM;
    if (acc == O_WRONLY || acc == O_RDWR)
        mask |= POLLOUT | POLLWRNORM;
    return mask;
}

static const file_ops_t wm_ctl_file_ops = {
    .read  = wm_ctl_file_read,
    .write = wm_ctl_file_write,
    .ioctl = wm_ctl_file_ioctl,
    .poll  = wm_ctl_file_poll,
};

static bool g_wm_ctl_published = false;

bool wm_ctl_is_file(const struct file *f)
{
    return f && f->f_ops == &wm_ctl_file_ops;
}

static int wm_ctl_open_common(wm_ctl_node_kind_t kind, int flags, file_t **out_file)
{
    if (!out_file)
        return -EINVAL;
    int acc = flags & O_ACCMODE;
    if (acc != O_RDONLY && acc != O_WRONLY && acc != O_RDWR)
        return -EINVAL;
    if (flags & O_APPEND)
        return -EINVAL;
    if (!g_wm_ctl_published)
        return -ENODEV;

    uint64_t ep = wm_ctl_epoch();
    if (ep == 0)
        return -ENODEV;

    file_t *f = file_alloc();
    if (!f)
        return -ENOMEM;
    wm_ctl_file_t *cf = kmalloc(sizeof(*cf));
    if (!cf) {
        file_free(f);
        return -ENOMEM;
    }
    memset(cf, 0, sizeof(*cf));
    cf->kind = kind;
    cf->epoch = ep;

    f->type = FD_DEV;
    f->f_ops = &wm_ctl_file_ops;
    f->dev_private = cf;
    f->flags = flags;
    *out_file = f;
    return 0;
}

static int wm_ctl_open_resize(const char *path, int flags, file_t **out_file)
{
    (void)path;
    return wm_ctl_open_common(WM_CTL_NODE_RESIZE, flags, out_file);
}

static int wm_ctl_open_clipboard(const char *path, int flags, file_t **out_file)
{
    (void)path;
    return wm_ctl_open_common(WM_CTL_NODE_CLIPBOARD, flags, out_file);
}

static void wm_ctl_release_file(file_t *f)
{
    if (!f || !f->dev_private)
        return;
    kfree(f->dev_private);
    f->dev_private = NULL;
}

static const struct devfs_ops wm_ctl_resize_ops = {
    .open_flags   = wm_ctl_open_resize,
    .release_file = wm_ctl_release_file,
};

static const struct devfs_ops wm_ctl_clipboard_ops = {
    .open_flags   = wm_ctl_open_clipboard,
    .release_file = wm_ctl_release_file,
};

int wm_ctl_publish(void)
{
    if (g_wm_ctl_published)
        return 0;
    int rc = devfs_register_path("wm/resize", NULL, &wm_ctl_resize_ops);
    if (rc < 0) {
        log_err("wm_ctl: failed to register /dev/wm/resize (%d)\n", rc);
        return rc;
    }
    rc = devfs_register_path("wm/clipboard", NULL, &wm_ctl_clipboard_ops);
    if (rc < 0) {
        log_err("wm_ctl: failed to register /dev/wm/clipboard (%d)\n", rc);
        devfs_unregister_path("wm/resize");
        return rc;
    }
    g_wm_ctl_published = true;
    return 0;
}
#endif /* !OS01_HOST_TEST */
