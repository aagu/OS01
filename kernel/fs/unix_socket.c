// kernel/fs/unix_socket.c — anonymous AF_UNIX SOCK_STREAM socketpair
//
// One pair owns two bounded byte streams (one per direction) and two
// endpoints.  A file_t reference IS an endpoint reference: dup/fork
// share the open file description, and the endpoint is torn down only
// when the LAST file reference is released (file_free -> ops->close).
//
// Lock order: at most ONE direction lock is held at a time.  A read
// reserves the direction (single in-flight reader), peeks under the
// lock, copies outside it, and commits under the lock only when the
// user copy succeeded.  A write stages the user bytes into a kernel
// bounce outside the lock, then revalidates both open flags under the
// lock before committing.

#include <fs/unix_socket.h>
#include <fs/file.h>
#include <fs/poll.h>
#include <sched/task.h>
#include <sched/signal.h>
#include <sched/resource.h>
#include <arch/irq.h>
#include <memory/slab.h>
#include <memory/uaccess.h>
#include <kernel.h>
#include <string.h>
#include <errno.h>

typedef struct unix_dir {
    uint8_t      *buf;
    uint32_t      size;
    uint32_t      head;       // producer writes here
    uint32_t      tail;       // consumer reads here
    uint32_t      count;      // bytes buffered
    spinlock_T    lock;
    wait_queue_t  read_wait;  // direct blocking readers
    wait_queue_t  write_wait; // direct blocking writers
    list_t        read_poll;  // poll_wait_entry_t chain
    list_t        write_poll;
    int           send_open;  // producer may still send
    int           recv_open;  // consumer may still receive
    int           reading;    // one in-flight read reservation
} unix_dir_t;

typedef struct unix_pair {
    unix_dir_t dir[2];   // dir[i]: stream produced by endpoint i
    int        refs;     // live endpoints (starts at 2)
} unix_pair_t;

struct unix_sock {
    unix_pair_t *pair;
    int          side;
};

// ── Wake helpers (called with d->lock held) ─────────────────

static void unix_wake_readers_locked(unix_dir_t *d)
{
    wait_queue_wake_all(&d->read_wait);
    while (!list_is_empty(&d->read_poll)) {
        list_t *node = d->read_poll.next;
        list_del_init(node);
        poll_wait_entry_t *e = container_of(node, poll_wait_entry_t, node);
        wait_queue_wake_all(e->poll_wq);
    }
}

static void unix_wake_writers_locked(unix_dir_t *d)
{
    wait_queue_wake_all(&d->write_wait);
    while (!list_is_empty(&d->write_poll)) {
        list_t *node = d->write_poll.next;
        list_del_init(node);
        poll_wait_entry_t *e = container_of(node, poll_wait_entry_t, node);
        wait_queue_wake_all(e->poll_wq);
    }
}

// ── Direction setup / teardown ──────────────────────────────

static int unix_dir_init(unix_dir_t *d)
{
    d->buf = (uint8_t *)kmalloc(UNIX_RING_SIZE);
    if (!d->buf)
        return -ENOMEM;
    d->size = UNIX_RING_SIZE;
    d->head = 0;
    d->tail = 0;
    d->count = 0;
    spin_init(&d->lock);
    wait_queue_init(&d->read_wait);
    wait_queue_init(&d->write_wait);
    list_init(&d->read_poll);
    list_init(&d->write_poll);
    d->send_open = 1;
    d->recv_open = 1;
    d->reading = 0;
    return 0;
}

static void unix_pair_free(unix_pair_t *p)
{
    for (int i = 0; i < 2; i++)
        if (p->dir[i].buf)
            kfree(p->dir[i].buf);
    kfree(p);
}

// ── read ────────────────────────────────────────────────────

