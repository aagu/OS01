// kernel/net/sys_arch.c — lwIP OS adaptation layer for OS01
//
// lwIP expects sys_arch to provide:
//   - Semaphores (sys_sem_new, sys_sem_signal, sys_sem_free)
//   - Mailboxes  (sys_mbox_new, sys_mbox_post, sys_mbox_fetch, sys_mbox_free)
//   - Threads    (sys_thread_new)
//   - Protection (sys_arch_protect, sys_arch_unprotect)
//   - Time       (sys_now)
//
// lwIP 2.2.0 API: functions take sys_sem_t*/sys_mbox_t* (pointer to handle).
// We allocate structs via kmalloc and store pointers in *sem/*mbox.

#include "lwip/sys.h"       // SYS_ARCH_TIMEOUT, SYS_MBOX_EMPTY, err_t
#include <arch/spinlock.h>
#include <arch/irq.h>
#include <sync/wait.h>
#include <sched/task.h>
#include <sched/signal.h>
#include <percpu/percpu.h>
#include <memory/slab.h>      // kmalloc, kfree
#include <time/timer.h>     // jiffies
#include <string.h>           // strdup
#include <ipc/mbox.h>         // sys_mbox_wake prototype
#include <net/net.h>          // struct net_wake_stats
#include <errno.h>            // for errno extern

// Kernel-side errno — the kernel doesn't have per-thread errno but
// libk functions pulled in by our code reference it.
int errno;

// ── Timeout support for mbox_fetch ──────────────────────────────

// ═══════════════════════════════════════════════════════════════
//  Semaphores — spinlock + counter + wait_queue
// ═══════════════════════════════════════════════════════════════

typedef struct {
    int           count;
    spinlock_T    lock;
    wait_queue_t  wq;
} os_sem_t;

err_t sys_sem_new(sys_sem_t *sem, u8_t count)
{
    os_sem_t *s = (os_sem_t *)kmalloc(sizeof(os_sem_t));
    if (!s) return ERR_MEM;
    s->count = (int)count;
    spin_init(&s->lock);
    wait_queue_init(&s->wq);
    *sem = (sys_sem_t)s;
    return ERR_OK;
}

void sys_sem_signal(sys_sem_t *sem)
{
    if (!sem || !*sem) return;
    os_sem_t *s = (os_sem_t *)*sem;
    uint64_t flags = spin_lock_irqsave(&s->lock);
    s->count++;
    spin_unlock_irqrestore(&s->lock, flags);
    wait_queue_wake_one(&s->wq);
}

u32_t sys_arch_sem_wait(sys_sem_t *sem, u32_t timeout)
{
    if (!sem || !*sem) return SYS_ARCH_TIMEOUT;
    os_sem_t *s = (os_sem_t *)*sem;

    u32_t deadline = 0;
    if (timeout && timeout != (u32_t)-1) {
        deadline = (u32_t)(jiffies * 10) + timeout;
    }

    for (;;) {
        uint64_t flags = spin_lock_irqsave(&s->lock);
        if (s->count > 0) {
            s->count--;
            spin_unlock_irqrestore(&s->lock, flags);
            return 0;
        }
        spin_unlock_irqrestore(&s->lock, flags);

        // Check timeout (busy-poll at 10ms granularity)
        if (timeout > 0 && timeout != (u32_t)-1) {
            u32_t now = (u32_t)(jiffies * 10);
            if (now >= deadline)
                return SYS_ARCH_TIMEOUT;
        }

        // Lost-wakeup-safe sleep (same rationale as mbox_fetch):
        // enqueue while holding s->lock so sys_sem_signal's count++
        // serializes with our enqueue and its wake_one always sees us.
        {
            uint64_t _f = spin_lock_irqsave(&s->lock);
            if (s->count > 0) { spin_unlock_irqrestore(&s->lock, _f); continue; }
            uint64_t _wf = spin_lock_irqsave(&s->wq.lock);
            list_add_to_before(&s->wq.head, &current->io_wait_node);
            current->state = TASK_INTERRUPTIBLE;
            spin_unlock_irqrestore(&s->wq.lock, _wf);
            spin_unlock_irqrestore(&s->lock, _f);

            schedule();
            arch_local_irq_enable();

            if (!list_is_empty(&current->io_wait_node))
                list_del_init(&current->io_wait_node);
            current->state = TASK_RUNNING;
        }
    }
}

