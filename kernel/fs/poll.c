// kernel/fs/poll.c — poll/select system call implementation
//
// Architecture:
//   Each fd object has TWO queues:
//     *_wait  (wait_queue_t): direct blocking via task_t.io_wait_node
//     *_poll  (list_t):       poll entries via poll_wait_entry_t.node
//   When an fd becomes ready, its wake path walks both queues.
//   Poll entries cascade-wake: wait_queue_wake_all(entry->poll_wq).
//
//   poll_table_cleanup uses entry.fd_lock for mutual exclusion
//   with concurrent fd wake paths.

#include <fs/poll.h>
#include <fs/file.h>
#include <sched/task.h>
#include <sched/resource.h>
#include <sched/signal.h>
#include <memory/slab.h>
#include <fs/vfs.h>
#include <percpu/percpu.h>
#include <tty/pty.h>
#include <arch/clocksource.h>   /* arch_clocksource_read_ns: neutral facade */
#include <arch/irq.h>           /* arch_local_irq_enable after schedule() */
#include <net/socket.h>     // SOCK_CONNECTED, SOCK_LISTENING
#include <string.h>          // memset
#include <stddef.h>
#include <errno.h>
#include <memory/uaccess.h>

// Forward: devfs_poll lives in devfs.c (devices[] is static there)
struct vfs_node;
uint32_t devfs_poll(struct vfs_node *node, uint32_t requested,
                    poll_table_t *pt);
uint32_t devfs_poll_file(struct file *f, uint32_t requested,
                         poll_table_t *pt);

// ── poll_table_init — reset for new scan round ─────────────
// Does NOT re-init wq or entry nodes (one-time setup).

void poll_table_init(poll_table_t *pt)
{
    pt->nent = 0;
    pt->triggered = false;
    pt->error = 0;
}

// ── poll_wait_capacity — wait-entry capacity of one call ────
//
//   nfds == 0  →  1 entry (one internal wait slot)
//   nfds  > 0  →  POLL_WAIT_SLOTS_PER_FD * nfds entries
//
// Returns 0 on success, -EINVAL for a malformed request, -EOVERFLOW
// when the capacity cannot be represented (int range) or the entry
// array byte size would overflow size_t.

int poll_wait_capacity(uint64_t nfds, int *entries)
{
    if (!entries)
        return -EINVAL;

    uint64_t slots;
    if (nfds == 0) {
        slots = 1;
    } else {
        if (nfds > (uint64_t)INT_MAX / POLL_WAIT_SLOTS_PER_FD)
            return -EOVERFLOW;
        slots = nfds * POLL_WAIT_SLOTS_PER_FD;
    }

    if (slots > (uint64_t)INT_MAX)
        return -EOVERFLOW;
    if (slots > (uint64_t)(SIZE_MAX / sizeof(poll_wait_entry_t)))
        return -EOVERFLOW;

    *entries = (int)slots;
    return 0;
}

// ── poll_table_setup — validate/allocate entries + init wq + nodes ──
// Returns 0, -EINVAL for an invalid size, or -ENOMEM.

int poll_table_setup(poll_table_t *pt, int max_entries)
{
    if (!pt)
        return -EINVAL;

    pt->entries = NULL;
    pt->max_entries = 0;
    pt->nent = 0;
    pt->triggered = false;
    pt->error = 0;

    /* Every descriptor can register independent read and write queues. */
    if (max_entries <= 0 ||
        (size_t)max_entries > SIZE_MAX / sizeof(poll_wait_entry_t))
        return -EINVAL;

    wait_queue_init(&pt->wq);
    pt->entries = kmalloc((size_t)max_entries * sizeof(poll_wait_entry_t));
    if (!pt->entries)
        return -ENOMEM;
    pt->max_entries = max_entries;
    for (int i = 0; i < max_entries; i++)
        list_init(&pt->entries[i].node);
    return 0;
}

// ── poll_table_destroy — free entries allocated by poll_table_setup ──

void poll_table_destroy(poll_table_t *pt)
{
    if (pt->entries) {
        // Always clean up fd list entries before freeing to prevent
        // use-after-free from concurrent fd wake paths.
        poll_table_cleanup(pt);
        kfree(pt->entries);
        pt->entries = NULL;
    }
}