static int64_t unix_read(file_t *f, void *buf, uint64_t size)
{
    struct unix_sock *u = f ? f->unix_sock : NULL;
    if (!u)
        return -EBADF;
    if (size == 0)
        return 0;
    if (!buf)
        return -EFAULT;

    unix_dir_t *d = &u->pair->dir[u->side ^ 1];
    bool nonblock = (f->flags & O_NONBLOCK) != 0;

    for (;;) {
        uint64_t fl = spin_lock_irqsave(&d->lock);

        if (!d->recv_open) {
            spin_unlock_irqrestore(&d->lock, fl);
            return 0;                       // local SHUT_RD: EOF
        }
        if (d->count > 0 && !d->reading) {
            d->reading = 1;                  // reserve the single read
            uint32_t n = d->count;
            uint32_t contiguous = d->size - d->tail;
            if (n > contiguous)
                n = contiguous;
            if ((uint64_t)n > size)
                n = (uint32_t)size;
            const uint8_t *src = d->buf + d->tail;
            spin_unlock_irqrestore(&d->lock, fl);

            ssize_t rc = copy_to_user_ft(buf, src, n);

            fl = spin_lock_irqsave(&d->lock);
            d->reading = 0;
            if (rc >= 0) {
                d->tail = (d->tail + n) % d->size;
                d->count -= n;
                unix_wake_writers_locked(d);
            }
            /* Commit or fault, a freed reservation lets another reader
             * make progress (the fault consumed nothing). */
            unix_wake_readers_locked(d);
            spin_unlock_irqrestore(&d->lock, fl);
            return rc < 0 ? rc : (int64_t)n;
        }
        if (d->count == 0 && !d->send_open) {
            spin_unlock_irqrestore(&d->lock, fl);
            return 0;                       // peer stopped sending: EOF
        }
        if (nonblock) {
            spin_unlock_irqrestore(&d->lock, fl);
            return -EAGAIN;
        }

        wait_queue_t *wq = &d->read_wait;
        uint64_t wf = spin_lock_irqsave(&wq->lock);
        list_add_to_before(&wq->head, &current->io_wait_node);
        current->state = TASK_INTERRUPTIBLE;
        spin_unlock_irqrestore(&wq->lock, wf);
        spin_unlock_irqrestore(&d->lock, fl);

        schedule();
        arch_local_irq_enable();

        wf = spin_lock_irqsave(&wq->lock);
        if (!list_is_empty(&current->io_wait_node))
            list_del_init(&current->io_wait_node);
        spin_unlock_irqrestore(&wq->lock, wf);
        current->state = TASK_RUNNING;

        if (signal_pending_fatal())
            return -EINTR;
    }
}

// ── write ───────────────────────────────────────────────────

static int64_t unix_write(file_t *f, const void *buf, uint64_t size)
{
    struct unix_sock *u = f ? f->unix_sock : NULL;
    if (!u)
        return -EBADF;
    if (size == 0)
        return 0;
    if (!buf)
        return -EFAULT;

    unix_dir_t *d = &u->pair->dir[u->side];
    bool nonblock = (f->flags & O_NONBLOCK) != 0;

    uint64_t cap = size < UACCESS_BOUNCE_SIZE ? size : UACCESS_BOUNCE_SIZE;
    uint8_t *bounce = (uint8_t *)kmalloc(cap);
    if (!bounce)
        return -ENOMEM;

    uint64_t committed = 0;
    int64_t ret = 0;

    for (;;) {
        if (committed == size) {
            ret = (int64_t)committed;
            break;
        }
        uint64_t chunk = size - committed;
        if (chunk > UACCESS_BOUNCE_SIZE)
            chunk = UACCESS_BOUNCE_SIZE;

        ssize_t rc = copy_from_user_ft(bounce,
                                       (const uint8_t *)buf + committed,
                                       (size_t)chunk);
        if (rc < 0) {
            ret = committed ? (int64_t)committed : (int64_t)rc;
            break;
        }

        uint64_t fl = spin_lock_irqsave(&d->lock);
        if (!d->send_open || !d->recv_open) {
            spin_unlock_irqrestore(&d->lock, fl);
            ret = committed ? (int64_t)committed : -EPIPE;
            break;
        }

        uint32_t space = d->size - d->count;
        uint32_t n = (uint32_t)chunk < space ? (uint32_t)chunk : space;
        if (n > 0) {
            uint32_t first = d->size - d->head;
            if (first > n)
                first = n;
            memcpy(d->buf + d->head, bounce, first);
            if (n > first)
                memcpy(d->buf, bounce + first, n - first);
            d->head = (d->head + n) % d->size;
            d->count += n;
            unix_wake_readers_locked(d);
            spin_unlock_irqrestore(&d->lock, fl);
            committed += n;
            continue;
        }

        /* Buffer full.  EAGAIN only for a zero-progress non-blocking
         * call; a blocking call sleeps until the peer drains. */
        if (nonblock) {
            spin_unlock_irqrestore(&d->lock, fl);
            ret = committed ? (int64_t)committed : -EAGAIN;
            break;
        }

        wait_queue_t *wq = &d->write_wait;
        uint64_t wf = spin_lock_irqsave(&wq->lock);
        list_add_to_before(&wq->head, &current->io_wait_node);
        current->state = TASK_INTERRUPTIBLE;
        spin_unlock_irqrestore(&wq->lock, wf);
        spin_unlock_irqrestore(&d->lock, fl);

        schedule();
        arch_local_irq_enable();

        wf = spin_lock_irqsave(&wq->lock);
        if (!list_is_empty(&current->io_wait_node))
            list_del_init(&current->io_wait_node);
        spin_unlock_irqrestore(&wq->lock, wf);
        current->state = TASK_RUNNING;

        if (signal_pending_fatal()) {
            ret = committed ? (int64_t)committed : -EINTR;
            break;
        }
    }

    kfree(bounce);
    return ret;
}

