// kernel/fs/unix_socket.c — AF_UNIX SOCK_STREAM sockets (anonymous & named)
//
// Lock order (2-level global order, completely orthogonal to unix_dir_t.lock):
//   g_unix_bind_lock -> unix_sock.state_lock
//   (when locking two unix_sock instances simultaneously, lock in ascending
//    pointer order min < max, and NEVER lock listener == client).
//
// Never hold unix_sock.state_lock and unix_dir_t.lock at the same time.
// Never call kmalloc/kfree, vfs_*, copy_*_user_ft, schedule(), task_send_signal(),
// or unix_sock_put() while holding any spinlock.

#include <fs/unix_socket.h>
#include <fs/file.h>
#include <fs/poll.h>
#include <fs/vfs.h>
#include <sched/task.h>
#include <sched/signal.h>
#include <sched/resource.h>
#include <arch/irq.h>
#include <sync/conc_point.h>
#include <memory/slab.h>
#include <memory/uaccess.h>
#include <kernel.h>
#include <string.h>
#include <errno.h>
#include <stdbool.h>

#ifndef AT_FDCWD
#define AT_FDCWD (-100)
#endif

#ifndef SIGPIPE
#define SIGPIPE 13
#endif

typedef enum {
    UNIX_STATE_UNBOUND = 0,
    UNIX_STATE_BOUND,
    UNIX_STATE_LISTENING,
    UNIX_STATE_CONNECTED,
    UNIX_STATE_CLOSED,
} unix_state_t;

typedef struct unix_rights_entry {
    uint64_t  byte_seq;
    uint32_t  count;
    file_t   *files[UNIX_SCM_MAX_FDS];
} unix_rights_entry_t;

typedef struct unix_dir {
    uint8_t      *buf;
    uint32_t      size;
    uint32_t      head;       // producer writes here
    uint32_t      tail;       // consumer reads here
    uint32_t      count;      // bytes buffered
    uint64_t      write_seq;  // total bytes ever written to this direction
    uint64_t      read_seq;   // total bytes ever consumed from this direction
    unix_rights_entry_t rights_q[UNIX_SCM_MAX_QUEUE];
    uint32_t      rights_head;
    uint32_t      rights_tail;
    uint32_t      rights_count;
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
    unix_dir_t        dir[2];                    // dir[i]: stream produced by endpoint i
    struct os01_ucred cred[2];                   // cred[i]: connect/socketpair snapshot
    char              addr_path[2][VFS_NAME_MAX];// bound path snapshot per endpoint
    int               refs;                      // live endpoints (starts at 2)
} unix_pair_t;

struct unix_sock {
    spinlock_T        state_lock;
    uint32_t          refcount;
    unix_state_t      state;

    /* Connected state (set once under state_lock; immutable until close). */
    unix_pair_t      *pair;
    int               side;

    /* Bound / listening state. */
    char              bound_path[VFS_NAME_MAX];
    bool              in_bind_table;
    struct os01_ucred owner_cred;
    uint32_t          backlog_max;
    struct unix_sock **accept_q;
    uint32_t          aq_head;
    uint32_t          aq_tail;
    uint32_t          aq_count;
    wait_queue_t      accept_wait;
    list_t            accept_poll;
};

static spinlock_T        g_unix_bind_lock = { .lock = 1UL };
static struct unix_sock *g_unix_bind_table[UNIX_MAX_BOUND];

#ifdef OS01_HOST_TEST
static volatile int32_t g_unix_sock_live_count = 0;

int32_t unix_sock_live_count_for_test(void)
{
    return __sync_add_and_fetch(&g_unix_sock_live_count, 0);
}
#endif

// ── unix_sock allocation & reference counting ───────────────

static struct unix_sock *unix_sock_alloc(void)
{
    struct unix_sock *u = (struct unix_sock *)kmalloc(sizeof(*u));
    if (!u)
        return NULL;
    memset(u, 0, sizeof(*u));
    spin_init(&u->state_lock);
    u->refcount = 1;
    u->state = UNIX_STATE_UNBOUND;
    wait_queue_init(&u->accept_wait);
    list_init(&u->accept_poll);
#ifdef OS01_HOST_TEST
    __sync_add_and_fetch(&g_unix_sock_live_count, 1);
#endif
    return u;
}

static inline void unix_sock_get(struct unix_sock *u)
{
    __sync_add_and_fetch(&u->refcount, 1);
}

static void unix_sock_put(struct unix_sock *u)
{
    if (!u)
        return;
    if (__sync_sub_and_fetch(&u->refcount, 1) == 0) {
#ifdef OS01_HOST_TEST
        __sync_sub_and_fetch(&g_unix_sock_live_count, 1);
#endif
        kfree(u);
    }
}

static inline struct os01_ucred unix_current_cred(void)
{
    struct os01_ucred c;
    c.pid = current ? (int32_t)current->pid : 0;
    c.uid = 0;
    c.gid = 0;
    return c;
}

// ── Wake helpers ────────────────────────────────────────────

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

static void unix_wake_accept_locked(struct unix_sock *u)
{
    wait_queue_wake_all(&u->accept_wait);
    while (!list_is_empty(&u->accept_poll)) {
        list_t *node = u->accept_poll.next;
        list_del_init(node);
        poll_wait_entry_t *e = container_of(node, poll_wait_entry_t, node);
        wait_queue_wake_all(e->poll_wq);
    }
}

// ── Direction / pair setup & teardown ───────────────────────

static int unix_dir_init(unix_dir_t *d)
{
    d->buf = (uint8_t *)kmalloc(UNIX_RING_SIZE);
    if (!d->buf)
        return -ENOMEM;
    d->size = UNIX_RING_SIZE;
    d->head = 0;
    d->tail = 0;
    d->count = 0;
    d->write_seq = 0;
    d->read_seq = 0;
    d->rights_head = 0;
    d->rights_tail = 0;
    d->rights_count = 0;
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
    if (!p)
        return;
    for (int i = 0; i < 2; i++) {
        unix_dir_t *d = &p->dir[i];
        while (d->rights_count > 0) {
            unix_rights_entry_t *e = &d->rights_q[d->rights_head];
            for (uint32_t j = 0; j < e->count; j++) {
                if (e->files[j]) {
                    file_put(e->files[j]);
                    e->files[j] = NULL;
                }
            }
            e->count = 0;
            d->rights_head = (d->rights_head + 1) % UNIX_SCM_MAX_QUEUE;
            d->rights_count--;
        }
        if (d->buf)
            kfree(d->buf);
    }
    kfree(p);
}

