// kernel/fs/kqueue.c — BSD kqueue/kevent persistent event queue
//
// Lock ordering (strict, acyclic):
//   files_t.kqueue_lock -> kqueue_t.lock -> wait_queue_t.lock
//
// Invariants:
//   - Never acquire files_t.lock, call file_put(), fd_poll(), kmalloc(),
//     kfree(), or schedule() while holding files_t.kqueue_lock or kqueue_t.lock.
//   - Detached knotes and file_t references are collected on a local
//     detach_list and released after all spinlocks are dropped.
//   - Value-only snapshots prevent knote_t* UAF across lock drops.
//   - wait_queue_arm(&pt.wq) runs BEFORE linking into kq->waiters and
//     checking kq->generation, closing the lost-wakeup window.

#include <fs/kqueue.h>
#include <fs/file.h>
#include <fs/poll.h>
#include <sched/task.h>
#include <sched/resource.h>
#include <sched/signal.h>
#include <memory/slab.h>
#include <memory/uaccess.h>
#include <arch/clocksource.h>
#include <arch/irq.h>
#include <kernel.h>
#include <list.h>
#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define KQUEUE_TIMER_MIN_PERIOD_NS 1000000ULL /* 1 ms floor for periodic timers */

typedef struct knote {
    list_t    node;
    uintptr_t ident;
    int16_t   filter;
    uint16_t  flags;          /* persistent flags: EV_ONESHOT | EV_CLEAR */
    uint32_t  fflags;
    int64_t   data;
    void     *udata;
    bool      enabled;
    /* EVFILT_READ / EVFILT_WRITE */
    file_t   *file;           /* owns 1 refcount */
    /* EVFILT_TIMER */
    uint64_t  period_ns;
    uint64_t  deadline_ns;
    /* EVFILT_USER */
    bool      user_triggered;
    /* EV_CLEAR edge state (FD filters) */
    bool      last_ready;
} knote_t;

typedef struct kqueue_waiter {
    list_t        node;
    wait_queue_t *wq;
} kqueue_waiter_t;

typedef struct kqueue {
    spinlock_T lock;
    files_t   *owner_files;
    list_t     owner_node;
    list_t     knotes;
    uint32_t   knote_count;
    uint64_t   generation;
    list_t     waiters;
    bool       closing;
} kqueue_t;

typedef struct knote_snap {
    uintptr_t ident;
    int16_t   filter;
    uint16_t  flags;
    uint32_t  fflags;
    int64_t   data;
    void     *udata;
    file_t   *file;           /* owns 1 snapshot refcount for FD filters */
    uint64_t  period_ns;
    uint64_t  deadline_ns;
    bool      user_triggered;
    bool      last_ready;
    /* Per-scan transient results */
    bool      fired;
    bool      eof;
    bool      clear_reset;
} knote_snap_t;

static inline uint64_t sat_add_u64(uint64_t a, uint64_t b)
{
    return (b > UINT64_MAX - a) ? UINT64_MAX : (a + b);
}

static inline bool kqueue_filter_is_fd(int16_t filter)
{
    return filter == EVFILT_READ || filter == EVFILT_WRITE;
}

static inline bool kqueue_filter_valid(int16_t filter)
{
    return filter == EVFILT_READ || filter == EVFILT_WRITE ||
           filter == EVFILT_SIGNAL || filter == EVFILT_TIMER ||
           filter == EVFILT_USER;
}

static void kqueue_wake_waiters_locked(kqueue_t *kq)
{
    list_t *pos = kq->waiters.next;
    while (pos != &kq->waiters) {
        kqueue_waiter_t *w = container_of(pos, kqueue_waiter_t, node);
        pos = pos->next;
        if (w->wq)
            wait_queue_wake_all(w->wq);
    }
}

static knote_t *kqueue_find_knote_locked(kqueue_t *kq, uintptr_t ident,
                                         int16_t filter)
{
    list_t *pos = kq->knotes.next;
    while (pos != &kq->knotes) {
        knote_t *kn = container_of(pos, knote_t, node);
        if (kn->ident == ident && kn->filter == filter)
            return kn;
        pos = pos->next;
    }
    return NULL;
}

static void kqueue_free_detached(list_t *detach_list)
{
    list_t *pos = detach_list->next;
    while (pos != detach_list) {
        knote_t *kn = container_of(pos, knote_t, node);
        pos = pos->next;
        list_del_init(&kn->node);
        if (kn->file)
            file_put(kn->file);
        kfree(kn);
    }
}

/* ── file_ops for FD_KQUEUE ─────────────────────────────────── */

static int64_t kqueue_file_read(file_t *f, void *buf, uint64_t size)
{
    (void)f; (void)buf; (void)size;
    return -EINVAL;
}

static int64_t kqueue_file_write(file_t *f, const void *buf, uint64_t size)
{
    (void)f; (void)buf; (void)size;
    return -EINVAL;
}