// ── poll_wait — register on an fd's poll list ─────────────
// Called by fd_poll() when the fd is NOT ready.
// The entry will later be cascade-woken by the fd's wake path.
//
// If the entries array is FULL the registration cannot be made.  It is
// NOT dropped silently: a dropped registration would leave the poller
// sleeping on a descriptor that can never wake it.  Instead the table
// records the failure (pt->error = -ENOMEM) and the core aborts the
// call before it sleeps.

void poll_wait_file(poll_table_t *pt, list_t *poll_list, spinlock_T *fd_lock,
                    struct file *owner)
{
    if (!pt || !pt->entries || !poll_list || !fd_lock ||
        pt->nent < 0 || pt->triggered)
        return;

    if (pt->nent >= pt->max_entries) {
        pt->error = -ENOMEM;
        return;
    }

    poll_wait_entry_t *e = &pt->entries[pt->nent++];
    e->poll_wq = &pt->wq;
    e->fd_lock = fd_lock;
    e->owner = owner;
    if (owner)
        file_get(owner);

    list_add_to_before(poll_list, &e->node);
}

void poll_wait(poll_table_t *pt, list_t *poll_list, spinlock_T *fd_lock)
{
    poll_wait_file(pt, poll_list, fd_lock, NULL);
}

// ── poll_table_cleanup — remove all entries from fd lists ──
// Always acquire each registered entry's fd_lock. A producer may have
// detached the node but still be using poll_wq until it releases that lock.
// The lock also protects removal of entries still on an fd list.

void poll_table_cleanup(poll_table_t *pt)
{
    for (int i = 0; i < pt->nent; i++) {
        poll_wait_entry_t *e = &pt->entries[i];
        if (e->fd_lock) {
            uint64_t flags = spin_lock_irqsave(e->fd_lock);
            if (!list_is_empty(&e->node))
                list_del_init(&e->node);
            spin_unlock_irqrestore(e->fd_lock, flags);
        }
        /* Released outside every lock: drop-to-zero enters file_free,
         * which tears the endpoint down and may wake waiters. */
        struct file *owner = e->owner;
        e->owner = NULL;
        if (owner)
            file_put(owner);
    }
    pt->nent = 0;
}

// ── fd_poll — check readiness of a single fd ──────────────
// Returns a mask of poll event flags.  If the fd is NOT ready
// and pt is non-NULL, calls poll_wait() to register on the fd's
// private poll list for later cascade-wake.
//
// FD types:
//   FD_VFS  — plain files: always ready
//   FD_DEV  — delegate to devfs_poll_file() (e.g. /dev/tty)
//   FD_PIPE — check ring buffer; if empty/full, poll_wait

static inline int pipe_empty(pipe_t *p) { return p->head == p->tail; }
static inline int pipe_full(pipe_t *p)  { return ((p->head + 1) % PIPE_SIZE) == p->tail; }

static void poll_access_flags(const file_t *f, uint32_t requested,
                              bool *can_read, bool *can_write,
                              bool *want_read, bool *want_write)
{
    int acc = f->flags & 3;
    *can_read = (acc == O_RDONLY || acc == O_RDWR);
    *can_write = (acc == O_WRONLY || acc == O_RDWR);
    *want_read = *can_read && poll_requested_read(requested);
    *want_write = *can_write && poll_requested_write(requested);
}

uint32_t fd_poll_vfs(file_t *f, uint32_t requested, poll_table_t *pt)
{
    (void)pt;
    bool can_read, can_write, want_read, want_write;
    poll_access_flags(f, requested, &can_read, &can_write, &want_read, &want_write);

    // Plain files are always ready for read and write
    uint32_t mask = 0;
    if (can_read)
        mask |= POLLIN | POLLRDNORM;
    if (can_write)
        mask |= POLLOUT | POLLWRNORM;
    return mask;
}

uint32_t fd_poll_dev(file_t *f, uint32_t requested, poll_table_t *pt)
{
    // /dev devices — delegate to devfs_poll_file() so the device
    // sees the open file description, not just the node.
    return devfs_poll_file(f, requested, pt);
}