void sys_sem_free(sys_sem_t *sem)
{
    if (!sem || !*sem) return;
    os_sem_t *s = (os_sem_t *)*sem;
    *sem = 0;
    kfree(s);
}

// ═══════════════════════════════════════════════════════════════
//  Mailboxes — ring buffer (64 slots) + wait_queue
// ═══════════════════════════════════════════════════════════════

#define MBOX_SIZE 64

typedef struct {
    void         *queue[MBOX_SIZE];
    int           head;
    int           tail;
    int           count;
    spinlock_T    lock;
    wait_queue_t  wq;
    wait_queue_t  not_full_wq;
    volatile int  idle_wakeup;   // lost-wakeup guard for the idle timer
} os_mbox_t;

// ── Interrupt-driven RX wake ─────────────────────────────────
// tcpip_thread blocks in sys_arch_mbox_fetch on the lwIP mbox.
// The NIC IRQ handler only acknowledges RX and requests a persistent
// sys_mbox_wake().  The tcpip thread re-runs net_poll_rx() and drains
// the two-stage buffer — no message needs to be posted (a sentinel
// would flood the mbox).
/* tcpip_init() creates the core mailbox before it starts tcpip_thread.
 * Keep that mailbox permanently registered: application/netconn waits also
 * call sys_arch_mbox_fetch(), so a "currently fetching mailbox" global is
 * inherently racy and can make the NIC IRQ wake an unrelated socket waiter.
 */
static os_mbox_t *g_tcpip_mbox = NULL;

#define MBOX_WAKE_IRQ   (1 << 0)
#define MBOX_WAKE_TIMER (1 << 1)

static uint64_t g_net_irq_wakes;
static uint64_t g_net_timer_wakes;
static uint64_t g_net_irq_rx_frames;
static uint64_t g_net_timer_rx_frames;

void net_wake_stats_get(struct net_wake_stats *out)
{
    if (!out)
        return;
    out->irq_wakes       = __atomic_load_n(&g_net_irq_wakes, __ATOMIC_RELAXED);
    out->timer_wakes     = __atomic_load_n(&g_net_timer_wakes, __ATOMIC_RELAXED);
    out->irq_rx_frames   = __atomic_load_n(&g_net_irq_rx_frames, __ATOMIC_RELAXED);
    out->timer_rx_frames = __atomic_load_n(&g_net_timer_rx_frames, __ATOMIC_RELAXED);
}

static void tcpip_poll_and_attribute_rx(os_mbox_t *mb, int *wake_hint)
{
    uint64_t flags = spin_lock_irqsave(&mb->lock);
    int reason = *wake_hint | mb->idle_wakeup;
    mb->idle_wakeup = 0;
    spin_unlock_irqrestore(&mb->lock, flags);
    *wake_hint = 0;

    extern unsigned net_poll_rx_count(void) __attribute__((weak));
    unsigned rx = 0;
    if (net_poll_rx_count) {
        rx = net_poll_rx_count();
    } else {
        extern void net_poll_rx(void);
        net_poll_rx();
    }
    if (rx > 0) {
        if (reason & MBOX_WAKE_IRQ)
            __atomic_fetch_add(&g_net_irq_rx_frames, rx, __ATOMIC_RELAXED);
        else if (reason & MBOX_WAKE_TIMER)
            __atomic_fetch_add(&g_net_timer_rx_frames, rx, __ATOMIC_RELAXED);
    }
}

/* Delegate target for kernel/ipc/mbox.c::sys_mbox_wake().  The actual
 * implementation lives here because g_tcpip_mbox and os_mbox_t are
 * private to this translation unit (ARCH-9 Task 9 plan: source/header
 * symmetry keeps ipc/mbox.h ↔ kernel/ipc/mbox.c, but the lwIP OS-layer
 * mailbox struct stays encapsulated in sys_arch.c).  The delegation is
 * one-way: kernel/ipc/mbox.c calls this; sys_arch.c does not call
 * back into ipc/. */