// ── poll ────────────────────────────────────────────────────

static uint32_t unix_poll(file_t *f, uint32_t requested, poll_table_t *pt)
{
    (void)requested;   // HUP/ERR must wake even with events == 0
    struct unix_sock *u = f ? f->unix_sock : NULL;
    if (!u)
        return POLLNVAL;

    unix_dir_t *rd = &u->pair->dir[u->side ^ 1];   // this side reads it
    unix_dir_t *wd = &u->pair->dir[u->side];       // this side writes it
    uint32_t mask = 0;
    int read_local_open, read_peer_open;

    uint64_t fl = spin_lock_irqsave(&rd->lock);
    read_local_open = rd->recv_open;
    read_peer_open = rd->send_open;
    if (!rd->recv_open || rd->count > 0 || !rd->send_open) {
        /* Data, local SHUT_RD or peer SHUT_WR: read returns at once. */
        mask |= POLLIN | POLLRDNORM;
    }
    spin_unlock_irqrestore(&rd->lock, fl);

    fl = spin_lock_irqsave(&wd->lock);
    if (!wd->send_open || !wd->recv_open || wd->count < wd->size) {
        /* Writable (or the write returns EPIPE at once). */
        mask |= POLLOUT | POLLWRNORM;
        if (!wd->recv_open)
            mask |= POLLERR;
    }
    /* HUP once this endpoint can neither receive (local SHUT_RD, or the
     * peer stopped sending) nor send (local SHUT_WR, or the peer stopped
     * receiving).  A peer that only half-closed keeps HUP clear. */
    if ((!read_local_open || !read_peer_open) &&
        (!wd->send_open || !wd->recv_open))
        mask |= POLLHUP;
    spin_unlock_irqrestore(&wd->lock, fl);

    /* One registration per direction, even for events==0 and even when
     * the direction looks ready right now: HUP/ERR are unfiltered
     * termination events, and a writable direction can still become
     * POLLERR when the peer stops receiving. */
    if (pt && !pt->triggered) {
        fl = spin_lock_irqsave(&rd->lock);
        if (rd->recv_open && rd->send_open)
            poll_wait_file(pt, &rd->read_poll, &rd->lock, f);
        spin_unlock_irqrestore(&rd->lock, fl);

        fl = spin_lock_irqsave(&wd->lock);
        if (wd->send_open && wd->recv_open)
            poll_wait_file(pt, &wd->write_poll, &wd->lock, f);
        spin_unlock_irqrestore(&wd->lock, fl);
    }
    return mask;
}

// ── shutdown / close ────────────────────────────────────────