static int64_t kqueue_file_ioctl(file_t *f, int cmd, void *arg)
{
    (void)f; (void)cmd; (void)arg;
    return -ENOTTY;
}

static uint32_t kqueue_file_poll(file_t *f, uint32_t requested,
                                 poll_table_t *pt)
{
    (void)f; (void)requested; (void)pt;
    return POLLNVAL;
}

static void kqueue_file_close(file_t *f)
{
    kqueue_t *kq = f->kqueue;
    if (!kq)
        return;
    f->kqueue = NULL;

    files_t *fs = kq->owner_files;
    list_t detach_list;
    list_init(&detach_list);

    uint64_t ffl = 0;
    if (fs) {
        ffl = spin_lock_irqsave(&fs->kqueue_lock);
        if (!list_is_empty(&kq->owner_node)) {
            list_del_init(&kq->owner_node);
            __atomic_fetch_sub(&fs->kqueue_count, 1, __ATOMIC_RELEASE);
        }
    }

    uint64_t kfl = spin_lock_irqsave(&kq->lock);
    kq->closing = true;
    kq->generation++;
    kqueue_wake_waiters_locked(kq);

    list_t *pos = kq->knotes.next;
    while (pos != &kq->knotes) {
        list_t *next = pos->next;
        list_del_init(pos);
        list_add_to_before(&detach_list, pos);
        pos = next;
    }
    kq->knote_count = 0;

    spin_unlock_irqrestore(&kq->lock, kfl);
    if (fs)
        spin_unlock_irqrestore(&fs->kqueue_lock, ffl);

    kqueue_free_detached(&detach_list);
    kfree(kq);
}

static const file_ops_t kqueue_fops = {
    .read  = kqueue_file_read,
    .write = kqueue_file_write,
    .ioctl = kqueue_file_ioctl,
    .poll  = kqueue_file_poll,
    .close = kqueue_file_close,
};

/* ── FD close notification (strong override of file.c weak stub) ── */

void kqueue_notify_fd_close(files_t *fs, int fd, file_t *closed_file)
{
    if (!fs || !closed_file || fd < 0)
        return;
    if (__atomic_load_n(&fs->kqueue_count, __ATOMIC_ACQUIRE) == 0)
        return;

    list_t detach_list;
    list_init(&detach_list);

    uint64_t ffl = spin_lock_irqsave(&fs->kqueue_lock);
    list_t *kpos = fs->kqueue_list.next;
    while (kpos != &fs->kqueue_list) {
        kqueue_t *kq = container_of(kpos, kqueue_t, owner_node);
        kpos = kpos->next;

        uint64_t kfl = spin_lock_irqsave(&kq->lock);
        bool removed = false;
        list_t *npos = kq->knotes.next;
        while (npos != &kq->knotes) {
            knote_t *kn = container_of(npos, knote_t, node);
            npos = npos->next;
            if (kqueue_filter_is_fd(kn->filter) &&
                kn->ident == (uintptr_t)fd &&
                kn->file == closed_file) {
                list_del_init(&kn->node);
                list_add_to_before(&detach_list, &kn->node);
                if (kq->knote_count > 0)
                    kq->knote_count--;
                removed = true;
            }
        }
        if (removed) {
            kq->generation++;
            kqueue_wake_waiters_locked(kq);
        }
        spin_unlock_irqrestore(&kq->lock, kfl);
    }
    spin_unlock_irqrestore(&fs->kqueue_lock, ffl);

    kqueue_free_detached(&detach_list);
}

/* ── SYS_kqueue ─────────────────────────────────────────────── */

int64_t do_kqueue(void)
{
    if (!current || !current->files)
        return -EINVAL;

    files_t *fs = current->files;
    kqueue_t *kq = kmalloc(sizeof(*kq));
    if (!kq)
        return -ENOMEM;

    file_t *f = file_alloc();
    if (!f) {
        kfree(kq);
        return -ENOMEM;
    }

    memset(kq, 0, sizeof(*kq));
    spin_init(&kq->lock);
    kq->owner_files = fs;
    list_init(&kq->owner_node);
    list_init(&kq->knotes);
    list_init(&kq->waiters);

    f->type   = FD_KQUEUE;
    f->f_ops  = &kqueue_fops;
    f->flags  = O_RDWR | O_CLOEXEC;
    f->kqueue = kq;

    uint64_t soft = task_nofile_soft_current();
    uint32_t limit = (soft > (uint64_t)NOFILE) ? (uint32_t)NOFILE : (uint32_t)soft;
    int fd = fd_alloc_limit(fs, f, 0, limit);
    if (fd < 0) {
        f->kqueue = NULL;
        file_put(f);
        kfree(kq);
        return fd;
    }

    fd_set_flags(fs, fd, FD_CLOEXEC);

    uint64_t ffl = spin_lock_irqsave(&fs->kqueue_lock);
    list_add_to_before(&fs->kqueue_list, &kq->owner_node);
    __atomic_fetch_add(&fs->kqueue_count, 1, __ATOMIC_RELEASE);
    spin_unlock_irqrestore(&fs->kqueue_lock, ffl);

    return fd;
}