void sys_arch_mbox_set_idle_and_wake(void)
{
    os_mbox_t *mb = g_tcpip_mbox;
    if (!mb) return;
    __atomic_fetch_add(&g_net_irq_wakes, 1, __ATOMIC_RELAXED);
    uint64_t flags = spin_lock_irqsave(&mb->lock);
    mb->idle_wakeup |= MBOX_WAKE_IRQ;
    spin_unlock_irqrestore(&mb->lock, flags);
    wait_queue_wake_one(&mb->wq);
}

err_t sys_mbox_new(sys_mbox_t *mbox, int size)
{
    (void)size;
    os_mbox_t *mb = (os_mbox_t *)kmalloc(sizeof(os_mbox_t));
    if (!mb) return ERR_MEM;
    mb->head = 0;
    mb->tail = 0;
    mb->count = 0;
    mb->idle_wakeup = 0;
    spin_init(&mb->lock);
    wait_queue_init(&mb->wq);
    wait_queue_init(&mb->not_full_wq);
    if (!g_tcpip_mbox)
        g_tcpip_mbox = mb;
    *mbox = (sys_mbox_t)mb;
    return ERR_OK;
}

void sys_mbox_post(sys_mbox_t *mbox, void *msg)
{
    if (!mbox || !*mbox) return;
    os_mbox_t *mb = (os_mbox_t *)*mbox;

    for (;;) {
        uint64_t flags = spin_lock_irqsave(&mb->lock);
        if (mb->count < MBOX_SIZE) {
            mb->queue[mb->head] = msg;
            mb->head = (mb->head + 1) % MBOX_SIZE;
            mb->count++;
            spin_unlock_irqrestore(&mb->lock, flags);
            break;
        }

        uint64_t wf = spin_lock_irqsave(&mb->not_full_wq.lock);
        if (mb->count >= MBOX_SIZE) {
            list_add_to_before(&mb->not_full_wq.head, &current->io_wait_node);
            current->state = TASK_INTERRUPTIBLE;
        }
        spin_unlock_irqrestore(&mb->not_full_wq.lock, wf);
        spin_unlock_irqrestore(&mb->lock, flags);

        if (!list_is_empty(&current->io_wait_node)) {
            schedule();
            arch_local_irq_enable();
            if (!list_is_empty(&current->io_wait_node))
                list_del_init(&current->io_wait_node);
            current->state = TASK_RUNNING;
        }
    }

    wait_queue_wake_one(&mb->wq);
}

// ── Periodic wakeup for mbox_fetch ────────────────────────────
// lwIP's tcpip_thread must periodically wake to process buffered
// RX packets (e1000 / virtio RX polling runs only in its context).
// A periodic timer posts a sentinel; sys_arch_mbox_fetch consumes it
// internally and re-enters the wait loop.  The sentinel MUST NOT be
// NULL — tcpip_thread asserts on NULL ("invalid message").
#define MBOX_IDLE_WAKEUP_JIFFIES  5   // 50ms (1 jiffy = 10ms)
#define MBOX_SENTINEL             ((void *)0x1)

typedef struct {
    os_mbox_t *mb;
    volatile int cancelled;
} mbox_idle_ctx_t;
/* mbox_idle_ctx_t no longer used: the idle-timer callback now takes
   the mailbox pointer directly (see mbox_idle_callback).  Kept only
   as documentation of the old stack-ctx design. */

static void mbox_idle_callback(void *data)
{
    // data is the mailbox pointer itself — NOT a stack-allocated ctx.
    // The old code passed &ictx (a stack local in mbox_fetch); when the
    // timer fired right as mbox_fetch returned (message arrived), the
    // callback dereferenced a dangling stack pointer (use-after-free),
    // woke the WRONG wait queue, and tcpip_thread slept forever — RX
    // buffers accumulated in rxq, RDH caught up to RDT and the NIC
    // stopped receiving.  Waking the mailbox's queue is harmless even
    // if the fetcher already left (wq empty -> no-op).
    os_mbox_t *mb = (os_mbox_t *)data;
    // Lost-wakeup-safe wake: set the flag BEFORE waking so a fetcher
    // that is between its count-check and its wait-queue enqueue
    // cannot miss this tick.  It checks idle_wakeup under mb->lock
    // before sleeping and, if set, clears it and loops instead of
    // blocking.  (A bare wait_queue_wake_one has a race: if the timer
    // fires just before the fetcher enqueues, the wake is lost and
    // tcpip_thread sleeps forever — RX buffers pile up in rxq, RDH
    // catches up to RDT and the NIC stops receiving.)
    if (mb == g_tcpip_mbox)
        __atomic_fetch_add(&g_net_timer_wakes, 1, __ATOMIC_RELAXED);
    uint64_t _f = spin_lock_irqsave(&mb->lock);
    mb->idle_wakeup |= MBOX_WAKE_TIMER;
    spin_unlock_irqrestore(&mb->lock, _f);
    wait_queue_wake_one(&mb->wq);
}