uint32_t fd_poll_pipe(file_t *f, uint32_t requested, poll_table_t *pt)
{
    pipe_t *p = f->pipe;
    if (!p) return POLLERR;

    bool can_read, can_write, want_read, want_write;
    poll_access_flags(f, requested, &can_read, &can_write, &want_read, &want_write);

    uint32_t mask = 0;
    uint64_t flags = spin_lock_irqsave(&p->lock);

    if (can_read) {
        if (!pipe_empty(p)) {
            mask |= POLLIN;
            if (p->writers == 0)
                mask |= POLLHUP;
        } else if (p->writers == 0) {
            mask |= POLLIN | POLLHUP;  // EOF: read() returns 0 immediately
        } else if (want_read && pt && !pt->triggered) {
            poll_wait(pt, &p->read_poll, &p->lock);
        }
    }

    if (can_write) {
        if (!pipe_full(p)) {
            mask |= POLLOUT;
        } else if (p->readers == 0) {
            mask |= POLLOUT | POLLERR;  // EPIPE: write() errors immediately
        } else if (want_write && pt && !pt->triggered) {
            poll_wait(pt, &p->write_poll, &p->lock);
        }
    }

    spin_unlock_irqrestore(&p->lock, flags);
    return mask;
}

static uint32_t poll_pty_pipes(pipe_t *in_pipe, pipe_t *out_pipe,
                               bool want_read, bool want_write, poll_table_t *pt)
{
    uint32_t mask = 0;
    if (in_pipe) {
        uint64_t fl = spin_lock_irqsave(&in_pipe->lock);
        if (!pipe_empty(in_pipe)) {
            mask |= POLLIN | POLLRDNORM;
            if (in_pipe->writers == 0)
                mask |= POLLHUP;
        } else if (in_pipe->writers == 0) {
            mask |= POLLIN | POLLHUP;
        } else if (want_read && pt && !pt->triggered) {
            poll_wait(pt, &in_pipe->read_poll, &in_pipe->lock);
        }
        spin_unlock_irqrestore(&in_pipe->lock, fl);
    }
    if (out_pipe) {
        uint64_t fl = spin_lock_irqsave(&out_pipe->lock);
        if (!pipe_full(out_pipe)) {
            mask |= POLLOUT | POLLWRNORM;
            if (out_pipe->readers == 0)
                mask |= POLLERR;
        } else if (out_pipe->readers == 0) {
            mask |= POLLOUT | POLLERR;
        } else if (want_write && pt && !pt->triggered) {
            poll_wait(pt, &out_pipe->write_poll, &out_pipe->lock);
        }
        spin_unlock_irqrestore(&out_pipe->lock, fl);
    }
    return mask;
}

uint32_t fd_poll_pty_master(file_t *f, uint32_t requested, poll_table_t *pt)
{
    pty_t *pty = f->pty;
    if (!pty) return POLLERR;
    bool can_read, can_write, want_read, want_write;
    poll_access_flags(f, requested, &can_read, &can_write, &want_read, &want_write);
    return poll_pty_pipes(pty->slave_to_master, pty->master_to_slave,
                          want_read, want_write, pt);
}

uint32_t fd_poll_pty_slave(file_t *f, uint32_t requested, poll_table_t *pt)
{
    // symmetric: slave reads master_to_slave, writes slave_to_master
    pty_t *pty = f->pty;
    if (!pty) return POLLERR;
    bool can_read, can_write, want_read, want_write;
    poll_access_flags(f, requested, &can_read, &can_write, &want_read, &want_write);
    return poll_pty_pipes(pty->master_to_slave, pty->slave_to_master,
                          want_read, want_write, pt);
}

uint32_t fd_poll_socket(file_t *f, uint32_t requested, poll_table_t *pt)
{
    socket_t *s = f->sock;
    if (!s) return POLLNVAL;
    uint32_t revents = 0;
    uint64_t flags = spin_lock_irqsave(&s->lock);
    if (s->state == SOCK_CONNECTED) {
        revents |= POLLOUT;
    } else if (s->state == SOCK_CLOSED) {
        revents |= POLLERR | POLLHUP;
    }
    // netconn reports queued datagrams on unconnected UDP sockets too.
    // Connected sockets may also use rx_pending to report peer closure;
    // listeners use it for queued connections.
    if ((s->rx_pending || s->rx_nb != NULL) &&
        (s->state == SOCK_CONNECTED || s->state == SOCK_LISTENING ||
         (s->state == SOCK_UNCONNECTED && s->type == SOCK_DGRAM)))
        revents |= POLLIN | POLLRDNORM;
    bool socket_want_read = poll_requested_read(requested);
    bool socket_want_write = (requested & (POLLOUT | POLLWRNORM | POLLWRBAND)) != 0;
    if ((socket_want_read || socket_want_write) &&
        !(revents & (requested | POLLERR | POLLHUP)) &&
        pt && !pt->triggered)
        poll_wait(pt, &s->poll_list, &s->lock);
    spin_unlock_irqrestore(&s->lock, flags);
    return revents;
}