static unix_pair_t *unix_pair_alloc(void)
{
    unix_pair_t *p = (unix_pair_t *)kmalloc(sizeof(*p));
    if (!p)
        return NULL;
    memset(p, 0, sizeof(*p));
    p->refs = 2;
    if (unix_dir_init(&p->dir[0]) < 0 || unix_dir_init(&p->dir[1]) < 0) {
        unix_pair_free(p);
        return NULL;
    }
    return p;
}

static void unix_pair_shutdown_side(unix_pair_t *p, int side, int how)
{
    if (!p)
        return;
    if (how == SHUT_WR || how == SHUT_RDWR) {
        unix_dir_t *d = &p->dir[side];
        uint64_t fl = spin_lock_irqsave(&d->lock);
        d->send_open = 0;
        CONC_SCHED_POINT("unix_close_pre_wake");
        unix_wake_readers_locked(d);   // peer sees EOF after the drain
        unix_wake_writers_locked(d);   // local blocked writers see EPIPE
        spin_unlock_irqrestore(&d->lock, fl);
    }
    if (how == SHUT_RD || how == SHUT_RDWR) {
        unix_dir_t *d = &p->dir[side ^ 1];
        uint64_t fl = spin_lock_irqsave(&d->lock);
        d->recv_open = 0;
        unix_wake_readers_locked(d);   // local readers see EOF
        unix_wake_writers_locked(d);   // peer writers see EPIPE
        spin_unlock_irqrestore(&d->lock, fl);
    }
}

static void unix_pair_drop_ref(unix_pair_t *p)
{
    if (!p)
        return;
    if (__sync_sub_and_fetch(&p->refs, 1) == 0)
        unix_pair_free(p);
}

// ── Path normalization & address helpers ────────────────────

static int unix_norm_feed(const char *src, size_t src_len,
                          char out[VFS_NAME_MAX], size_t *out_len)
{
    size_t i = 0;
    while (i < src_len) {
        while (i < src_len && src[i] == '/')
            i++;
        if (i >= src_len)
            break;
        size_t start = i;
        while (i < src_len && src[i] != '/')
            i++;
        size_t len = i - start;
        if (len == 1 && src[start] == '.')
            continue;
        if (len == 2 && src[start] == '.' && src[start + 1] == '.') {
            while (*out_len > 0 && out[*out_len - 1] != '/')
                (*out_len)--;
            if (*out_len > 0 && out[*out_len - 1] == '/')
                (*out_len)--;
            continue;
        }
        if (*out_len + 1 + len >= VFS_NAME_MAX)
            return -ENAMETOOLONG;
        out[(*out_len)++] = '/';
        memcpy(out + *out_len, src + start, len);
        *out_len += len;
    }
    return 0;
}

static int unix_normalize_path(const char *raw, size_t raw_len,
                               const char *cwd, char out[VFS_NAME_MAX])
{
    if (!raw || raw_len == 0)
        return -EINVAL;
    if (raw_len >= VFS_NAME_MAX)
        return -ENAMETOOLONG;

    size_t pos = 0;
    if (raw[0] != '/') {
        const char *base = (cwd && cwd[0] == '/') ? cwd : "/";
        int rc = unix_norm_feed(base, strlen(base), out, &pos);
        if (rc < 0)
            return rc;
    }
    int rc = unix_norm_feed(raw, raw_len, out, &pos);
    if (rc < 0)
        return rc;

    if (pos == 0) {
        out[0] = '/';
        out[1] = '\0';
    } else {
        out[pos] = '\0';
    }
    return 0;
}

static int unix_extract_path(const struct sockaddr_un *addr, uint32_t addrlen,
                             char out[VFS_NAME_MAX])
{
    if (!addr)
        return -EFAULT;
    if (addrlen <= offsetof(struct sockaddr_un, sun_path) ||
        addrlen > sizeof(struct sockaddr_un))
        return -EINVAL;
    if (addr->sun_family != AF_UNIX)
        return -EAFNOSUPPORT;

    size_t max_path = (size_t)addrlen - offsetof(struct sockaddr_un, sun_path);
    size_t raw_len = 0;
    while (raw_len < max_path && addr->sun_path[raw_len] != '\0')
        raw_len++;
    if (raw_len == 0)
        return -EINVAL;

    const char *cwd = (current && current->files) ? current->files->cwd : "/";
    return unix_normalize_path(addr->sun_path, raw_len, cwd, out);
}

static void unix_fill_sockaddr(const char *path, struct sockaddr_un *out_addr,
                               uint32_t *out_len)
{
    struct sockaddr_un tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.sun_family = AF_UNIX;

    uint32_t full_len = (uint32_t)offsetof(struct sockaddr_un, sun_path);
    if (path && path[0] != '\0') {
        size_t plen = strlen(path);
        if (plen >= UNIX_PATH_MAX)
            plen = UNIX_PATH_MAX - 1;
        memcpy(tmp.sun_path, path, plen);
        tmp.sun_path[plen] = '\0';
        full_len = (uint32_t)(offsetof(struct sockaddr_un, sun_path) + plen + 1);
    }

    if (out_addr)
        *out_addr = tmp;
    if (out_len)
        *out_len = full_len;
}

// ── Atomic bind-table removal (g_unix_bind_lock -> u->state_lock) ──

static void unix_unbind_sock(struct unix_sock *u)
{
    bool drop_bind_ref = false;

    uint64_t bfl = spin_lock_irqsave(&g_unix_bind_lock);
    CONC_SCHED_POINT("unix_bind_between_locks");
    uint64_t sfl = spin_lock_irqsave(&u->state_lock);
    if (u->in_bind_table) {
        for (uint32_t i = 0; i < UNIX_MAX_BOUND; i++) {
            if (g_unix_bind_table[i] == u) {
                g_unix_bind_table[i] = NULL;
                break;
            }
        }
        u->in_bind_table = false;
        drop_bind_ref = true;
    }
    spin_unlock_irqrestore(&u->state_lock, sfl);
    spin_unlock_irqrestore(&g_unix_bind_lock, bfl);

    if (drop_bind_ref)
        unix_sock_put(u);
}

int unix_bind_unlink_path(const char *raw_path, const char *cwd)
{
    if (!raw_path)
        return -ENOENT;
    size_t raw_len = strlen(raw_path);
    if (raw_len == 0)
        return -ENOENT;

    char norm[VFS_NAME_MAX];
    int rc = unix_normalize_path(raw_path, raw_len, cwd, norm);
    if (rc < 0)
        return -ENOENT;

    struct unix_sock *victim = NULL;

    uint64_t bfl = spin_lock_irqsave(&g_unix_bind_lock);
    for (uint32_t i = 0; i < UNIX_MAX_BOUND; i++) {
        struct unix_sock *u = g_unix_bind_table[i];
        if (u && strcmp(u->bound_path, norm) == 0) {
            uint64_t sfl = spin_lock_irqsave(&u->state_lock);
            if (u->in_bind_table) {
                g_unix_bind_table[i] = NULL;
                u->in_bind_table = false;
                victim = u;
            }
            spin_unlock_irqrestore(&u->state_lock, sfl);
            break;
        }
    }
    spin_unlock_irqrestore(&g_unix_bind_lock, bfl);

    if (!victim)
        return -ENOENT;

    unix_sock_put(victim);
    return 0;
}