static inline uint64_t mbox_timeout_to_jiffies(u32_t timeout_ms)
{
    uint64_t ms = (uint64_t)timeout_ms;
    return (ms / 10ULL) + ((ms % 10ULL) ? 1ULL : 0ULL);
}

static inline bool mbox_deadline_expired(u32_t timeout, uint64_t start_jiffies,
                                         uint64_t timeout_ticks)
{
    return timeout > 0 && (uint64_t)(jiffies - start_jiffies) >= timeout_ticks;
}

static inline void *mbox_pop_locked(os_mbox_t *mb)
{
    void *m = mb->queue[mb->tail];
    mb->tail = (mb->tail + 1) % MBOX_SIZE;
    mb->count--;
    return m;
}

enum os01_mbox_fetch_result
os01_mbox_fetch_interruptible(sys_mbox_t *mbox, void **msg, u32_t timeout)
{
    if (!mbox || !*mbox)
        return OS01_MBOX_TIMEOUT;
    os_mbox_t *mb = (os_mbox_t *)*mbox;

    timer_t *idle_timer = create_timer(mbox_idle_callback, mb,
                                       MBOX_IDLE_WAKEUP_JIFFIES);
    if (idle_timer)
        add_timer(idle_timer);

    uint64_t start_jiffies = jiffies;
    uint64_t timeout_ticks = (timeout > 0) ? mbox_timeout_to_jiffies(timeout) : 0;
    int wake_hint = 0;

    for (;;) {
        timer_rearm_if_idle(idle_timer, MBOX_IDLE_WAKEUP_JIFFIES);

        if (mb == g_tcpip_mbox)
            tcpip_poll_and_attribute_rx(mb, &wake_hint);

        uint64_t flags = spin_lock_irqsave(&mb->lock);
        if (mb->count > 0) {
            void *m = mbox_pop_locked(mb);
            spin_unlock_irqrestore(&mb->lock, flags);
            wait_queue_wake_one(&mb->not_full_wq);
            destroy_timer(idle_timer);
            if (msg)
                *msg = m;
            return OS01_MBOX_MESSAGE;
        }
        spin_unlock_irqrestore(&mb->lock, flags);

        if (mbox_deadline_expired(timeout, start_jiffies, timeout_ticks)) {
            destroy_timer(idle_timer);
            return OS01_MBOX_TIMEOUT;
        }

        /* Lock order: task_list_lock -> mb->lock -> mb->wq.lock -> rq_lock. */
        uint64_t tl_flags = spin_lock_irqsave(&task_list_lock);
        spin_lock(&mb->lock);
        if (mb->count > 0) {
            void *m = mbox_pop_locked(mb);
            spin_unlock(&mb->lock);
            spin_unlock_irqrestore(&task_list_lock, tl_flags);
            wait_queue_wake_one(&mb->not_full_wq);
            destroy_timer(idle_timer);
            if (msg)
                *msg = m;
            return OS01_MBOX_MESSAGE;
        }
        if (mbox_deadline_expired(timeout, start_jiffies, timeout_ticks)) {
            spin_unlock(&mb->lock);
            spin_unlock_irqrestore(&task_list_lock, tl_flags);
            destroy_timer(idle_timer);
            return OS01_MBOX_TIMEOUT;
        }
        if (mb->idle_wakeup) {
            wake_hint |= mb->idle_wakeup;
            mb->idle_wakeup = 0;
            spin_unlock(&mb->lock);
            spin_unlock_irqrestore(&task_list_lock, tl_flags);
            continue;
        }

        spin_lock(&mb->wq.lock);
        list_add_to_before(&mb->wq.head, &current->io_wait_node);
        percpu_t *rq = &percpu_data[__atomic_load_n(&current->cpu,
                                                    __ATOMIC_ACQUIRE)];
        spin_lock(&rq->rq_lock);
        __atomic_store_n(&current->state, TASK_INTERRUPTIBLE, __ATOMIC_RELEASE);
        spin_unlock(&rq->rq_lock);
        spin_unlock(&mb->wq.lock);
        spin_unlock(&mb->lock);

        if (signal_wait_should_abort(current)) {
            spin_lock(&mb->wq.lock);
            if (!list_is_empty(&current->io_wait_node))
                list_del_init(&current->io_wait_node);
            spin_unlock(&mb->wq.lock);

            percpu_t *rq_abort = &percpu_data[__atomic_load_n(&current->cpu,
                                                             __ATOMIC_ACQUIRE)];
            spin_lock(&rq_abort->rq_lock);
            __atomic_store_n(&current->state, TASK_RUNNING, __ATOMIC_RELEASE);
            spin_unlock(&rq_abort->rq_lock);
            spin_unlock_irqrestore(&task_list_lock, tl_flags);
            destroy_timer(idle_timer);
            return OS01_MBOX_INTERRUPTED;
        }

        /* Keep local IRQs masked across task_list_lock release into schedule(). */
        spin_unlock(&task_list_lock);
        schedule();
        arch_local_irq_restore(tl_flags);

        uint64_t wf = spin_lock_irqsave(&mb->wq.lock);
        if (!list_is_empty(&current->io_wait_node))
            list_del_init(&current->io_wait_node);
        spin_unlock_irqrestore(&mb->wq.lock, wf);

        uint64_t rq_flags = arch_local_irq_save();
        percpu_t *rq_wake = &percpu_data[__atomic_load_n(&current->cpu,
                                                        __ATOMIC_ACQUIRE)];
        spin_lock(&rq_wake->rq_lock);
        __atomic_store_n(&current->state, TASK_RUNNING, __ATOMIC_RELEASE);
        spin_unlock(&rq_wake->rq_lock);
        arch_local_irq_restore(rq_flags);

        if (signal_wait_should_abort(current)) {
            destroy_timer(idle_timer);
            return OS01_MBOX_INTERRUPTED;
        }
    }
}