static uint32_t (*const poll_ops_table[])(file_t *, uint32_t, poll_table_t *) = {
    [FD_NONE]       = NULL,
    [FD_VFS]        = fd_poll_vfs,
    [FD_PIPE]       = fd_poll_pipe,
    [FD_DEV]        = fd_poll_dev,
    [FD_PTY_MASTER] = fd_poll_pty_master,
    [FD_PTY_SLAVE]  = fd_poll_pty_slave,
    [FD_SOCKET]     = fd_poll_socket,
};

uint32_t fd_poll(file_t *f, uint32_t requested, poll_table_t *pt)
{
    if (!f) return POLLNVAL;
    if (f->f_ops)
        return f->f_ops->poll ? f->f_ops->poll(f, requested, pt) : POLLNVAL;
    if ((unsigned)f->type < (sizeof(poll_ops_table) / sizeof(poll_ops_table[0])) &&
        poll_ops_table[f->type])
        return poll_ops_table[f->type](f, requested, pt);
    return POLLNVAL;
}

// ── do_poll — poll syscall implementation ────────────────
//
// Linux ABI: int poll(struct pollfd *fds, nfds_t nfds, int timeout)
//   timeout: -1 = infinite, 0 = non-blocking, >0 = milliseconds
// Returns: count of ready fds, 0 = timeout, <0 = -errno
//
// Signal semantics: a pending signal interrupts poll with -EINTR only
// when it can act on the wait — unblocked AND carrying a handler or a
// default-terminating action (see signal_wait_should_abort()).  Signals
// whose default action is ignored (SIGCHLD, SIGURG, ...) and SIG_IGN
// signals never interrupt; they keep the poll waiting.

// ── Global poll state (single-CPU safe; will need per-CPU for SMP) ──
wait_queue_t *current_poll_wq = NULL;
// ── Poll timeout registry ──────────────────────────────
// Replaces the old global single-slot (current_poll_wq +
// poll_deadline_jiffies) which had two bugs:
//   1. Lost-wakeup race: the PIT fired its wake ONCE and cleared the
//      slot; if that happened between deadline setup and
//      wait_queue_sleep, the wake was lost and the poller slept forever.
//   2. Concurrent pollers (e.g. tetris + lwIP) clobbered each other's
//      slot, so one poller's timeout never fired.
// The registry keeps one node per in-flight poll; the tick scan (tick.c
// tick_handler) wakes every node whose deadline passed, so a wake "lost"
// before sleep is retried on the next tick, and concurrent pollers
// don't interfere.  Deadlines are in ns (clocksource_read_ns timeline).

// Non-static: tick.c tick_handler references them (extern).
poll_timeout_node_t *poll_timeout_head = NULL;
spinlock_T poll_timeout_lock = SPINLOCK_INIT;

void poll_tmo_register(poll_table_t *pt, uint64_t deadline)
{
    // irqsave：tick_handler 在中断上下文取同一把锁，任务上下文必须禁 IRQ，
    // 否则 BSP tick 落在本临界区内会自旋死锁。
    uint64_t flags = spin_lock_irqsave(&poll_timeout_lock);
    pt->tmo.next = poll_timeout_head;
    pt->tmo.wq   = &pt->wq;
    pt->tmo.deadline = deadline;
    poll_timeout_head = &pt->tmo;
    spin_unlock_irqrestore(&poll_timeout_lock, flags);
}

void poll_tmo_unregister(poll_table_t *pt)
{
    uint64_t flags = spin_lock_irqsave(&poll_timeout_lock);
    poll_timeout_node_t **pp = &poll_timeout_head;
    while (*pp) {
        if (*pp == &pt->tmo) {
            *pp = (*pp)->next;
            break;
        }
        pp = &(*pp)->next;
    }
    spin_unlock_irqrestore(&poll_timeout_lock, flags);
}

// Per-tick scan of registered poll timeouts. Called from
// kernel/time/tick.c::tick_handler(). Walks the linked list, wakes
// any wait queue whose deadline has expired. Strong override of the
// weak default in kernel/time/tick.c (which is what aarch64 phase 1
// uses — no fs/poll.c compiled there).
void poll_timeout_tick(void)
{
    if (!poll_timeout_head) return;
    uint64_t flags = spin_lock_irqsave(&poll_timeout_lock);
    for (poll_timeout_node_t *n = poll_timeout_head; n; n = n->next)
        if (arch_clocksource_read_ns() >= n->deadline)
            wait_queue_wake_all(n->wq);
    spin_unlock_irqrestore(&poll_timeout_lock, flags);
}