/* ── Changelist application ─────────────────────────────────── */

static int kqueue_parse_timer(const struct kevent *ev,
                              uint64_t *period_out, uint64_t *deadline_out)
{
    if (ev->data < 0)
        return EINVAL;

    uint32_t unit = ev->fflags;
    if (unit & ~(NOTE_SECONDS | NOTE_USECONDS | NOTE_NSECONDS))
        return EINVAL;
    if (unit != 0 && (unit & (unit - 1)) != 0)
        return EINVAL;

    uint64_t scale;
    if (unit == 0)
        scale = 1000000ULL;
    else if (unit == NOTE_SECONDS)
        scale = 1000000000ULL;
    else if (unit == NOTE_USECONDS)
        scale = 1000ULL;
    else
        scale = 1ULL;

    uint64_t val = (uint64_t)ev->data;
    if (val > UINT64_MAX / scale)
        return EINVAL;

    uint64_t period_ns = val * scale;
    uint64_t now_ns = arch_clocksource_read_ns();
    *period_out = period_ns;
    *deadline_out = sat_add_u64(now_ns, period_ns);
    return 0;
}

static int kqueue_apply_change(files_t *fs, kqueue_t *kq,
                               const struct kevent *ev)
{
    if ((ev->flags & (EV_ADD | EV_DELETE)) == (EV_ADD | EV_DELETE))
        return EINVAL;
    if (!kqueue_filter_valid(ev->filter))
        return EINVAL;

    /* ── EV_DELETE ──────────────────────────────────────────── */
    if (ev->flags & EV_DELETE) {
        knote_t *detached = NULL;
        uint64_t kfl = spin_lock_irqsave(&kq->lock);
        knote_t *kn = kqueue_find_knote_locked(kq, ev->ident, ev->filter);
        if (kn) {
            list_del_init(&kn->node);
            if (kq->knote_count > 0)
                kq->knote_count--;
            kq->generation++;
            kqueue_wake_waiters_locked(kq);
            detached = kn;
        }
        spin_unlock_irqrestore(&kq->lock, kfl);

        if (!detached)
            return ENOENT;
        if (detached->file)
            file_put(detached->file);
        kfree(detached);
        return 0;
    }

    /* ── EV_ADD (insert or idempotent update) ───────────────── */
    if (ev->flags & EV_ADD) {
        file_t *target = NULL;
        int fd = -1;
        uint64_t period_ns = 0;
        uint64_t deadline_ns = 0;

        if (kqueue_filter_is_fd(ev->filter)) {
            if (ev->ident > (uintptr_t)INT_MAX)
                return EBADF;
            fd = (int)ev->ident;
            target = files_get_file(fs, fd);
            if (!target)
                return EBADF;
            if (target->type == FD_KQUEUE) {
                files_put_file(target);
                return EOPNOTSUPP;
            }
        } else if (ev->filter == EVFILT_SIGNAL) {
            if (ev->ident == 0 || ev->ident >= (uintptr_t)NSIG ||
                ev->ident == SIGKILL || ev->ident == SIGSTOP)
                return EINVAL;
        } else if (ev->filter == EVFILT_TIMER) {
            int rc = kqueue_parse_timer(ev, &period_ns, &deadline_ns);
            if (rc != 0)
                return rc;
        }

        knote_t *fresh = kmalloc(sizeof(*fresh));
        if (!fresh) {
            if (target)
                files_put_file(target);
            return ENOMEM;
        }
        memset(fresh, 0, sizeof(*fresh));
        list_init(&fresh->node);

        file_t *installed_file = target;
        file_t *old_file = NULL;
        int err = 0;

        uint64_t kfl = spin_lock_irqsave(&kq->lock);
        if (kq->closing) {
            err = EBADF;
        } else {
            knote_t *kn = kqueue_find_knote_locked(kq, ev->ident, ev->filter);
            if (kn) {
                kn->flags   = ev->flags & (EV_ONESHOT | EV_CLEAR);
                kn->fflags  = ev->fflags;
                kn->data    = ev->data;
                kn->udata   = ev->udata;
                kn->enabled = (ev->flags & EV_DISABLE) ? false : true;
                if (kqueue_filter_is_fd(ev->filter)) {
                    old_file = kn->file;
                    kn->file = target;
                    target = NULL;
                    kn->last_ready = false;
                } else if (ev->filter == EVFILT_TIMER) {
                    kn->period_ns   = period_ns;
                    kn->deadline_ns = deadline_ns;
                } else if (ev->filter == EVFILT_USER) {
                    if (ev->fflags & NOTE_TRIGGER)
                        kn->user_triggered = true;
                }
                kq->generation++;
                kqueue_wake_waiters_locked(kq);
            } else if (kq->knote_count >= KQUEUE_MAX_KNOTES) {
                err = ENOMEM;
            } else {
                fresh->ident   = ev->ident;
                fresh->filter  = ev->filter;
                fresh->flags   = ev->flags & (EV_ONESHOT | EV_CLEAR);
                fresh->fflags  = ev->fflags;
                fresh->data    = ev->data;
                fresh->udata   = ev->udata;
                fresh->enabled = (ev->flags & EV_DISABLE) ? false : true;
                if (kqueue_filter_is_fd(ev->filter)) {
                    fresh->file = target;
                    target = NULL;
                } else if (ev->filter == EVFILT_TIMER) {
                    fresh->period_ns   = period_ns;
                    fresh->deadline_ns = deadline_ns;
                } else if (ev->filter == EVFILT_USER) {
                    fresh->user_triggered = (ev->fflags & NOTE_TRIGGER) != 0;
                }
                list_add_to_before(&kq->knotes, &fresh->node);
                kq->knote_count++;
                kq->generation++;
                kqueue_wake_waiters_locked(kq);
                fresh = NULL;
            }
        }
        spin_unlock_irqrestore(&kq->lock, kfl);

        if (fresh)
            kfree(fresh);
        if (old_file)
            file_put(old_file);
        if (target)
            files_put_file(target);
        if (err != 0)
            return err;

        /* Post-insert outside-lock TOCTOU recheck: if fd was concurrently
         * closed or overwritten between files_get_file() and kq->lock,
         * roll back the stale knote and report EBADF. */
        if (kqueue_filter_is_fd(ev->filter)) {
            file_t *cur = files_get_file(fs, fd);
            files_put_file(cur);
            if (cur != installed_file) {
                knote_t *stale = NULL;
                kfl = spin_lock_irqsave(&kq->lock);
                knote_t *kn = kqueue_find_knote_locked(kq, ev->ident, ev->filter);
                if (kn && kn->file == installed_file) {
                    list_del_init(&kn->node);
                    if (kq->knote_count > 0)
                        kq->knote_count--;
                    kq->generation++;
                    kqueue_wake_waiters_locked(kq);
                    stale = kn;
                }
                spin_unlock_irqrestore(&kq->lock, kfl);
                if (stale) {
                    if (stale->file)
                        file_put(stale->file);
                    kfree(stale);
                }
                return EBADF;
            }
        }
        return 0;
    }

    /* ── In-place modify (EV_ENABLE / EV_DISABLE / NOTE_TRIGGER) ── */
    int err = 0;
    uint64_t kfl = spin_lock_irqsave(&kq->lock);
    knote_t *kn = kqueue_find_knote_locked(kq, ev->ident, ev->filter);
    if (!kn) {
        err = ENOENT;
    } else {
        if (ev->flags & EV_ENABLE)
            kn->enabled = true;
        if (ev->flags & EV_DISABLE)
            kn->enabled = false;
        if (kn->filter == EVFILT_USER && (ev->fflags & NOTE_TRIGGER))
            kn->user_triggered = true;
        kq->generation++;
        kqueue_wake_waiters_locked(kq);
    }
    spin_unlock_irqrestore(&kq->lock, kfl);
    return err;
}