u32_t sys_arch_mbox_fetch(sys_mbox_t *mbox, void **msg, u32_t timeout)
{
    if (!mbox || !*mbox) return SYS_ARCH_TIMEOUT;
    os_mbox_t *mb = (os_mbox_t *)*mbox;

    timer_t *idle_timer = create_timer(mbox_idle_callback, mb,
                                       MBOX_IDLE_WAKEUP_JIFFIES);
    if (idle_timer) {
        add_timer(idle_timer);
    }

    uint64_t start_jiffies = jiffies;
    uint64_t timeout_ticks = (timeout > 0) ? mbox_timeout_to_jiffies(timeout) : 0;
    int wake_hint = 0;

    for (;;) {
        if (signal_wait_should_abort(current)) {
            destroy_timer(idle_timer);
            return SYS_ARCH_TIMEOUT;
        }
        timer_rearm_if_idle(idle_timer, MBOX_IDLE_WAKEUP_JIFFIES);

        if (mb == g_tcpip_mbox)
            tcpip_poll_and_attribute_rx(mb, &wake_hint);

        uint64_t flags = spin_lock_irqsave(&mb->lock);
        if (mb->count > 0) {
            void *m = mbox_pop_locked(mb);
            spin_unlock_irqrestore(&mb->lock, flags);
            wait_queue_wake_one(&mb->not_full_wq);

            destroy_timer(idle_timer);
            if (msg)
                *msg = m;
            return 0;
        }
        spin_unlock_irqrestore(&mb->lock, flags);

        if (mbox_deadline_expired(timeout, start_jiffies, timeout_ticks)) {
            destroy_timer(idle_timer);
            return SYS_ARCH_TIMEOUT;
        }

        {
            uint64_t _f = spin_lock_irqsave(&mb->lock);
            if (mb->count > 0) { spin_unlock_irqrestore(&mb->lock, _f); continue; }
            if (mb->idle_wakeup) { wake_hint |= mb->idle_wakeup; mb->idle_wakeup = 0; spin_unlock_irqrestore(&mb->lock, _f); continue; }
            uint64_t _wf = spin_lock_irqsave(&mb->wq.lock);
            list_add_to_before(&mb->wq.head, &current->io_wait_node);
            current->state = TASK_INTERRUPTIBLE;
            spin_unlock_irqrestore(&mb->wq.lock, _wf);
            spin_unlock_irqrestore(&mb->lock, _f);

            schedule();
            arch_local_irq_enable();

            if (!list_is_empty(&current->io_wait_node))
                list_del_init(&current->io_wait_node);
            current->state = TASK_RUNNING;
        }
    }
}