#ifdef OS01_HOST_TEST
void unix_bind_table_reset_for_test(void)
{
    struct unix_sock *victims[UNIX_MAX_BOUND];
    uint32_t n = 0;

    uint64_t bfl = spin_lock_irqsave(&g_unix_bind_lock);
    for (uint32_t i = 0; i < UNIX_MAX_BOUND; i++) {
        struct unix_sock *u = g_unix_bind_table[i];
        if (u) {
            uint64_t sfl = spin_lock_irqsave(&u->state_lock);
            if (u->in_bind_table) {
                u->in_bind_table = false;
                victims[n++] = u;
            }
            spin_unlock_irqrestore(&u->state_lock, sfl);
        }
        g_unix_bind_table[i] = NULL;
    }
    spin_unlock_irqrestore(&g_unix_bind_lock, bfl);

    for (uint32_t i = 0; i < n; i++)
        unix_sock_put(victims[i]);
}
#endif

// ── State snapshot helper ───────────────────────────────────

static inline unix_state_t unix_snapshot_conn(struct unix_sock *u,
                                              unix_pair_t **out_pair,
                                              int *out_side)
{
    uint64_t sfl = spin_lock_irqsave(&u->state_lock);
    unix_state_t st = u->state;
    if (out_pair)
        *out_pair = u->pair;
    if (out_side)
        *out_side = u->side;
    spin_unlock_irqrestore(&u->state_lock, sfl);
    return st;
}

// ── read ────────────────────────────────────────────────────

int64_t unix_read_flags(file_t *f, void *buf, uint64_t size, int flags)
{
    if (flags & ~(MSG_DONTWAIT | MSG_NOSIGNAL))
        return -EOPNOTSUPP;
    struct unix_sock *u = f ? f->unix_sock : NULL;
    if (!u)
        return -EBADF;

    unix_pair_t *p = NULL;
    int side = 0;
    if (unix_snapshot_conn(u, &p, &side) != UNIX_STATE_CONNECTED || !p)
        return -ENOTCONN;

    if (size == 0)
        return 0;
    if (!buf)
        return -EFAULT;

    unix_dir_t *d = &p->dir[side ^ 1];
    bool nonblock = ((f->flags & O_NONBLOCK) != 0) || ((flags & MSG_DONTWAIT) != 0);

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
            if (d->rights_count > 0) {
                uint64_t head_seq = d->rights_q[d->rights_head].byte_seq;
                if (head_seq > d->read_seq) {
                    uint64_t limit = head_seq - d->read_seq;
                    if ((uint64_t)n > limit)
                        n = (uint32_t)limit;
                } else if (d->rights_count >= 2) {
                    uint32_t next_idx = (d->rights_head + 1) % UNIX_SCM_MAX_QUEUE;
                    uint64_t limit = d->rights_q[next_idx].byte_seq - d->read_seq;
                    if ((uint64_t)n > limit)
                        n = (uint32_t)limit;
                }
            }
            const uint8_t *src = d->buf + d->tail;
            spin_unlock_irqrestore(&d->lock, fl);

            ssize_t rc = copy_to_user_ft(buf, src, n);

            file_t *discard[UNIX_SCM_MAX_FDS];
            uint32_t discard_n = 0;

            fl = spin_lock_irqsave(&d->lock);
            d->reading = 0;
            if (rc >= 0) {
                d->tail = (d->tail + n) % d->size;
                d->count -= n;
                d->read_seq += n;
                if (d->rights_count > 0 &&
                    d->rights_q[d->rights_head].byte_seq < d->read_seq) {
                    unix_rights_entry_t *e = &d->rights_q[d->rights_head];
                    for (uint32_t j = 0; j < e->count && discard_n < UNIX_SCM_MAX_FDS; j++) {
                        discard[discard_n++] = e->files[j];
                        e->files[j] = NULL;
                    }
                    e->count = 0;
                    d->rights_head = (d->rights_head + 1) % UNIX_SCM_MAX_QUEUE;
                    d->rights_count--;
                }
                unix_wake_writers_locked(d);
            }
            unix_wake_readers_locked(d);
            spin_unlock_irqrestore(&d->lock, fl);

            for (uint32_t j = 0; j < discard_n; j++) {
                if (discard[j])
                    file_put(discard[j]);
            }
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
        __atomic_store_n(&current->state, TASK_INTERRUPTIBLE, __ATOMIC_SEQ_CST);
        spin_unlock_irqrestore(&wq->lock, wf);
        spin_unlock_irqrestore(&d->lock, fl);
        CONC_SCHED_POINT("unix_recv_pre_arm");

        if (!signal_wait_should_abort(current)) {
            schedule();
            arch_local_irq_enable();
        }

        wf = spin_lock_irqsave(&wq->lock);
        if (!list_is_empty(&current->io_wait_node))
            list_del_init(&current->io_wait_node);
        spin_unlock_irqrestore(&wq->lock, wf);
        current->state = TASK_RUNNING;

        if (signal_wait_should_abort(current))
            return -EINTR;
    }
}

static int64_t unix_read(file_t *f, void *buf, uint64_t size)
{
    return unix_read_flags(f, buf, size, 0);
}

// ── write ───────────────────────────────────────────────────