/* ── Snapshot, Scan, and Commit helpers ─────────────────────── */

static void kqueue_release_snap(knote_snap_t *snap, int count)
{
    for (int i = 0; i < count; i++) {
        if (snap[i].file) {
            file_put(snap[i].file);
            snap[i].file = NULL;
        }
    }
}

static bool kqueue_scan_snap(knote_snap_t *snap, int snap_count,
                             poll_table_t *pt, uint64_t now_ns)
{
    bool any_fired = false;

    for (int i = 0; i < snap_count; i++) {
        knote_snap_t *s = &snap[i];
        s->fired = false;
        s->eof = false;
        s->clear_reset = false;

        if (kqueue_filter_is_fd(s->filter)) {
            uint32_t req = (s->filter == EVFILT_READ)
                               ? (POLLIN | POLLRDNORM)
                               : (POLLOUT | POLLWRNORM);
            uint32_t rev = fd_poll(s->file, req, pt);
            bool ready;
            if (s->filter == EVFILT_READ)
                ready = (rev & (POLLIN | POLLRDNORM | POLLHUP | POLLERR)) != 0;
            else
                ready = (rev & (POLLOUT | POLLWRNORM | POLLHUP | POLLERR)) != 0;
            bool eof = (rev & (POLLHUP | POLLERR)) != 0;

            if (s->flags & EV_CLEAR) {
                if (!ready && s->last_ready)
                    s->clear_reset = true;
                if (ready && !s->last_ready) {
                    s->fired = true;
                    s->eof = eof;
                }
            } else if (ready) {
                s->fired = true;
                s->eof = eof;
            }
        } else if (s->filter == EVFILT_TIMER) {
            if (now_ns >= s->deadline_ns)
                s->fired = true;
        } else if (s->filter == EVFILT_SIGNAL) {
            uint64_t sig_bit = SIG_BIT(s->ident);
            if ((__atomic_load_n(&current->signal, __ATOMIC_ACQUIRE) & sig_bit) != 0)
                s->fired = true;
        } else if (s->filter == EVFILT_USER) {
            if (s->user_triggered)
                s->fired = true;
        }

        if (s->fired) {
            any_fired = true;
            if (pt)
                pt->triggered = true;
        }
    }

    return any_fired;
}