u32_t sys_arch_mbox_tryfetch(sys_mbox_t *mbox, void **msg)
{
    if (!mbox || !*mbox) return SYS_MBOX_EMPTY;
    os_mbox_t *mb = (os_mbox_t *)*mbox;

    uint64_t flags = spin_lock_irqsave(&mb->lock);
    if (mb->count > 0) {
        *msg = mb->queue[mb->tail];
        mb->tail = (mb->tail + 1) % MBOX_SIZE;
        mb->count--;
        spin_unlock_irqrestore(&mb->lock, flags);
        wait_queue_wake_one(&mb->not_full_wq);
        return 0;
    }
    spin_unlock_irqrestore(&mb->lock, flags);
    return SYS_MBOX_EMPTY;
}

void sys_mbox_free(sys_mbox_t *mbox)
{
    if (!mbox || !*mbox) return;
    os_mbox_t *mb = (os_mbox_t *)*mbox;
    if (mb == g_tcpip_mbox)
        g_tcpip_mbox = NULL;
    *mbox = 0;
    kfree(mb);
}

// ── mbox trypost (lwIP calls these directly, not via macros) ──

err_t sys_mbox_trypost(sys_mbox_t *mbox, void *msg)
{
    if (!mbox || !*mbox) return ERR_MEM;
    os_mbox_t *mb = (os_mbox_t *)*mbox;

    uint64_t flags = spin_lock_irqsave(&mb->lock);
    if (mb->count >= MBOX_SIZE) {
        spin_unlock_irqrestore(&mb->lock, flags);
        return ERR_MEM;
    }
    mb->queue[mb->head] = msg;
    mb->head = (mb->head + 1) % MBOX_SIZE;
    mb->count++;
    spin_unlock_irqrestore(&mb->lock, flags);

    wait_queue_wake_one(&mb->wq);
    return ERR_OK;
}

err_t sys_mbox_trypost_fromisr(sys_mbox_t *mbox, void *msg)
{
    // Same as trypost — our spin_lock_irqsave is ISR-safe.
    return sys_mbox_trypost(mbox, msg);
}

// ── Mutex (lwIP calls these as real functions when LWIP_TCPIP_CORE_LOCKING) ──

err_t sys_mutex_new(sys_mutex_t *mutex)
{
    return sys_sem_new(mutex, 1);
}

void sys_mutex_lock(sys_mutex_t *mutex)
{
    sys_arch_sem_wait(mutex, 0);
}

void sys_mutex_unlock(sys_mutex_t *mutex)
{
    sys_sem_signal(mutex);
}


// ═══════════════════════════════════════════════════════════════
//  Thread — create_kthread wrapper
// ═══════════════════════════════════════════════════════════════

struct lwip_thread_ctx {
    lwip_thread_fn fn;
    void          *arg;
};

static uint64_t lwip_thread_entry(uint64_t arg)
{
    struct lwip_thread_ctx *ctx = (struct lwip_thread_ctx *)(uintptr_t)arg;
    ctx->fn(ctx->arg);
    kfree(ctx);
    return 0;
}