static int poll_scan(struct pollfd *kfds, uint64_t nfds, poll_table_t *pt)
{
    int ready_count = 0;

    for (uint32_t i = 0; i < nfds; i++) {
        kfds[i].revents = 0;
        if (kfds[i].fd < 0)
            continue;

        uint32_t requested = (uint32_t)kfds[i].events;
        file_t *f = current->files
                        ? files_get_file(current->files, kfds[i].fd)
                        : NULL;
        uint32_t revents = f ? fd_poll(f, requested, pt) : POLLNVAL;
        files_put_file(f);
        uint32_t filtered = (revents & requested)
                          | (revents & (POLLHUP | POLLERR | POLLNVAL));

        if (filtered) {
            kfds[i].revents = (short)filtered;
            ready_count++;
            if (pt)
                pt->triggered = true;
        }
    }

    return ready_count;
}

// ── poll_core_release — uniform exit path ────────────────
//
// Every return path of do_poll_core releases the wait chain in the
// same order:
//   1. the timeout registration (the tick stops waking us),
//   2. the fd entries (unlinked under their own fd_lock so no new
//      producer can cascade-wake pt->wq),
//   3. the task wait (our io_wait_node on pt->wq, serialized under
//      pt->wq.lock against any concurrent wake/tick).
//
// `armed` is false on the paths that never enqueued the task.
// `drop_tmo` is false only on the post-sleep continuation, where the
// deadline has to keep firing for the next loop iteration.

static void poll_core_release(poll_table_t *pt, bool armed, bool drop_tmo)
{
    if (drop_tmo)
        poll_tmo_unregister(pt);
    poll_table_cleanup(pt);
    if (armed)
        wait_queue_disarm_wq(&pt->wq);
}

// ── do_poll_core — core polling loop (no user memory access) ──
//
// Caller provides kfds and pt (already setup via poll_table_setup).
// Caller is responsible for poll_table_destroy.
//
// Handshake — fixes the lost-wake-up window the old
// scan-→wait_queue_sleep order had:
//
//   1. Scan + register fd wait chains  (entries hung on fd poll lists,
//      pointing at pt.wq)
//   2. ARM current to pt.wq           (closes the window: any wake
//      from here on dequeues us instead of being silently dropped
//      on an empty queue)
//   3. Re-scan with pt=NULL           (catches the producer that
//      raced in between steps 1 and 2 — the wake was lost but
//      the data IS visible to fd_poll now)
//   4. If ready / signal / deadline reached: disarm + cleanup +
//      unregister timeout + return
//   5. Otherwise: schedule() (state may already be RUNNING if a
//      wake fired between steps 2 and 4 — schedule is then a
//      no-op for us), then disarm + cleanup fd chain + rescan/loop
//
// Every finite-timeout return path MUST call poll_tmo_unregister,
// including the post-ARM re-scan that returns ready before
// scheduling.
//
// Returns: ready count (>=0), 0 (timeout), -EINTR, -ENOMEM.