/* Write back EV_CLEAR last_ready = false without incrementing kq->generation
 * so Step 4.4 does not treat an edge reset as a spurious structural change. */
static void kqueue_writeback_clear_resets(kqueue_t *kq, knote_snap_t *snap,
                                          int snap_count)
{
    bool need_lock = false;
    for (int i = 0; i < snap_count; i++) {
        if (snap[i].clear_reset) {
            need_lock = true;
            break;
        }
    }
    if (!need_lock)
        return;

    uint64_t kfl = spin_lock_irqsave(&kq->lock);
    for (int i = 0; i < snap_count; i++) {
        if (!snap[i].clear_reset)
            continue;
        knote_t *kn = kqueue_find_knote_locked(kq, snap[i].ident, snap[i].filter);
        if (kn && kn->file == snap[i].file && (kn->flags & EV_CLEAR)) {
            kn->last_ready = false;
            snap[i].last_ready = false;
        }
    }
    spin_unlock_irqrestore(&kq->lock, kfl);
}

static int kqueue_commit_events(kqueue_t *kq, knote_snap_t *snap,
                                int snap_count, struct kevent *eventlist,
                                int nevents, uint64_t now_ns)
{
    list_t detach_list;
    list_init(&detach_list);
    int n_out = 0;

    uint64_t kfl = spin_lock_irqsave(&kq->lock);
    for (int i = 0; i < snap_count && n_out < nevents; i++) {
        knote_snap_t *s = &snap[i];
        if (!s->fired)
            continue;

        knote_t *kn = kqueue_find_knote_locked(kq, s->ident, s->filter);
        if (!kn || !kn->enabled)
            continue;
        if (kqueue_filter_is_fd(kn->filter) && kn->file != s->file)
            continue;

        struct kevent *out = &eventlist[n_out];
        memset(out, 0, sizeof(*out));
        out->ident  = kn->ident;
        out->filter = kn->filter;
        out->flags  = kn->flags;
        out->fflags = kn->fflags;
        out->udata  = kn->udata;

        if (kqueue_filter_is_fd(kn->filter)) {
            if (s->eof)
                out->flags |= EV_EOF;
            out->data = 1;
            if (kn->flags & EV_CLEAR)
                kn->last_ready = true;
        } else if (kn->filter == EVFILT_TIMER) {
            if (now_ns < kn->deadline_ns)
                continue;
            if (kn->flags & EV_ONESHOT) {
                out->data = 1;
            } else {
                uint64_t period = (kn->period_ns < KQUEUE_TIMER_MIN_PERIOD_NS)
                                      ? KQUEUE_TIMER_MIN_PERIOD_NS
                                      : kn->period_ns;
                uint64_t delta = now_ns - kn->deadline_ns;
                uint64_t expirations = 1ULL + (delta / period);
                uint64_t advance = (expirations > UINT64_MAX / period)
                                       ? UINT64_MAX
                                       : expirations * period;
                kn->deadline_ns = sat_add_u64(kn->deadline_ns, advance);
                out->data = (int64_t)expirations;
            }
        } else if (kn->filter == EVFILT_SIGNAL) {
            uint64_t sig_bit = SIG_BIT(kn->ident);
            uint64_t prev = __atomic_fetch_and(&current->signal, ~sig_bit,
                                               __ATOMIC_ACQ_REL);
            if ((prev & sig_bit) == 0)
                continue;
            out->data = 1;
        } else if (kn->filter == EVFILT_USER) {
            if (!kn->user_triggered)
                continue;
            out->data = kn->data;
            if (kn->flags & (EV_CLEAR | EV_ONESHOT))
                kn->user_triggered = false;
        }

        n_out++;

        if (kn->flags & EV_ONESHOT) {
            list_del_init(&kn->node);
            if (kq->knote_count > 0)
                kq->knote_count--;
            kq->generation++;
            list_add_to_before(&detach_list, &kn->node);
        }
    }
    spin_unlock_irqrestore(&kq->lock, kfl);

    kqueue_free_detached(&detach_list);
    return n_out;
}