int64_t unix_write_flags(file_t *f, const void *buf, uint64_t size, int flags)
{
    if (flags & ~(MSG_DONTWAIT | MSG_NOSIGNAL))
        return -EOPNOTSUPP;
    struct unix_sock *u = f ? f->unix_sock : NULL;
    if (!u)
        return -EBADF;

    unix_pair_t *p = NULL;
    int side = 0;
    if (unix_snapshot_conn(u, &p, &side) != UNIX_STATE_CONNECTED || !p)
        return -ENOTCONN;

    if (size == 0)
        return 0;
    if (!buf)
        return -EFAULT;

    unix_dir_t *d = &p->dir[side];
    bool nonblock = ((f->flags & O_NONBLOCK) != 0) || ((flags & MSG_DONTWAIT) != 0);

    uint64_t cap = size < UACCESS_BOUNCE_SIZE ? size : UACCESS_BOUNCE_SIZE;
    uint8_t *bounce = (uint8_t *)kmalloc(cap);
    if (!bounce)
        return -ENOMEM;

    uint64_t committed = 0;
    int64_t ret = 0;
    bool hit_epipe = false;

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
            if (committed) {
                ret = (int64_t)committed;
            } else {
                ret = -EPIPE;
                hit_epipe = true;
            }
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
            d->write_seq += n;
            unix_wake_readers_locked(d);
            spin_unlock_irqrestore(&d->lock, fl);
            committed += n;
            continue;
        }

        if (nonblock) {
            spin_unlock_irqrestore(&d->lock, fl);
            ret = committed ? (int64_t)committed : -EAGAIN;
            break;
        }

        wait_queue_t *wq = &d->write_wait;
        uint64_t wf = spin_lock_irqsave(&wq->lock);
        list_add_to_before(&wq->head, &current->io_wait_node);
        __atomic_store_n(&current->state, TASK_INTERRUPTIBLE, __ATOMIC_SEQ_CST);
        spin_unlock_irqrestore(&wq->lock, wf);
        spin_unlock_irqrestore(&d->lock, fl);

        if (!signal_wait_should_abort(current)) {
            schedule();
            arch_local_irq_enable();
        }

        wf = spin_lock_irqsave(&wq->lock);
        if (!list_is_empty(&current->io_wait_node))
            list_del_init(&current->io_wait_node);
        spin_unlock_irqrestore(&wq->lock, wf);
        current->state = TASK_RUNNING;

        if (signal_wait_should_abort(current)) {
            ret = committed ? (int64_t)committed : -EINTR;
            break;
        }
    }

    kfree(bounce);

    if (hit_epipe && !(flags & MSG_NOSIGNAL) && current)
        task_send_signal((int)current->pid, SIGPIPE);

    return ret;
}

static int64_t unix_write(file_t *f, const void *buf, uint64_t size)
{
    return unix_write_flags(f, buf, size, 0);
}

// ── sendmsg / recvmsg (SCM_RIGHTS) ──────────────────────────

int64_t unix_socket_sendmsg(file_t *f, const uint8_t *kbuf, size_t len,
                            file_t **rights, size_t nrights, int flags)
{
    if (flags & ~(MSG_DONTWAIT | MSG_NOSIGNAL))
        return -EOPNOTSUPP;
    if (nrights > UNIX_SCM_MAX_FDS)
        return -EINVAL;
    if (nrights > 0 && (!rights || len == 0))
        return -EINVAL;
    if (len > 0 && !kbuf)
        return -EFAULT;

    struct unix_sock *u = f ? f->unix_sock : NULL;
    if (!u)
        return -EBADF;

    unix_pair_t *p = NULL;
    int side = 0;
    if (unix_snapshot_conn(u, &p, &side) != UNIX_STATE_CONNECTED || !p)
        return -ENOTCONN;

    if (len == 0)
        return 0;

    unix_dir_t *d = &p->dir[side];
    bool nonblock = ((f->flags & O_NONBLOCK) != 0) || ((flags & MSG_DONTWAIT) != 0);
    bool rights_attached = (nrights == 0);
    size_t committed = 0;
    int64_t ret = 0;
    bool hit_epipe = false;

    for (;;) {
        if (committed == len) {
            ret = (int64_t)committed;
            break;
        }

        uint64_t fl = spin_lock_irqsave(&d->lock);
        if (!d->send_open || !d->recv_open) {
            spin_unlock_irqrestore(&d->lock, fl);
            if (committed > 0) {
                ret = (int64_t)committed;
            } else {
                ret = -EPIPE;
                hit_epipe = true;
            }
            break;
        }

        uint32_t space = d->size - d->count;
        bool can_attach = rights_attached || (d->rights_count < UNIX_SCM_MAX_QUEUE);
        if (space > 0 && can_attach) {
            if (!rights_attached) {
                unix_rights_entry_t *e = &d->rights_q[d->rights_tail];
                e->byte_seq = d->write_seq;
                e->count = (uint32_t)nrights;
                for (size_t j = 0; j < nrights; j++)
                    e->files[j] = rights[j];
                d->rights_tail = (d->rights_tail + 1) % UNIX_SCM_MAX_QUEUE;
                d->rights_count++;
                rights_attached = true;
            }

            size_t rem = len - committed;
            uint32_t n = rem < (size_t)space ? (uint32_t)rem : space;
            uint32_t first = d->size - d->head;
            if (first > n)
                first = n;
            memcpy(d->buf + d->head, kbuf + committed, first);
            if (n > first)
                memcpy(d->buf, kbuf + committed + first, n - first);
            d->head = (d->head + n) % d->size;
            d->count += n;
            d->write_seq += n;
            unix_wake_readers_locked(d);
            spin_unlock_irqrestore(&d->lock, fl);
            committed += n;
            continue;
        }

        if (nonblock) {
            spin_unlock_irqrestore(&d->lock, fl);
            ret = committed > 0 ? (int64_t)committed : -EAGAIN;
            break;
        }

        wait_queue_t *wq = &d->write_wait;
        uint64_t wf = spin_lock_irqsave(&wq->lock);
        list_add_to_before(&wq->head, &current->io_wait_node);
        __atomic_store_n(&current->state, TASK_INTERRUPTIBLE, __ATOMIC_SEQ_CST);
        spin_unlock_irqrestore(&wq->lock, wf);
        spin_unlock_irqrestore(&d->lock, fl);

        if (!signal_wait_should_abort(current)) {
            schedule();
            arch_local_irq_enable();
        }

        wf = spin_lock_irqsave(&wq->lock);
        if (!list_is_empty(&current->io_wait_node))
            list_del_init(&current->io_wait_node);
        spin_unlock_irqrestore(&wq->lock, wf);
        current->state = TASK_RUNNING;

        if (signal_wait_should_abort(current)) {
            ret = committed > 0 ? (int64_t)committed : -EINTR;
            break;
        }
    }

    if (hit_epipe && !(flags & MSG_NOSIGNAL) && current)
        task_send_signal((int)current->pid, SIGPIPE);

    return ret;
}

static ssize_t unix_copy_ring_to_iov(const uint8_t *ring, uint32_t ring_size,
                                     uint32_t tail, uint32_t n,
                                     const struct iovec *iov, size_t iovcnt)
{
    uint32_t copied = 0;
    for (size_t i = 0; i < iovcnt && copied < n; i++) {
        size_t iov_rem = iov[i].iov_len;
        uint8_t *dst = (uint8_t *)iov[i].iov_base;
        while (iov_rem > 0 && copied < n) {
            uint32_t pos = (tail + copied) % ring_size;
            uint32_t contig = ring_size - pos;
            uint32_t need = n - copied;
            uint32_t step = need < contig ? need : contig;
            if ((size_t)step > iov_rem)
                step = (uint32_t)iov_rem;
            ssize_t rc = copy_to_user_ft(dst, ring + pos, step);
            if (rc < 0)
                return rc;
            dst += step;
            iov_rem -= step;
            copied += step;
        }
    }
    return (ssize_t)copied;
}