int64_t do_poll_core(struct pollfd *kfds, uint64_t nfds, int64_t timeout_val, poll_table_t *pt)
{
    // ── Timeout setup ──────────────────────────────────────
    // Register a tick-timeout registry node.  It stays registered until this
    // poll RETURNS (not until first wake) so the deadline keeps
    // firing every tick — no lost-wakeup window in the timeout path.
    uint64_t deadline = 0;
    bool timed = (timeout_val > 0);
    if (timed) {
        // Convert ms to ns on the arch_clocksource_read_ns() timeline.
        deadline = arch_clocksource_read_ns() + (uint64_t)timeout_val * 1000000ULL;
        poll_tmo_register(pt, deadline);
    }

    int64_t ready_count = 0;

    for (;;) {
        poll_table_init(pt);  // reset nent=0, triggered=false, error=0

        // ── Scan 1: register fd chains + check ready ─────────
        ready_count = poll_scan(kfds, nfds, pt);

        // ── Immediate ready: return ────────────────────────────
        if (ready_count > 0) {
            poll_core_release(pt, false, timed);
            break;
        }

        // ── Wait chain could not be fully registered ──────────
        // poll_wait() ran out of capacity: some descriptors were
        // never registered, so their wakeups would be missed and
        // the poller would sleep forever.  Fail explicitly — and
        // without sleeping — instead.
        if (pt->error) {
            poll_core_release(pt, false, timed);
            return pt->error;
        }

        // ── Non-blocking ───────────────────────────────────────
        if (timeout_val == 0) {
            poll_core_release(pt, false, timed);
            break;
        }

        // ── ARM: enqueue self on pt.wq under wq->lock ──────────
        // After this, any wake on pt.wq will dequeue us (instead
        // of being lost on an empty queue).  The fd-side entries
        // registered in Scan 1 still have poll_wq = &pt.wq, so
        // wait_queue_wake_all on each entry cascades to pt.wq and
        // finds us here.
        wait_queue_arm(&pt->wq);

        // ── Scan 2: re-check with pt=NULL (no new entries) ─────
        // Catches wakes that landed between Scan 1 and ARM
        // (those wakes found pt.wq empty, but the producer's
        // data is now visible to fd_poll).  Also runs the
        // pre-sleep deadline / signal guards cheaply.
        ready_count = poll_scan(kfds, nfds, NULL);

        // ── Ready after re-check: disarm + cleanup + return ───
        if (ready_count > 0) {
            poll_core_release(pt, true, timed);
            return ready_count;
        }

        // ── Signal pending before sleep: disarm + EINTR ─────
        // Wait-interruption classification is centralized in the
        // signal layer: signal_wait_should_abort() reports a pending
        // signal that can actually act on this wait (unblocked AND
        // carrying a handler or a default-terminating action).
        // Default-ignored signals (SIGCHLD, SIGURG, SIGWINCH, ...) and
        // SIG_IGN signals never abort a wait — they must not turn into a
        // spurious -EINTR.
        if (signal_wait_should_abort(current)) {
            poll_core_release(pt, true, timed);
            return -EINTR;
        }

        // ── Deadline already reached before sleep: 0 ─────────
        if (timed && arch_clocksource_read_ns() >= deadline) {
            poll_core_release(pt, true, timed);
            return 0;
        }

        // ── Sleep ──────────────────────────────────────────────
        // A wake firing here (post-ARM, pre-schedule) has
        // already set state=RUNNING and dequeued us, so
        // schedule() does not actually sleep us.
#if defined(CAPACITY_TEST) && CAPACITY_TEST
        void arch10_capacity_poll_arm_hook(uint64_t nfds);
        arch10_capacity_poll_arm_hook(nfds);
#endif
        schedule();
        arch_local_irq_enable();
#if defined(CAPACITY_TEST) && CAPACITY_TEST
        void arch10_capacity_poll_wake_hook(int ready_count);
        arch10_capacity_poll_wake_hook(0);
#endif

        // ── DISARM after wake ──────────────────────────────────
        // Woken up — remove the task wait and the fd entries.
        // The timeout node STAYS registered (only removed on return)
        // so the LAPIC tick keeps waking us on subsequent ticks.
        poll_core_release(pt, true, false);

        // ── Timeout check (post-sleep) ──────────────────────────
        if (timed && arch_clocksource_read_ns() >= deadline) {
            poll_core_release(pt, false, timed);
            return poll_scan(kfds, nfds, NULL);
        }

        // ── Post-sleep signal check (POSIX: data wins) ─────────
        // A signal (e.g. SIGCHLD from a fork child that wrote then
        // exited) can be pending by the time we wake.  Rescan first:
        // ready data takes priority over -EINTR (POSIX — a wake from
        // the fd and a signal delivery can land in the same window,
        // and the data must not be lost to a spurious EINTR).
        if (signal_wait_should_abort(current)) {
            int rc = poll_scan(kfds, nfds, NULL);
            poll_core_release(pt, false, timed);
            if (rc > 0)
                return rc;
            return -EINTR;
        }
    }

    return ready_count;
}

// ── do_poll — poll syscall implementation (thin wrapper) ──
//
// Linux ABI: int poll(struct pollfd *fds, nfds_t nfds, int timeout)
//   timeout: -1 = infinite, 0 = non-blocking, >0 = milliseconds
// Returns: count of ready fds, 0 = timeout, <0 = -errno
//
// Signal semantics: a pending signal interrupts poll with -EINTR only
// when it can act on the wait — unblocked AND carrying a handler or a
// default-terminating action (see signal_wait_should_abort()).  Signals
// whose default action is ignored (SIGCHLD, SIGURG, ...) and SIG_IGN
// signals never interrupt; they keep the poll waiting.