int64_t unix_socket_shutdown(file_t *f, int how)
{
    struct unix_sock *u = f ? f->unix_sock : NULL;
    if (!u)
        return -EBADF;
    if (how != SHUT_RD && how != SHUT_WR && how != SHUT_RDWR)
        return -EINVAL;

    unix_pair_t *p = u->pair;

    if (how == SHUT_WR || how == SHUT_RDWR) {
        unix_dir_t *d = &p->dir[u->side];
        uint64_t fl = spin_lock_irqsave(&d->lock);
        d->send_open = 0;
        unix_wake_readers_locked(d);   // peer sees EOF after the drain
        unix_wake_writers_locked(d);   // local blocked writers see EPIPE
        spin_unlock_irqrestore(&d->lock, fl);
    }
    if (how == SHUT_RD || how == SHUT_RDWR) {
        unix_dir_t *d = &p->dir[u->side ^ 1];
        uint64_t fl = spin_lock_irqsave(&d->lock);
        d->recv_open = 0;
        unix_wake_readers_locked(d);   // local readers see EOF
        unix_wake_writers_locked(d);   // peer writers see EPIPE
        spin_unlock_irqrestore(&d->lock, fl);
    }
    return 0;
}

static void unix_file_close(file_t *f)
{
    struct unix_sock *u = f ? f->unix_sock : NULL;
    if (!u)
        return;
    unix_socket_shutdown(f, SHUT_RDWR);
    unix_pair_t *p = u->pair;
    f->unix_sock = NULL;
    if (__sync_sub_and_fetch(&p->refs, 1) == 0)
        unix_pair_free(p);
}

const file_ops_t unix_socket_file_ops = {
    .read  = unix_read,
    .write = unix_write,
    .ioctl = NULL,
    .poll  = unix_poll,
    .close = unix_file_close,
};

// ── pair creation ───────────────────────────────────────────

int64_t do_unix_socketpair(int domain, int type, int protocol, int *user_fds)
{
    (void)domain;
    (void)protocol;

    if (!current || !current->files)
        return -EMFILE;

    /* Hold the caller's fd table for the whole creation: the pair is
     * prepared outside any lock, then published transactionally. */
    files_t *fs = current->files;
    files_pin(fs);

    unix_pair_t *p = (unix_pair_t *)kmalloc(sizeof(*p));
    if (!p) {
        files_unpin(fs);
        return -ENOMEM;
    }
    memset(p, 0, sizeof(*p));
    p->refs = 2;

    if (unix_dir_init(&p->dir[0]) < 0 ||
        unix_dir_init(&p->dir[1]) < 0) {
        unix_pair_free(p);
        files_unpin(fs);
        return -ENOMEM;
    }

    struct unix_sock *ep0 = (struct unix_sock *)kmalloc(sizeof(*ep0));
    struct unix_sock *ep1 = (struct unix_sock *)kmalloc(sizeof(*ep1));
    file_t *fa = file_alloc();
    file_t *fb = file_alloc();
    if (!ep0 || !ep1 || !fa || !fb) {
        kfree(ep0);
        kfree(ep1);
        file_free(fa);
        file_free(fb);
        unix_pair_free(p);
        files_unpin(fs);
        return -ENOMEM;
    }

    int flags = O_RDWR | ((type & SOCK_NONBLOCK) ? O_NONBLOCK : 0);

    ep0->pair = p;
    ep0->side = 0;
    ep1->pair = p;
    ep1->side = 1;

    fa->type = FD_UNIX_SOCKET;
    fa->f_ops = &unix_socket_file_ops;
    fa->flags = flags;
    fa->unix_sock = ep0;

    fb->type = FD_UNIX_SOCKET;
    fb->f_ops = &unix_socket_file_ops;
    fb->flags = flags;
    fb->unix_sock = ep1;

    uint64_t soft = task_nofile_soft_current();
    uint32_t limit = soft > NOFILE ? NOFILE : (uint32_t)soft;

    int rc = files_install_pair(fs, fa, fb, user_fds, limit);
    if (rc < 0) {
        /* Neither reference was taken; each file_free drops one
         * endpoint and the second one frees the pair. */
        file_put(fa);
        file_put(fb);
    }
    files_unpin(fs);
    return rc < 0 ? rc : 0;
}