int64_t unix_socket_recvmsg(file_t *f, const struct iovec *iov, size_t iovcnt,
                            file_t **out_rights, size_t max_rights,
                            size_t *out_nrights, int *out_msg_flags,
                            int flags)
{
    if (out_nrights)
        *out_nrights = 0;
    if (out_msg_flags)
        *out_msg_flags = 0;

    if (flags & ~(MSG_DONTWAIT | MSG_NOSIGNAL | MSG_CMSG_CLOEXEC))
        return -EOPNOTSUPP;
    if (iovcnt > UNIX_MSG_MAX_IOV)
        return -EMSGSIZE;

    struct unix_sock *u = f ? f->unix_sock : NULL;
    if (!u)
        return -EBADF;

    unix_pair_t *p = NULL;
    int side = 0;
    if (unix_snapshot_conn(u, &p, &side) != UNIX_STATE_CONNECTED || !p)
        return -ENOTCONN;

    uint64_t total_len = 0;
    for (size_t i = 0; i < iovcnt; i++) {
        if (iov[i].iov_len > 0 && !iov[i].iov_base)
            return -EFAULT;
        if (iov[i].iov_len > (uint64_t)0x7FFFFFFFu - total_len)
            return -EINVAL;
        total_len += iov[i].iov_len;
    }
    if (total_len == 0)
        return 0;

    unix_dir_t *d = &p->dir[side ^ 1];
    bool nonblock = ((f->flags & O_NONBLOCK) != 0) || ((flags & MSG_DONTWAIT) != 0);

    for (;;) {
        uint64_t fl = spin_lock_irqsave(&d->lock);

        if (!d->recv_open) {
            spin_unlock_irqrestore(&d->lock, fl);
            return 0;
        }
        if (d->count > 0 && !d->reading) {
            d->reading = 1;
            uint32_t n = d->count;
            if ((uint64_t)n > total_len)
                n = (uint32_t)total_len;

            bool take_rights = false;
            if (d->rights_count > 0) {
                uint64_t head_seq = d->rights_q[d->rights_head].byte_seq;
                if (head_seq > d->read_seq) {
                    uint64_t limit = head_seq - d->read_seq;
                    if ((uint64_t)n > limit)
                        n = (uint32_t)limit;
                } else {
                    take_rights = true;
                    if (d->rights_count >= 2) {
                        uint32_t next_idx = (d->rights_head + 1) % UNIX_SCM_MAX_QUEUE;
                        uint64_t limit = d->rights_q[next_idx].byte_seq - d->read_seq;
                        if ((uint64_t)n > limit)
                            n = (uint32_t)limit;
                    }
                }
            }

            uint32_t snap_tail = d->tail;
            uint32_t snap_size = d->size;
            const uint8_t *ring = d->buf;
            spin_unlock_irqrestore(&d->lock, fl);

            ssize_t rc = unix_copy_ring_to_iov(ring, snap_size, snap_tail, n,
                                               iov, iovcnt);

            file_t *to_put[UNIX_SCM_MAX_FDS];
            size_t to_put_n = 0;
            size_t delivered = 0;
            int mflags = 0;

            fl = spin_lock_irqsave(&d->lock);
            d->reading = 0;
            if (rc >= 0) {
                d->tail = (d->tail + n) % d->size;
                d->count -= n;
                d->read_seq += n;
                if (take_rights && d->rights_count > 0 &&
                    d->rights_q[d->rights_head].byte_seq < d->read_seq) {
                    unix_rights_entry_t *e = &d->rights_q[d->rights_head];
                    size_t cap = out_rights ? max_rights : 0;
                    delivered = e->count <= cap ? (size_t)e->count : cap;
                    if (delivered < (size_t)e->count)
                        mflags |= MSG_CTRUNC;
                    for (size_t j = 0; j < delivered; j++) {
                        out_rights[j] = e->files[j];
                        e->files[j] = NULL;
                    }
                    for (size_t j = delivered; j < e->count; j++) {
                        to_put[to_put_n++] = e->files[j];
                        e->files[j] = NULL;
                    }
                    e->count = 0;
                    d->rights_head = (d->rights_head + 1) % UNIX_SCM_MAX_QUEUE;
                    d->rights_count--;
                }
                unix_wake_writers_locked(d);
            }
            unix_wake_readers_locked(d);
            spin_unlock_irqrestore(&d->lock, fl);

            for (size_t j = 0; j < to_put_n; j++) {
                if (to_put[j])
                    file_put(to_put[j]);
            }
            if (rc < 0)
                return rc;
            if (out_nrights)
                *out_nrights = delivered;
            if (out_msg_flags)
                *out_msg_flags = mflags;
            return (int64_t)n;
        }
        if (d->count == 0 && !d->send_open) {
            spin_unlock_irqrestore(&d->lock, fl);
            return 0;
        }
        if (nonblock) {
            spin_unlock_irqrestore(&d->lock, fl);
            return -EAGAIN;
        }

        wait_queue_t *wq = &d->read_wait;
        uint64_t wf = spin_lock_irqsave(&wq->lock);
        list_add_to_before(&wq->head, &current->io_wait_node);
        __atomic_store_n(&current->state, TASK_INTERRUPTIBLE, __ATOMIC_SEQ_CST);
        spin_unlock_irqrestore(&wq->lock, wf);
        spin_unlock_irqrestore(&d->lock, fl);

        if (!signal_wait_should_abort(current)) {
            schedule();
            arch_local_irq_enable();
        }

        wf = spin_lock_irqsave(&wq->lock);
        if (!list_is_empty(&current->io_wait_node))
            list_del_init(&current->io_wait_node);
        spin_unlock_irqrestore(&wq->lock, wf);
        current->state = TASK_RUNNING;

        if (signal_wait_should_abort(current))
            return -EINTR;
    }
}

// ── poll ────────────────────────────────────────────────────