static inline bool kqueue_external_signal_pending(uint64_t kq_sig_mask)
{
    uint64_t abort_mask = signal_abort_mask(current) & ~kq_sig_mask;
    return (__atomic_load_n(&current->signal, __ATOMIC_ACQUIRE) & abort_mask) != 0;
}

/* ── do_kevent_core ─────────────────────────────────────────── */

int64_t do_kevent_core(int kq_fd,
                       const struct kevent *changelist, int nchanges,
                       struct kevent *eventlist, int nevents,
                       const struct timespec *timeout)
{
    if (!current || !current->files)
        return -EINVAL;
    if (nchanges < 0 || nevents < 0 || nchanges > KEVENT_MAX_BATCH)
        return -EINVAL;
    if (nevents > KEVENT_MAX_BATCH)
        nevents = KEVENT_MAX_BATCH;
    if (nchanges > 0 && !changelist)
        return -EINVAL;
    if (nevents > 0 && !eventlist)
        return -EINVAL;

    bool nonblock = false;
    bool has_user_deadline = false;
    uint64_t user_deadline_ns = 0;

    if (timeout) {
        if (timeout->tv_sec < 0 || timeout->tv_nsec < 0 ||
            timeout->tv_nsec >= 1000000000L)
            return -EINVAL;
        if (timeout->tv_sec == 0 && timeout->tv_nsec == 0) {
            nonblock = true;
        } else {
            uint64_t sec = (uint64_t)timeout->tv_sec;
            uint64_t sec_ns = (sec > UINT64_MAX / 1000000000ULL)
                                  ? UINT64_MAX
                                  : sec * 1000000000ULL;
            uint64_t tmo_ns = sat_add_u64(sec_ns, (uint64_t)timeout->tv_nsec);
            user_deadline_ns = sat_add_u64(arch_clocksource_read_ns(), tmo_ns);
            has_user_deadline = true;
        }
    }

    files_t *fs = current->files;
    file_t *kq_file = files_get_file(fs, kq_fd);
    if (!kq_file)
        return -EBADF;
    if (kq_file->type != FD_KQUEUE || !kq_file->kqueue) {
        files_put_file(kq_file);
        return -EBADF;
    }
    kqueue_t *kq = kq_file->kqueue;

    /* ── Step 0: apply changelist ───────────────────────────── */
    int n_out = 0;
    for (int i = 0; i < nchanges; i++) {
        int err = kqueue_apply_change(fs, kq, &changelist[i]);
        if (err != 0) {
            if (nevents == 0) {
                files_put_file(kq_file);
                return -err;
            }
            if (n_out < nevents) {
                struct kevent *out = &eventlist[n_out++];
                out->ident  = changelist[i].ident;
                out->filter = changelist[i].filter;
                out->flags  = EV_ERROR;
                out->fflags = 0;
                out->data   = err;
                out->udata  = changelist[i].udata;
            }
            if (n_out == nevents) {
                files_put_file(kq_file);
                return n_out;
            }
        } else if ((changelist[i].flags & EV_RECEIPT) && nevents > 0) {
            if (n_out < nevents) {
                struct kevent *out = &eventlist[n_out++];
                out->ident  = changelist[i].ident;
                out->filter = changelist[i].filter;
                out->flags  = EV_ERROR;
                out->fflags = 0;
                out->data   = 0;
                out->udata  = changelist[i].udata;
            }
            if (n_out == nevents) {
                files_put_file(kq_file);
                return n_out;
            }
        }
    }

    if (n_out > 0 || nevents == 0) {
        files_put_file(kq_file);
        return n_out;
    }

    /* ── Wait loop ──────────────────────────────────────────── */
    knote_snap_t *snap = kmalloc(KQUEUE_MAX_KNOTES * sizeof(*snap));
    if (!snap) {
        files_put_file(kq_file);
        return -ENOMEM;
    }

    poll_table_t pt;
    memset(&pt, 0, sizeof(pt));
    bool pt_ready = false;
    int64_t ret = 0;

    for (;;) {
        /* Step 1: value-only snapshot under kq->lock */
        int snap_count = 0;
        int fd_count = 0;
        bool has_timer = false;
        uint64_t earliest_timer_ns = UINT64_MAX;
        uint64_t kq_sig_mask = 0;
        uint64_t snap_gen = 0;
        bool closing = false;

        uint64_t kfl = spin_lock_irqsave(&kq->lock);
        closing = kq->closing;
        snap_gen = kq->generation;
        if (!closing) {
            list_t *pos = kq->knotes.next;
            while (pos != &kq->knotes && snap_count < KQUEUE_MAX_KNOTES) {
                knote_t *kn = container_of(pos, knote_t, node);
                pos = pos->next;
                if (!kn->enabled)
                    continue;
                knote_snap_t *s = &snap[snap_count++];
                s->ident          = kn->ident;
                s->filter         = kn->filter;
                s->flags          = kn->flags;
                s->fflags         = kn->fflags;
                s->data           = kn->data;
                s->udata          = kn->udata;
                s->file           = kn->file;
                s->period_ns      = kn->period_ns;
                s->deadline_ns    = kn->deadline_ns;
                s->user_triggered = kn->user_triggered;
                s->last_ready     = kn->last_ready;
                s->fired          = false;
                s->eof            = false;
                s->clear_reset    = false;

                if (kqueue_filter_is_fd(kn->filter)) {
                    if (kn->file)
                        file_get(kn->file);
                    fd_count++;
                } else if (kn->filter == EVFILT_TIMER) {
                    if (!has_timer || kn->deadline_ns < earliest_timer_ns)
                        earliest_timer_ns = kn->deadline_ns;
                    has_timer = true;
                } else if (kn->filter == EVFILT_SIGNAL) {
                    kq_sig_mask |= SIG_BIT(kn->ident);
                }
            }
        }
        spin_unlock_irqrestore(&kq->lock, kfl);

        if (closing) {
            ret = 0;
            break;
        }

        /* Step 2: ensure poll_table_t capacity */
        int need_slots = POLL_WAIT_SLOTS_PER_FD * (fd_count > 0 ? fd_count : 1);
        if (!pt_ready || need_slots > pt.max_entries) {
            if (pt_ready) {
                poll_table_destroy(&pt);
                pt_ready = false;
            }
            int rc = poll_table_setup(&pt, need_slots);
            if (rc != 0) {
                kqueue_release_snap(snap, snap_count);
                ret = rc;
                break;
            }
            pt_ready = true;
        }
        poll_table_init(&pt);

        /* Step 3: Scan 1 (register fd poll entries) */
        uint64_t now_ns = arch_clocksource_read_ns();
        bool any_fired = kqueue_scan_snap(snap, snap_count, &pt, now_ns);
        kqueue_writeback_clear_resets(kq, snap, snap_count);

        if (any_fired) {
            int committed = kqueue_commit_events(kq, snap, snap_count,
                                                 eventlist, nevents, now_ns);
            poll_table_cleanup(&pt);
            kqueue_release_snap(snap, snap_count);
            if (committed > 0) {
                ret = committed;
                break;
            }
            continue;
        }

        if (pt.error != 0) {
            int err = pt.error;
            poll_table_cleanup(&pt);
            kqueue_release_snap(snap, snap_count);
            ret = err;
            break;
        }

        if (nonblock) {
            poll_table_cleanup(&pt);
            kqueue_release_snap(snap, snap_count);
            ret = 0;
            break;
        }

        if (has_user_deadline && now_ns >= user_deadline_ns) {
            poll_table_cleanup(&pt);
            kqueue_release_snap(snap, snap_count);
            ret = 0;
            break;
        }

        if (kqueue_external_signal_pending(kq_sig_mask)) {
            poll_table_cleanup(&pt);
            kqueue_release_snap(snap, snap_count);
            ret = -EINTR;
            break;
        }

        /* Step 4: ARM (strict order: sig_interest -> tmo -> wait_queue_arm ->
         * check generation & link into kq->waiters) */
        bool has_eff_deadline = false;
        uint64_t eff_deadline = UINT64_MAX;
        if (has_timer) {
            eff_deadline = earliest_timer_ns;
            has_eff_deadline = true;
        }
        if (has_user_deadline && (!has_eff_deadline || user_deadline_ns < eff_deadline)) {
            eff_deadline = user_deadline_ns;
            has_eff_deadline = true;
        }

        __atomic_store_n(&current->kq_sig_interest, kq_sig_mask, __ATOMIC_RELEASE);
        if (has_eff_deadline)
            poll_tmo_register(&pt, eff_deadline);
        wait_queue_arm(&pt.wq);

        kqueue_waiter_t waiter;
        list_init(&waiter.node);
        waiter.wq = &pt.wq;
        bool gen_changed = false;

        kfl = spin_lock_irqsave(&kq->lock);
        if (kq->closing || kq->generation != snap_gen) {
            closing = kq->closing;
            gen_changed = true;
        } else {
            list_add_to_before(&kq->waiters, &waiter.node);
        }
        spin_unlock_irqrestore(&kq->lock, kfl);

        if (gen_changed) {
            __atomic_store_n(&current->kq_sig_interest, 0, __ATOMIC_RELEASE);
            if (has_eff_deadline)
                poll_tmo_unregister(&pt);
            poll_table_cleanup(&pt);
            wait_queue_disarm_wq(&pt.wq);
            kqueue_release_snap(snap, snap_count);
            if (closing) {
                ret = 0;
                break;
            }
            continue;
        }

        /* Step 5: Scan 2 (pt = NULL read-only recheck) */
        now_ns = arch_clocksource_read_ns();
        any_fired = kqueue_scan_snap(snap, snap_count, NULL, now_ns);
        bool ext_sig = kqueue_external_signal_pending(kq_sig_mask);
        bool tmo_expired = has_user_deadline && (now_ns >= user_deadline_ns);

        if (any_fired || ext_sig || tmo_expired) {
            kfl = spin_lock_irqsave(&kq->lock);
            if (!list_is_empty(&waiter.node))
                list_del_init(&waiter.node);
            spin_unlock_irqrestore(&kq->lock, kfl);

            __atomic_store_n(&current->kq_sig_interest, 0, __ATOMIC_RELEASE);
            if (has_eff_deadline)
                poll_tmo_unregister(&pt);
            poll_table_cleanup(&pt);
            wait_queue_disarm_wq(&pt.wq);

            if (any_fired) {
                int committed = kqueue_commit_events(kq, snap, snap_count,
                                                     eventlist, nevents, now_ns);
                kqueue_release_snap(snap, snap_count);
                if (committed > 0) {
                    ret = committed;
                    break;
                }
                continue;
            }

            kqueue_release_snap(snap, snap_count);
            ret = tmo_expired ? 0 : -EINTR;
            break;
        }

        /* Step 6: Sleep & Disarm */
        schedule();
        arch_local_irq_enable();

        kfl = spin_lock_irqsave(&kq->lock);
        if (!list_is_empty(&waiter.node))
            list_del_init(&waiter.node);
        spin_unlock_irqrestore(&kq->lock, kfl);

        __atomic_store_n(&current->kq_sig_interest, 0, __ATOMIC_RELEASE);
        if (has_eff_deadline)
            poll_tmo_unregister(&pt);
        poll_table_cleanup(&pt);
        wait_queue_disarm_wq(&pt.wq);
        kqueue_release_snap(snap, snap_count);
    }

    if (pt_ready)
        poll_table_destroy(&pt);
    kfree(snap);
    files_put_file(kq_file);
    return ret;
}