sys_thread_t sys_thread_new(const char *name,
                            lwip_thread_fn thread, void *arg,
                            int stacksize, int prio)
{
    (void)stacksize;
    (void)prio;

    char *name_copy = strdup(name);
    if (!name_copy) return 0;

    struct lwip_thread_ctx *ctx = kmalloc(sizeof(*ctx));
    if (!ctx) { kfree(name_copy); return 0; }
    ctx->fn   = thread;
    ctx->arg  = arg;

    task_t *t = create_kthread(lwip_thread_entry,
                               (uint64_t)(uintptr_t)ctx, name_copy);
    if (!t) {
        kfree(name_copy);
        kfree(ctx);
        return 0;
    }
    kfree(name_copy);
    return (sys_thread_t)(uintptr_t)t;
}

// ═══════════════════════════════════════════════════════════════
//  Protection — recursive IRQ-save spinlock
// ═══════════════════════════════════════════════════════════════

static spinlock_T  lwip_global_lock = { .lock = 1 };
/* P3/P4 (remove-nr-cpus §3.3.1): the recursive protection state is sized
 * by the approved CPU count.  Before sys_arch_protect_init() runs a small
 * static table backs early calls (out-of-range CPUs clamp to slot 0);
 * net_lwip_init() swaps in a num_cpus-sized table before any lwIP code
 * path can observe more CPUs.  The early table is therefore a boot-only
 * fallback, not a topology capacity bound. */
#define NET_EARLY_PROTECT_SLOTS 8u
static volatile int early_protect_nest[NET_EARLY_PROTECT_SLOTS];
static uint64_t     early_protect_flags[NET_EARLY_PROTECT_SLOTS];
static volatile int *protect_nest = early_protect_nest;
static uint64_t     *protect_flags_arr = early_protect_flags;
static uint32_t     protect_capacity = NET_EARLY_PROTECT_SLOTS;

int sys_arch_protect_init(uint32_t ncpus)
{
    if (ncpus == 0)
        return -EINVAL;
    if (protect_capacity >= ncpus)
        return 0;   /* the current table already suffices */

    volatile int *nest = kzalloc((size_t)ncpus * sizeof(*nest));
    uint64_t *flags = kzalloc((size_t)ncpus * sizeof(*flags));
    if (!nest || !flags) {
        kfree((void *)nest);
        kfree(flags);
        return -ENOMEM;
    }

    /* Copy the (all-zero, IRQ-context) live depths across so a CPU
     * already inside a protected region keeps a consistent view; the
     * swap itself runs once, single-threaded, at net bring-up. */
    for (uint32_t i = 0; i < protect_capacity; i++) {
        nest[i] = protect_nest[i];
        flags[i] = protect_flags_arr[i];
    }
    protect_nest = nest;
    protect_flags_arr = flags;
    protect_capacity = ncpus;
    return 0;
}

sys_prot_t sys_arch_protect(void)
{
    unsigned int cpu = (unsigned int)cpu_id();
    if (cpu >= protect_capacity)
        cpu = 0;   /* fail-safe: unknown CPU serializes on slot 0 */
    if (protect_nest[cpu] == 0) {
        protect_flags_arr[cpu] = spin_lock_irqsave(&lwip_global_lock);
    }
    protect_nest[cpu]++;
    return protect_flags_arr[cpu];
}

void sys_arch_unprotect(sys_prot_t pval)
{
    (void)pval;
    unsigned int cpu = (unsigned int)cpu_id();
    if (cpu >= protect_capacity)
        cpu = 0;   /* must mirror sys_arch_protect's clamp */
    if (protect_nest[cpu] <= 0) return;
    if (--protect_nest[cpu] == 0)
        spin_unlock_irqrestore(&lwip_global_lock, protect_flags_arr[cpu]);
}

// ═══════════════════════════════════════════════════════════════
//  Time
// ═══════════════════════════════════════════════════════════════

u32_t sys_now(void)
{
    return (u32_t)(jiffies * 10);
}

// ═══════════════════════════════════════════════════════════════
//  Misc
// ═══════════════════════════════════════════════════════════════

void sys_init(void)
{
    // lwIP calls this once at startup. No action needed.
}

void sys_msleep(u32_t ms)
{
    // We don't support ms-level sleep yet. lwIP uses this sparingly.
    // For now, busy-wait is the fallback (called only in init paths).
    (void)ms;
}