static uint32_t unix_poll(file_t *f, uint32_t requested, poll_table_t *pt)
{
    (void)requested;   // HUP/ERR must wake even with events == 0
    struct unix_sock *u = f ? f->unix_sock : NULL;
    if (!u)
        return POLLNVAL;

    uint64_t sfl = spin_lock_irqsave(&u->state_lock);
    unix_state_t st = u->state;
    unix_pair_t *p = u->pair;
    int side = u->side;

    if (st == UNIX_STATE_LISTENING) {
        uint32_t mask = 0;
        if (u->aq_count > 0)
            mask |= POLLIN | POLLRDNORM;
        else if (pt && !pt->triggered)
            poll_wait_file(pt, &u->accept_poll, &u->state_lock, f);
        spin_unlock_irqrestore(&u->state_lock, sfl);
        return mask;
    }
    spin_unlock_irqrestore(&u->state_lock, sfl);

    if (st != UNIX_STATE_CONNECTED || !p)
        return POLLHUP | POLLOUT | POLLWRNORM;

    unix_dir_t *rd = &p->dir[side ^ 1];   // this side reads it
    unix_dir_t *wd = &p->dir[side];       // this side writes it
    uint32_t mask = 0;
    int read_local_open, read_peer_open;

    uint64_t fl = spin_lock_irqsave(&rd->lock);
    read_local_open = rd->recv_open;
    read_peer_open = rd->send_open;
    if (!rd->recv_open || rd->count > 0 || !rd->send_open) {
        mask |= POLLIN | POLLRDNORM;
    }
    spin_unlock_irqrestore(&rd->lock, fl);

    fl = spin_lock_irqsave(&wd->lock);
    if (!wd->send_open || !wd->recv_open ||
        (wd->count < wd->size && wd->rights_count < UNIX_SCM_MAX_QUEUE)) {
        mask |= POLLOUT | POLLWRNORM;
        if (!wd->recv_open)
            mask |= POLLERR;
    }
    if ((!read_local_open || !read_peer_open) &&
        (!wd->send_open || !wd->recv_open))
        mask |= POLLHUP;
    spin_unlock_irqrestore(&wd->lock, fl);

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

    unix_pair_t *p = NULL;
    int side = 0;
    if (unix_snapshot_conn(u, &p, &side) != UNIX_STATE_CONNECTED || !p)
        return -ENOTCONN;

    unix_pair_shutdown_side(p, side, how);
    return 0;
}

static void unix_file_close(file_t *f)
{
    struct unix_sock *u = f ? f->unix_sock : NULL;
    if (!u)
        return;

    /* Step 1: atomic unbind (g_unix_bind_lock -> u->state_lock). */
    unix_unbind_sock(u);

    /* Step 2: transition to CLOSED and snapshot / drain under u->state_lock. */
    struct unix_sock *pending[UNIX_BACKLOG_MAX];
    uint32_t pending_n = 0;
    struct unix_sock **old_q = NULL;

    uint64_t sfl = spin_lock_irqsave(&u->state_lock);
    unix_state_t old_state = u->state;
    unix_pair_t *old_pair = u->pair;
    int old_side = u->side;
    u->state = UNIX_STATE_CLOSED;
    u->pair = NULL;
    if (old_state == UNIX_STATE_LISTENING) {
        while (u->aq_count > 0 && pending_n < UNIX_BACKLOG_MAX) {
            pending[pending_n++] = u->accept_q[u->aq_head];
            u->accept_q[u->aq_head] = NULL;
            u->aq_head = (u->aq_head + 1) % u->backlog_max;
            u->aq_count--;
        }
        old_q = u->accept_q;
        u->accept_q = NULL;
        u->backlog_max = 0;
        unix_wake_accept_locked(u);
    }
    spin_unlock_irqrestore(&u->state_lock, sfl);

    /* Step 3: teardown outside all locks. */
    if (old_state == UNIX_STATE_CONNECTED && old_pair) {
        unix_pair_shutdown_side(old_pair, old_side, SHUT_RDWR);
        unix_pair_drop_ref(old_pair);
    } else if (old_state == UNIX_STATE_LISTENING) {
        if (old_q)
            kfree(old_q);
        for (uint32_t i = 0; i < pending_n; i++) {
            struct unix_sock *ps = pending[i];
            if (!ps)
                continue;
            unix_pair_t *pp = ps->pair;
            int pside = ps->side;
            ps->pair = NULL;
            ps->state = UNIX_STATE_CLOSED;
            if (pp) {
                unix_pair_shutdown_side(pp, pside, SHUT_RDWR);
                unix_pair_drop_ref(pp);
            }
            unix_sock_put(ps);
        }
    }

    /* Step 4: drop file_t's reference to struct unix_sock. */
    f->unix_sock = NULL;
    unix_sock_put(u);
}

const file_ops_t unix_socket_file_ops = {
    .read  = unix_read,
    .write = unix_write,
    .ioctl = NULL,
    .poll  = unix_poll,
    .close = unix_file_close,
};

// ── socket / socketpair creation ────────────────────────────

int64_t do_unix_socket(int type, int protocol)
{
    (void)protocol;
    if (!current || !current->files)
        return -EMFILE;

    files_t *fs = current->files;
    files_pin(fs);

    struct unix_sock *u = unix_sock_alloc();
    file_t *f = file_alloc();
    if (!u || !f) {
        unix_sock_put(u);
        file_free(f);
        files_unpin(fs);
        return -ENOMEM;
    }

    f->type = FD_UNIX_SOCKET;
    f->f_ops = &unix_socket_file_ops;
    f->flags = O_RDWR | ((type & SOCK_NONBLOCK) ? O_NONBLOCK : 0);
    f->unix_sock = u;

    uint64_t soft = task_nofile_soft_current();
    uint32_t limit = soft > NOFILE ? NOFILE : (uint32_t)soft;

    int fd = fd_alloc_limit(fs, f, 0, limit);
    if (fd < 0)
        file_put(f);
    files_unpin(fs);
    return (int64_t)fd;
}

int64_t do_unix_socketpair(int domain, int type, int protocol, int *user_fds)
{
    (void)domain;
    (void)protocol;

    if (!current || !current->files)
        return -EMFILE;

    files_t *fs = current->files;
    files_pin(fs);

    unix_pair_t *p = unix_pair_alloc();
    if (!p) {
        files_unpin(fs);
        return -ENOMEM;
    }

    struct os01_ucred cred = unix_current_cred();
    p->cred[0] = cred;
    p->cred[1] = cred;

    struct unix_sock *ep0 = unix_sock_alloc();
    struct unix_sock *ep1 = unix_sock_alloc();
    file_t *fa = file_alloc();
    file_t *fb = file_alloc();
    if (!ep0 || !ep1 || !fa || !fb) {
        unix_sock_put(ep0);
        unix_sock_put(ep1);
        file_free(fa);
        file_free(fb);
        unix_pair_free(p);
        files_unpin(fs);
        return -ENOMEM;
    }

    int flags = O_RDWR | ((type & SOCK_NONBLOCK) ? O_NONBLOCK : 0);

    ep0->state = UNIX_STATE_CONNECTED;
    ep0->pair = p;
    ep0->side = 0;

    ep1->state = UNIX_STATE_CONNECTED;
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
        file_put(fa);
        file_put(fb);
    }
    files_unpin(fs);
    return rc < 0 ? rc : 0;
}

// ── bind / listen / connect / accept ────────────────────────