/* ── SYS_kevent (Cat B user copy wrapper) ───────────────────── */

int64_t do_kevent(int kq_fd,
                  const struct kevent *user_changelist, int nchanges,
                  struct kevent *user_eventlist, int nevents,
                  const struct timespec *user_timeout)
{
    if (nchanges < 0 || nevents < 0 || nchanges > KEVENT_MAX_BATCH)
        return -EINVAL;
    if (nevents > KEVENT_MAX_BATCH)
        nevents = KEVENT_MAX_BATCH;
    if (nchanges > 0 && !user_changelist)
        return -EFAULT;
    if (nevents > 0 && !user_eventlist)
        return -EFAULT;

    if (nchanges > 0 &&
        !syscall_check_user_range((uint64_t)(uintptr_t)user_changelist,
                                  (size_t)nchanges * sizeof(struct kevent),
                                  false))
        return -EFAULT;

    if (nevents > 0 &&
        !syscall_check_user_range((uint64_t)(uintptr_t)user_eventlist,
                                  (size_t)nevents * sizeof(struct kevent),
                                  true))
        return -EFAULT;

    struct timespec ktmo;
    const struct timespec *ktmo_ptr = NULL;
    if (user_timeout) {
        if (!syscall_check_user_range((uint64_t)(uintptr_t)user_timeout,
                                      sizeof(ktmo), false))
            return -EFAULT;
        if (copy_from_user_ft(&ktmo, user_timeout, sizeof(ktmo)) < 0)
            return -EFAULT;
        ktmo_ptr = &ktmo;
    }

    struct kevent *kchanges = NULL;
    if (nchanges > 0) {
        kchanges = kmalloc((size_t)nchanges * sizeof(struct kevent));
        if (!kchanges)
            return -ENOMEM;
        for (int i = 0; i < nchanges; i++) {
            if (copy_from_user_ft(&kchanges[i], &user_changelist[i],
                                  sizeof(struct kevent)) < 0) {
                kfree(kchanges);
                return -EFAULT;
            }
        }
    }

    struct kevent *kevents = NULL;
    if (nevents > 0) {
        kevents = kmalloc((size_t)nevents * sizeof(struct kevent));
        if (!kevents) {
            kfree(kchanges);
            return -ENOMEM;
        }
    }

    int64_t ret = do_kevent_core(kq_fd, kchanges, nchanges,
                                 kevents, nevents, ktmo_ptr);

    if (ret > 0 && kevents) {
        for (int64_t i = 0; i < ret; i++) {
            if (copy_to_user_ft(&user_eventlist[i], &kevents[i],
                                sizeof(struct kevent)) < 0) {
                ret = -EFAULT;
                break;
            }
        }
    }

    kfree(kevents);
    kfree(kchanges);
    return ret;
}