int64_t do_poll(struct pollfd *user_fds, uint64_t nfds, int timeout_val)
{
    // ── Validate the user pointer ──────────────────────────
    // A NULL array with descriptors to report is a bad pointer, not a
    // bad count — the pointer is rejected first (Linux do_poll order,
    // and the locked hostile-pointer regression expects -EFAULT).
    if (user_fds == NULL && nfds > 0)
        return -EFAULT;

    // ── Snapshot the task's NOFILE soft limit ────────────────
    // ONE snapshot per call, taken at entry before any allocation and
    // before files_t.lock is taken.  The decision for this call uses
    // that value: a later lowering of the limit never invalidates the
    // in-flight call.
    uint64_t soft = task_nofile_soft_current();

    // ── The descriptor count is bounded by the soft limit ───
    // (Linux semantics for nfds beyond RLIMIT_NOFILE)
    if (nfds > soft)
        return -EINVAL;

    // ── Wait-entry capacity for this call ──────────────────
    // nfds == 0 → one internal wait slot; otherwise two per entry.
    int max_entries = 0;
    if (poll_wait_capacity(nfds, &max_entries) != 0)
        return -ENOMEM;

    // ── pollfd copy size ───────────────────────────────────
    if (nfds > (uint64_t)(SIZE_MAX / sizeof(struct pollfd)))
        return -ENOMEM;

    // ── Validate the user range ────────────────────────────
    // Fast reject: the entire pollfd array must be mapped RW (the
    // entries are both read [fd/events] and written [revents]).
    // The actual per-field _ft copy is the authority.
    if (nfds > 0 &&
        !syscall_check_user_range((uint64_t)user_fds,
                                  nfds * sizeof(struct pollfd), true)) {
        return -EFAULT;
    }

    // nfds==0 with timeout<=0 returns immediately.
    // nfds==0 with timeout>0 goes through do_poll_core to sleep.
    if (nfds == 0 && timeout_val <= 0)
        return 0;

    // ── Copy pollfd from user space (Cat B: _ft per entry) ───
    // The kernel copy is heap-allocated for exactly nfds entries —
    // nothing of the caller's array stays on the kernel stack.
    struct pollfd *kfds = NULL;
    if (nfds > 0) {
        kfds = kmalloc((size_t)nfds * sizeof(struct pollfd));
        if (!kfds)
            return -ENOMEM;
        for (uint64_t i = 0; i < nfds; i++) {
            struct pollfd k;
            if (copy_from_user_ft(&k, &user_fds[i], sizeof(k)) < 0) {
                kfree(kfds);
                return -EFAULT;
            }
            kfds[i].fd      = k.fd;
            kfds[i].events  = k.events;
            kfds[i].revents = 0;
        }
    }

    // ── Signal check: a pending signal that can abort the wait ──
    // Same classification as the core wait path: only an unblocked
    // signal carrying a handler or a default-terminating action aborts
    // the poll with -EINTR.  Default-ignored and SIG_IGN signals are
    // not wait aborters.
    if (signal_wait_should_abort(current)) {
        kfree(kfds);
        return -EINTR;
    }

    // ── Setup poll table (dynamic entries allocation) ─────────
    poll_table_t pt;
    if (poll_table_setup(&pt, max_entries) != 0) {
        kfree(kfds);
        return -ENOMEM;
    }

    int64_t ret = do_poll_core(kfds, nfds, timeout_val, &pt);

    // ── Single-point cleanup: write back revents to user ──
    // _ft per-entry; on any failure, abort write-back (so the user
    // never sees partial state).  ret >= 0 still wins if at least
    // some entries copied; the caller's retry will pick them up.
    if (ret >= 0 && nfds > 0) {
        for (uint64_t i = 0; i < nfds; i++) {
            {
                ssize_t user_copy_rc = copy_to_user_ft(&user_fds[i].revents,
                                &kfds[i].revents,
                                sizeof(kfds[i].revents));
                if (user_copy_rc < 0) {
                    ret = user_copy_rc;
                    break;
                }
            }
        }
    }
    poll_table_destroy(&pt);
    kfree(kfds);
    return ret;
}