int64_t unix_socket_bind(file_t *f, const struct sockaddr_un *addr, uint32_t addrlen)
{
    struct unix_sock *u = f ? f->unix_sock : NULL;
    if (!u)
        return -EBADF;

    char norm[VFS_NAME_MAX];
    int rc = unix_extract_path(addr, addrlen, norm);
    if (rc < 0)
        return rc;
    if (strcmp(norm, "/") == 0)
        return -EADDRINUSE;

    /* VFS parent directory + target non-existence check (outside all locks). */
    vfs_node_t *pnode = NULL;
    char *slash = strrchr(norm, '/');
    if (!slash || slash == norm) {
        rc = vfs_lookup_at(AT_FDCWD, "/", LOOKUP_FOLLOW, &pnode);
    } else {
        *slash = '\0';
        rc = vfs_lookup_at(AT_FDCWD, norm, LOOKUP_FOLLOW, &pnode);
        *slash = '/';
    }
    if (rc < 0)
        return rc;
    if (!pnode || (pnode->node_flags & VFS_NODE_ORPHANED)) {
        if (pnode)
            vfs_node_put(pnode);
        return -ENOENT;
    }
    if (pnode->type != VFS_DIR) {
        vfs_node_put(pnode);
        return -ENOTDIR;
    }
    vfs_node_put(pnode);

    vfs_node_t *tnode = NULL;
    rc = vfs_lookup_at(AT_FDCWD, norm, LOOKUP_NOFOLLOW, &tnode);
    if (rc == 0) {
        if (tnode)
            vfs_node_put(tnode);
        return -EADDRINUSE;
    }

    /* Register into bind table (lock order: g_unix_bind_lock -> u->state_lock). */
    int64_t ret = 0;
    uint64_t bfl = spin_lock_irqsave(&g_unix_bind_lock);
    uint64_t sfl = spin_lock_irqsave(&u->state_lock);

    if (u->state != UNIX_STATE_UNBOUND) {
        ret = -EINVAL;
        goto out_unlock;
    }

    int free_slot = -1;
    for (uint32_t i = 0; i < UNIX_MAX_BOUND; i++) {
        if (g_unix_bind_table[i]) {
            if (strcmp(g_unix_bind_table[i]->bound_path, norm) == 0) {
                ret = -EADDRINUSE;
                goto out_unlock;
            }
        } else if (free_slot < 0) {
            free_slot = (int)i;
        }
    }

    if (free_slot < 0) {
        ret = -ENOMEM;
        goto out_unlock;
    }

    memcpy(u->bound_path, norm, VFS_NAME_MAX);
    u->in_bind_table = true;
    u->owner_cred = unix_current_cred();
    u->state = UNIX_STATE_BOUND;

    g_unix_bind_table[free_slot] = u;
    unix_sock_get(u);

out_unlock:
    spin_unlock_irqrestore(&u->state_lock, sfl);
    spin_unlock_irqrestore(&g_unix_bind_lock, bfl);
    return ret;
}

int64_t unix_socket_listen(file_t *f, int backlog)
{
    struct unix_sock *u = f ? f->unix_sock : NULL;
    if (!u)
        return -EBADF;

    uint32_t bl = (backlog <= 0) ? 1u : (uint32_t)backlog;
    if (bl > UNIX_BACKLOG_MAX)
        bl = UNIX_BACKLOG_MAX;

    struct unix_sock **q = (struct unix_sock **)kmalloc(bl * sizeof(*q));
    if (!q)
        return -ENOMEM;
    memset(q, 0, bl * sizeof(*q));

    int64_t ret = 0;
    bool keep_q = false;

    uint64_t sfl = spin_lock_irqsave(&u->state_lock);
    if (u->state == UNIX_STATE_BOUND) {
        u->accept_q = q;
        u->backlog_max = bl;
        u->aq_head = 0;
        u->aq_tail = 0;
        u->aq_count = 0;
        u->owner_cred = unix_current_cred();
        u->state = UNIX_STATE_LISTENING;
        keep_q = true;
    } else if (u->state == UNIX_STATE_LISTENING) {
        /* Idempotent listen() on an already-listening socket. */
        ret = 0;
    } else {
        ret = -EINVAL;
    }
    spin_unlock_irqrestore(&u->state_lock, sfl);

    if (!keep_q)
        kfree(q);
    return ret;
}

int64_t unix_socket_connect(file_t *f, const struct sockaddr_un *addr, uint32_t addrlen)
{
    struct unix_sock *client = f ? f->unix_sock : NULL;
    if (!client)
        return -EBADF;

    char norm[VFS_NAME_MAX];
    int rc = unix_extract_path(addr, addrlen, norm);
    if (rc < 0)
        return rc;
    if (strcmp(norm, "/") == 0)
        return -ECONNREFUSED;

    /* Look up listener under g_unix_bind_lock and pin a temporary ref. */
    struct unix_sock *listener = NULL;
    uint64_t bfl = spin_lock_irqsave(&g_unix_bind_lock);
    for (uint32_t i = 0; i < UNIX_MAX_BOUND; i++) {
        if (g_unix_bind_table[i] &&
            strcmp(g_unix_bind_table[i]->bound_path, norm) == 0) {
            listener = g_unix_bind_table[i];
            unix_sock_get(listener);
            break;
        }
    }
    spin_unlock_irqrestore(&g_unix_bind_lock, bfl);

    if (!listener)
        return -ENOENT;

    /* Guard against self-connect deadlock before taking dual state_lock. */
    if (listener == client) {
        unix_sock_put(listener);
        return -EINVAL;
    }

    /* Pre-allocate pair and server-side unix_sock outside all locks. */
    unix_pair_t *p = unix_pair_alloc();
    struct unix_sock *srv = unix_sock_alloc();
    if (!p || !srv) {
        unix_pair_free(p);
        unix_sock_put(srv);
        unix_sock_put(listener);
        return -ENOMEM;
    }

    /* Dual-lock in ascending pointer order. */
    struct unix_sock *first  = (listener < client) ? listener : client;
    struct unix_sock *second = (listener < client) ? client : listener;

    uint64_t fl1 = spin_lock_irqsave(&first->state_lock);
    uint64_t fl2 = spin_lock_irqsave_nested(&second->state_lock, 1);

    int64_t ret = 0;
    if (client->state == UNIX_STATE_CONNECTED) {
        ret = -EISCONN;
    } else if (client->state != UNIX_STATE_UNBOUND &&
               client->state != UNIX_STATE_BOUND) {
        ret = -EINVAL;
    } else if (listener->state != UNIX_STATE_LISTENING) {
        ret = -ECONNREFUSED;
    } else if (listener->aq_count >= listener->backlog_max) {
        ret = -EAGAIN;
    } else {
        p->cred[0] = unix_current_cred();
        p->cred[1] = listener->owner_cred;
        memcpy(p->addr_path[0], client->bound_path, VFS_NAME_MAX);
        memcpy(p->addr_path[1], listener->bound_path, VFS_NAME_MAX);

        srv->state = UNIX_STATE_CONNECTED;
        srv->pair = p;
        srv->side = 1;
        memcpy(srv->bound_path, listener->bound_path, VFS_NAME_MAX);

        client->pair = p;
        client->side = 0;
        client->state = UNIX_STATE_CONNECTED;

        listener->accept_q[listener->aq_tail] = srv;
        listener->aq_tail = (listener->aq_tail + 1) % listener->backlog_max;
        listener->aq_count++;
        unix_wake_accept_locked(listener);
    }

    spin_unlock_irqrestore(&second->state_lock, fl2);
    spin_unlock_irqrestore(&first->state_lock, fl1);

    if (ret < 0) {
        unix_pair_free(p);
        unix_sock_put(srv);
    }
    unix_sock_put(listener);
    return ret;
}

int64_t unix_socket_accept(file_t *f, struct sockaddr_un *out_addr, uint32_t *out_len)
{
    struct unix_sock *u = f ? f->unix_sock : NULL;
    if (!u)
        return -EBADF;
    if (!current || !current->files)
        return -EMFILE;

    bool nonblock = (f->flags & O_NONBLOCK) != 0;
    struct unix_sock *srv = NULL;

    for (;;) {
        uint64_t sfl = spin_lock_irqsave(&u->state_lock);
        if (u->state != UNIX_STATE_LISTENING) {
            spin_unlock_irqrestore(&u->state_lock, sfl);
            return -EINVAL;
        }
        if (u->aq_count > 0) {
            srv = u->accept_q[u->aq_head];
            u->accept_q[u->aq_head] = NULL;
            u->aq_head = (u->aq_head + 1) % u->backlog_max;
            u->aq_count--;
            spin_unlock_irqrestore(&u->state_lock, sfl);
            break;
        }
        if (nonblock) {
            spin_unlock_irqrestore(&u->state_lock, sfl);
            return -EAGAIN;
        }

        wait_queue_t *wq = &u->accept_wait;
        uint64_t wf = spin_lock_irqsave(&wq->lock);
        list_add_to_before(&wq->head, &current->io_wait_node);
        __atomic_store_n(&current->state, TASK_INTERRUPTIBLE, __ATOMIC_SEQ_CST);
        spin_unlock_irqrestore(&wq->lock, wf);
        spin_unlock_irqrestore(&u->state_lock, sfl);

        if (!signal_wait_should_abort(current)) {
            schedule();
            arch_local_irq_enable();
        }

        wf = spin_lock_irqsave(&wq->lock);
        if (!list_is_empty(&current->io_wait_node))
            list_del_init(&current->io_wait_node);
        spin_unlock_irqrestore(&wq->lock, wf);
        current->state = TASK_RUNNING;

        if (signal_wait_should_abort(current))
            return -EINTR;
    }

    char peer_path[VFS_NAME_MAX];
    memcpy(peer_path, srv->pair->addr_path[0], VFS_NAME_MAX);

    files_t *fs = current->files;
    files_pin(fs);

    file_t *nf = file_alloc();
    if (!nf) {
        files_unpin(fs);
        unix_pair_t *pp = srv->pair;
        int pside = srv->side;
        srv->pair = NULL;
        srv->state = UNIX_STATE_CLOSED;
        if (pp) {
            unix_pair_shutdown_side(pp, pside, SHUT_RDWR);
            unix_pair_drop_ref(pp);
        }
        unix_sock_put(srv);
        return -ENOMEM;
    }

    nf->type = FD_UNIX_SOCKET;
    nf->f_ops = &unix_socket_file_ops;
    nf->flags = O_RDWR;
    nf->unix_sock = srv;

    uint64_t soft = task_nofile_soft_current();
    uint32_t limit = soft > NOFILE ? NOFILE : (uint32_t)soft;

    int new_fd = fd_alloc_limit(fs, nf, 0, limit);
    if (new_fd < 0) {
        /* file_put(nf) invokes unix_file_close(nf), which shuts down srv->pair
         * (waking the client with POLLHUP/EOF), drops pair->refs, and puts srv. */
        file_put(nf);
        files_unpin(fs);
        return (int64_t)new_fd;
    }

    files_unpin(fs);

    if (out_addr || out_len)
        unix_fill_sockaddr(peer_path, out_addr, out_len);

    return (int64_t)new_fd;
}

// ── getsockname / getpeername / getsockopt / setsockopt ─────

int64_t unix_socket_getsockname(file_t *f, struct sockaddr_un *out_addr, uint32_t *out_len)
{
    struct unix_sock *u = f ? f->unix_sock : NULL;
    if (!u)
        return -EBADF;

    char local_path[VFS_NAME_MAX];
    uint64_t sfl = spin_lock_irqsave(&u->state_lock);
    memcpy(local_path, u->bound_path, VFS_NAME_MAX);
    spin_unlock_irqrestore(&u->state_lock, sfl);

    unix_fill_sockaddr(local_path, out_addr, out_len);
    return 0;
}

int64_t unix_socket_getpeername(file_t *f, struct sockaddr_un *out_addr, uint32_t *out_len)
{
    struct unix_sock *u = f ? f->unix_sock : NULL;
    if (!u)
        return -EBADF;

    unix_pair_t *p = NULL;
    int side = 0;
    if (unix_snapshot_conn(u, &p, &side) != UNIX_STATE_CONNECTED || !p)
        return -ENOTCONN;

    unix_fill_sockaddr(p->addr_path[side ^ 1], out_addr, out_len);
    return 0;
}

int64_t unix_socket_getsockopt(file_t *f, int level, int optname,
                               void *optval, uint32_t *optlen)
{
    struct unix_sock *u = f ? f->unix_sock : NULL;
    if (!u)
        return -EBADF;
    if (level != SOL_SOCKET || optname != SO_PEERCRED)
        return -ENOPROTOOPT;
    if (!optval || !optlen)
        return -EFAULT;
    if (*optlen < sizeof(struct os01_ucred))
        return -EINVAL;

    unix_pair_t *p = NULL;
    int side = 0;
    if (unix_snapshot_conn(u, &p, &side) != UNIX_STATE_CONNECTED || !p)
        return -ENOTCONN;

    struct os01_ucred peer_cred = p->cred[side ^ 1];
    memcpy(optval, &peer_cred, sizeof(peer_cred));
    *optlen = (uint32_t)sizeof(peer_cred);
    return 0;
}

int64_t unix_socket_setsockopt(file_t *f, int level, int optname,
                               const void *optval, uint64_t optlen)
{
    (void)level;
    (void)optname;
    (void)optval;
    (void)optlen;
    if (!f || !f->unix_sock)
        return -EBADF;
    return -ENOPROTOOPT;
}
